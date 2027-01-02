#include "player.h"
#include "navidrome.h"
#include "archive.h"
#include "effect.h"
#include "fir.h"
#include "pcm_reader.h"
#include "audio_frames.h"
#include "time_stretch.h"
#include <winrt/Windows.Media.Render.h>
#include <roapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <optional>
#include <thread>

using namespace winrt::Windows::Media;
using namespace winrt::Windows::Media::Audio;
using winrt::Windows::Media::Render::AudioRenderCategory;

struct Player::Media {
    AudioGraph graph{nullptr};
    AudioDeviceOutputNode output{nullptr};
    AudioFrameInputNode input{nullptr};
    effects::Chain eq;
    FirKernel firKernel;
    std::atomic<bool> ready{};
    std::mutex mutex;
    std::condition_variable_any wake;
    unsigned sampleRate{},channels{},mixRate{};
    double duration{};
    AudioRange range;
    bool streaming{};
    uint64_t boundaryFrame{};
    uint64_t decoded{},submitted{},generation{},queueRevision{};
    bool playing{},lastBlock{},analyzeSpectrum{true};
    double speed{1};
    bool keepPitch{};
    uint64_t stretchStart{};
    // Three hops of output plus one partially played hop. Keeping the
    // mapping per hop lets live tempo changes leave queued audio intact.
    static constexpr size_t prefill=3;
    std::array<TimeStretch::Chunk,prefill+1> grains{};
    bool stretching() const { return keepPitch && speed!=1.; }
    double graphRate() const { return keepPitch?1.:speed; }

    // AudioGraph counts queued output frames. Transport, retained dry PCM,
    // lyrics and the spectrum are indexed in the original track's frames.
    uint64_t position(uint64_t queued) const {
        if (!stretching() || !queued) return submitted-std::min(submitted,queued);
        auto frame=submitted;
        for (auto [consumed,produced]:grains) {
            if (!queued || !produced) break;
            const auto unplayed=std::min<uint64_t>(queued,produced);
            frame-=(unplayed*consumed+produced-1)/produced;
            queued-=unplayed;
        }
        return frame;
    }
    spectrum::Timeline visual;
    std::stop_source cancel;

    // Only high-rate FIR drags need a separate designer. One active job,
    // one replaceable request, and one completed result per stream.
    std::condition_variable_any previewWake;
    std::optional<Bands> pending;
    std::optional<FirKernel> completedFir;
    uint64_t previewEpoch{};
    std::jthread designer;

    void cancelPreview() {
        ++previewEpoch;
        pending.reset();
        completedFir.reset();
    }

    void queuePreview(const Bands& target,HWND hwnd,WPARAM id) {
        if (!designer.joinable()) designer=std::jthread([this,hwnd,id](std::stop_token stop) {
            std::unique_lock lock(mutex);
            while (previewWake.wait(lock,stop,[&]{return pending.has_value();})) {
                if (stop.stop_requested()) break;
                const auto curve=*pending;
                const auto epoch=previewEpoch;
                const auto rate=firRate(graphRate());
                pending.reset();
                lock.unlock();
                FirKernel kernel;
                HRESULT hr=S_OK;
                try {kernel=designFir(curve,rate);}
                catch (...) {hr=winrt::to_hresult();}
                lock.lock();
                if (stop.stop_requested() || epoch!=previewEpoch) continue;
                if (FAILED(hr)) {
                    PostMessageW(hwnd,failed,id,hr);
                    continue;
                }
                const bool notify=!completedFir;
                completedFir=std::move(kernel);
                if (notify) PostMessageW(hwnd,previewReady,id,0);
            }
        });
        pending=target;
        eq.current=target; // FIR to FIR keeps all native sections disabled.
        previewWake.notify_one();
    }

    // The software FIR follows time stretching and precedes AudioGraph's resampler.
    unsigned firRate(double factor) const {
        return std::max(1u,static_cast<unsigned>(std::llround(sampleRate*factor)));
    }

    void requeue() {
        const auto queued=input.QueuedSampleCount();
        input.DiscardQueuedFrames();
        stretchStart=submitted=position(queued);
        grains={};
        ++queueRevision;
        wake.notify_one();
    }

    ~Media() {
        try { if (graph) graph.Close(); }
        catch (const winrt::hresult_error&) {}
    }

    void stream(std::stop_token stop,const std::wstring& path,double volume,HWND hwnd,WPARAM id,
                const navidrome::Connection* connection) {
        PcmSlice file(path,stop,range,connection?navidrome::openStream(*connection,path,stop):media_file::Remote{});
        if (stop.stop_requested()) return;
        sampleRate=file.rate();
        channels=file.channels();
        duration=file.duration();
        AudioGraphSettings settings(AudioRenderCategory::Media);
        settings.MaxPlaybackSpeedFactor(maxRate);
        auto graphResult=AudioGraph::CreateAsync(settings).get();
        if (graphResult.Status()!=AudioGraphCreationStatus::Success)
            throw winrt::hresult_error(graphResult.ExtendedError());
        graph=graphResult.Graph();
        mixRate=graph.EncodingProperties().SampleRate();
        if (stop.stop_requested()) return;
        auto device=graph.CreateDeviceOutputNodeAsync().get();
        if (device.Status()!=AudioDeviceNodeCreationStatus::Success)
            throw winrt::hresult_error(device.ExtendedError());
        if (stop.stop_requested()) return;
        output=device.DeviceOutputNode();
        input=frames::createInput(graph,sampleRate,channels);
        eq=effects::attach(graph,input);
        effects::setVolume(eq,std::clamp(volume,0.,1.));
        input.AddOutgoingConnection(output);
        graph.UnrecoverableErrorOccurred([hwnd,id](auto&&,auto&&) {
            PostMessageW(hwnd,failed,id,E_FAIL);
        });

        // QueuedSampleCount is measured in sample frames, irrespective of channel count.
        // Bound both bytes and time, including while paused or awaiting a level result.
        std::array<float,PcmReader::blockBytes/sizeof(float)> scratch;
        const size_t framesPerBlock=std::min<size_t>(std::max(1u,sampleRate/10),scratch.size()/channels);
        // Budget for up to five device blocks and one partially consumed
        // dry block in addition to the unplayed samples. A decoded block
        // is at most 64 KiB, so even the largest layout fits the budget.
        const size_t budget=maxQueueBytes/(channels*sizeof(float));
        const size_t limit=std::min(16*framesPerBlock,budget-6*framesPerBlock);
        const auto block=std::span<float>(scratch).first(framesPerBlock*channels);
        // Retain dry PCM until the graph consumes it. This lets us move the
        // processing boundary on a mode switch without seeking the decoder.
        struct Block {
            uint64_t first;
            std::vector<float> pcm;
            bool last,analyzed;
        };
        std::deque<Block> dry;
        // Decode into the next dry block directly. The most recently
        // consumed allocation becomes the next decoder buffer.
        std::vector<float> recycled;
        TimeStretch stretch(sampleRate,channels,framesPerBlock);
        std::vector<float> joined;
        // Most grains fit in a single dry block. Only join the ones crossing
        // block boundaries, reusing that allocation on subsequent passes.
        auto samplesAt=[&](uint64_t first,size_t count,bool join) -> std::span<const float> {
            auto it=std::find_if(dry.begin(),dry.end(),[&](const Block& b) {
                return first<b.first+b.pcm.size()/channels;
            });
            if (it==dry.end() || first<it->first) winrt::throw_hresult(E_UNEXPECTED);
            auto data=std::span<const float>(it->pcm).subspan(size_t(first-it->first)*channels);
            const size_t size=count*channels;
            if (!join || data.size()>=size) return data.first(std::min(data.size(),size));
            joined.clear();
            joined.reserve(size);
            while (true) {
                const auto n=std::min(size-joined.size(),data.size());
                joined.insert(joined.end(),data.begin(),data.begin()+n);
                if (joined.size()==size) return joined;
                if (++it==dry.end()) winrt::throw_hresult(E_UNEXPECTED);
                data=it->pcm;
            }
        };
        std::optional<spectrum::Analyzer> analyzer;
        FirConvolver convolver;
        bool completed=false;
        uint64_t serial=0,revision=0;
        std::unique_lock lock(mutex);
        while (!stop.stop_requested()) {
            if (serial!=generation) {
                serial=generation;
                completed=false;
                dry.clear();
                analyzer.reset();
                stretch.reset();
                convolver={};
                // Some Windows decoders reject seeks to the exact duration.
                if (duration>0 && submitted==static_cast<uint64_t>(std::llround(duration*sampleRate))) {
                    lastBlock=true;
                    PostMessageW(hwnd,buffered,id,0);
                    continue;
                }
                const double target=static_cast<double>(submitted)/sampleRate;
                lock.unlock();
                file.seek(target);
                lock.lock();
                continue;
            }
            if (revision!=queueRevision) {
                revision=queueRevision;
                stretch.reset();
                convolver={};
            }
            const bool visible=analyzeSpectrum;
            const auto queued=input.QueuedSampleCount();
            const auto cursor=position(queued);
            if (playing && boundaryFrame && cursor>=boundaryFrame) {
                boundaryFrame=0;
                PostMessageW(hwnd,Player::boundary,id,static_cast<LPARAM>(serial));
            }
            const auto ahead=decoded-cursor;
            const bool preserve=stretching();
            const auto retain=preserve?std::min<uint64_t>(stretch.history(),cursor-stretchStart):0;
            while (!dry.empty() && dry.front().first+dry.front().pcm.size()/channels<=cursor-retain) {
                recycled=std::move(dry.front().pcm);
                dry.pop_front();
            }

            // Only the short device queue has already gone through the FIR.
            // Keep the rest of the normal read-ahead available for live edits.
            const bool fir=eq.current.mode==EqMode::minimumPhaseFir;
            // Below 1x, shrinking the queue with speed can starve the
            // resampler, even while Windows keeps accepting more frames.
            const auto chunk=fir?std::max<size_t>(1,static_cast<size_t>(sampleRate*std::max(1.,speed)*.020)):framesPerBlock;
            const auto target=preserve?prefill*stretch.hop():fir?std::min(3*chunk,4*framesPerBlock):2*framesPerBlock;
            const auto remaining=decoded-submitted;
            const bool canSubmit=remaining && (!preserve || lastBlock || remaining>=stretch.lookahead());
            if (canSubmit && queued<target && (!fir || playing)) {
                const auto kernel=firKernel;
                const double factor=speed;
                const auto pre=preserve?std::min<uint64_t>(stretch.history(),submitted-stretchStart):0;
                const auto first=submitted-pre;
                const auto count=std::min<uint64_t>(remaining,preserve?stretch.lookahead():chunk);
                lock.unlock();
                auto samples=samplesAt(first,pre+count,preserve);
                TimeStretch::Chunk grain{samples.size()/channels,samples.size()/channels};
                if (preserve) {
                    grain=stretch.process(samples,pre,factor,block);
                    samples=block.first(grain.produced*channels);
                }
                if (kernel) {
                    auto filtered=block.first(samples.size());
                    if (!preserve) std::copy(samples.begin(),samples.end(),filtered.begin());
                    convolver.process(filtered,channels,kernel);
                    samples=filtered;
                } else if (fir) convolver={};
                auto frame=frames::makeFrame(samples);
                lock.lock();
                if (stop.stop_requested() || serial!=generation || revision!=queueRevision) continue;
                input.AddFrame(frame);
                submitted+=grain.consumed;
                if (preserve) {
                    std::move_backward(grains.begin(),grains.end()-1,grains.end());
                    grains.front()=grain;
                }
                if (!ready) {
                    ready=true;
                    PostMessageW(hwnd,opened,id,0);
                    if (lastBlock) PostMessageW(hwnd,buffered,id,0);
                }
                continue;
            }
            // Analyze the original samples. When reopening a hidden spectrum,
            // catch up from the same dry queue without another file read.
            if (!visible) analyzer.reset();
            else {
                auto it=std::find_if(dry.begin(),dry.end(),[](const Block& b){return !b.analyzed;});
                if (it!=dry.end()) {
                    lock.unlock();
                    if (!analyzer) {
                        analyzer.emplace(sampleRate,channels);
                        analyzer->reset(it->first);
                    }
                    auto slices=analyzer->push(it->pcm,it->last);
                    it->analyzed=true;
                    lock.lock();
                    if (serial==generation) visual.add(slices);
                    continue;
                }
            }
            const auto capacity=visible?limit:std::min(8*framesPerBlock,budget/2);
            if (!lastBlock && ahead<=capacity-framesPerBlock) {
                lock.unlock();
                recycled.resize(block.size());
                const size_t count=file.read(recycled,stop);
                recycled.resize(count);
                const bool last=file.atEnd();
                // A block-aligned stream may only report EOF on an empty
                // read. Finish the final spectrum window in that case too.
                std::span<const spectrum::Slice> tail;
                if (!count && last && analyzer) tail=analyzer->push({},true);
                lock.lock();
                if (stop.stop_requested() || serial!=generation) continue;
                if (count) {
                    dry.push_back({decoded,std::move(recycled),last,false});
                    decoded+=count/channels;
                } else if (last) {
                    if (!dry.empty()) dry.back().last=true;
                    visual.add(tail);
                }
                if (last) {
                    if (dry.empty() && !ready) winrt::throw_hresult(E_FAIL);
                    lastBlock=true;
                    if (ready) PostMessageW(hwnd,buffered,id,0);
                }
                continue;
            }
            if (playing && lastBlock && !ahead && !queued && !completed) {
                completed=true;
                PostMessageW(hwnd,ended,id,static_cast<LPARAM>(serial));
            }
            const bool wasPlaying=playing;
            const double rate=speed;
            auto changed=[&]{return serial!=generation || revision!=queueRevision ||
                                    playing!=wasPlaying || visible!=analyzeSpectrum || speed!=rate;};
            if (!playing || completed) wake.wait(lock,stop,changed);
            else {
                const auto refill=canSubmit?queued-target+1:queued;
                double untilRefill=refill/graphRate();
                if (boundaryFrame>cursor) untilRefill=std::min(untilRefill,(boundaryFrame-cursor)/rate);
                if (!lastBlock) untilRefill=std::min(untilRefill,(ahead-(capacity-framesPerBlock))/rate);
                const int delay=static_cast<int>(std::clamp(1000.*untilRefill/sampleRate-3.,5.,90.));
                wake.wait_for(lock,stop,std::chrono::milliseconds(delay),changed);
            }
        }
    }

};

// Only the latest pending open matters. One worker owns all decoder lifetimes,
// so rapid skips neither join the old decoder on the UI thread nor create an
// unbounded number of audio graphs. Explicit stop still releases the file.
struct Player::Worker {
    struct Request {
        std::shared_ptr<Media> media;
        std::wstring path;
        double volume;
        HWND window;
        WPARAM id;
        std::shared_ptr<const navidrome::Connection> connection;
    };
    std::mutex mutex;
    std::condition_variable_any wake;
    std::optional<Request> pending;
    std::jthread thread{[this](std::stop_token quit){run(quit);}};

    void submit(Request request) {
        std::lock_guard lock(mutex);
        pending=std::move(request);
        wake.notify_one();
    }

    void run(std::stop_token quit) {
        const auto initialized=RoInitialize(RO_INIT_MULTITHREADED);
        while (!quit.stop_requested()) {
            std::unique_lock lock(mutex);
            if (!wake.wait(lock,quit,[&]{return pending.has_value();})) break;
            auto job=std::move(*pending);
            pending.reset();
            lock.unlock();
            const auto stop=job.media->cancel.get_token();
            if (stop.stop_requested()) continue;
            try {
                winrt::check_hresult(initialized);
                job.media->stream(stop,job.path,job.volume,job.window,job.id,job.connection.get());
            } catch (...) {
                if (!stop.stop_requested())
                    PostMessageW(job.window,failed,job.id,winrt::to_hresult().value);
            }
        }
        if (SUCCEEDED(initialized)) RoUninitialize();
    }
};

Player::Player(HWND window) : window_(window) {}
Player::~Player() { close(); }

void Player::close(bool waitForRelease) noexcept {
    ++request_;
    // Silence the old graph immediately. Give up the UI reference before
    // waking the worker so the graph is normally released in its apartment.
    if (media_) {
        // A remote read has no local file handle to release. Don't wait for
        // the network on the UI thread when removing or stopping the song.
        if (media_->streaming) waitForRelease=false;
        if (media_->ready && media_->playing) play(false);
        auto cancel=media_->cancel;
        media_.reset();
        cancel.request_stop();
    }
    if (waitForRelease) worker_.reset();
}

HRESULT Player::open(const std::wstring& path,double volume,bool analyzeSpectrum,AudioRange range,
                     std::shared_ptr<const navidrome::Connection> connection) noexcept {
    close(false);
    try {
        if (navidrome::remote(path)) {
            if (!connection) return HRESULT_FROM_WIN32(ERROR_NOT_CONNECTED);
        } else if (GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES) {
            const auto error=GetLastError();
            if (!archives::inside(path)) return HRESULT_FROM_WIN32(error);
        }
        if (!worker_) worker_=std::make_unique<Worker>();
        media_=std::make_shared<Media>();
        media_->streaming=bool(connection);
        media_->analyzeSpectrum=analyzeSpectrum;
        media_->range=range;
        worker_->submit({media_,path,volume,window_,request_,std::move(connection)});
        return S_OK;
    } catch (...) {
        auto hr=winrt::to_hresult();
        close();
        return hr;
    }
}

void Player::setBoundary(double seconds) {
    if (!media_ || !media_->ready) return;
    std::lock_guard lock(media_->mutex);
    media_->boundaryFrame=seconds>0?std::llround(seconds*media_->sampleRate):0;
}

bool Player::acceptsBoundary(WPARAM request,LPARAM generation) const {
    if (!accepts(request)) return false;
    std::lock_guard lock(media_->mutex);
    return static_cast<LPARAM>(media_->generation)==generation;
}

void Player::enableSpectrum(bool enabled) {
    if (!media_) return;
    std::lock_guard lock(media_->mutex);
    if (media_->analyzeSpectrum==enabled) return;
    media_->analyzeSpectrum=enabled;
    media_->wake.notify_one();
}

bool Player::acceptsEnd(WPARAM request,LPARAM generation) const {
    if (!accepts(request)) return false;
    std::lock_guard lock(media_->mutex);
    return media_->lastBlock && static_cast<LPARAM>(media_->generation)==generation;
}

HRESULT Player::play(bool playing) noexcept {
    if (!media_ || !media_->ready) return E_UNEXPECTED;
    try {
        std::lock_guard lock(media_->mutex);
        if (playing) media_->graph.Start();
        else media_->graph.Stop();
        media_->playing=playing;
        media_->wake.notify_one();
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
}

HRESULT Player::seek(double seconds) noexcept {
    if (!media_ || !media_->ready) return E_UNEXPECTED;
    try {
        auto& m=*media_;
        std::lock_guard lock(m.mutex);
        m.input.DiscardQueuedFrames();
        m.visual.clear();
        m.decoded=m.submitted=std::llround(std::clamp(seconds,0.,m.duration)*m.sampleRate);
        m.stretchStart=m.submitted;
        m.grains={};
        m.lastBlock=false;
        ++m.generation;
        m.wake.notify_one();
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
}

HRESULT Player::setRate(double rate,bool keepPitch) noexcept {
    if (!media_ || !media_->ready) return E_UNEXPECTED;
    try {
        const auto next=std::clamp(rate,minRate,maxRate);
        auto& m=*media_;
        if (m.speed==next && m.keepPitch==keepPitch) return S_OK;
        const auto graphRate=keepPitch?1.:next;
        const bool resample=m.graphRate()!=graphRate;
        const bool stretch=keepPitch && next!=1.;
        auto kernel=resample?designFir(m.eq.current,m.firRate(graphRate)):m.firKernel;
        std::lock_guard lock(m.mutex);
        if (resample) m.input.PlaybackSpeedFactor(graphRate);
        // While playing, the next grain picks up slider changes. Rebuild
        // the queue for path changes or to start a paused track immediately
        // at the selected tempo.
        if (m.stretching()!=stretch || (!m.playing && (stretch || m.firKernel!=kernel))) m.requeue();
        if (resample) m.cancelPreview();
        m.firKernel=std::move(kernel);
        m.speed=next;
        m.keepPitch=keepPitch;
        m.wake.notify_one();
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
}

unsigned Player::eqSampleRate() const noexcept {
    if (!media_ || !media_->ready) return 48000;
    return media_->eq.current.mode==EqMode::minimumPhaseFir?media_->firRate(media_->graphRate()):media_->mixRate;
}

EqResponse Player::response(const Bands& target) const {
    // During a drag the handles can lead the audio by one design. Draw the
    // actual response of the kernel submitted to the stream, including bypass.
    if (target.mode==EqMode::minimumPhaseFir && media_ && media_->ready && media_->eq.current==target)
        return EqResponse(media_->firKernel);
    return EqResponse(target,eqSampleRate());
}

HRESULT Player::applyPreview() noexcept {
    if (!media_ || !media_->ready) return S_FALSE;
    try {
        auto& m=*media_;
        std::lock_guard lock(m.mutex);
        if (!m.completedFir) return S_FALSE;
        if (!m.playing && m.firKernel!=*m.completedFir) m.requeue();
        m.firKernel=std::move(*m.completedFir);
        m.completedFir.reset();
        return S_OK;
    } catch (...) {return winrt::to_hresult();}
}

HRESULT Player::setBands(const Bands& db,bool dragging) noexcept {
    if (!media_ || !media_->ready) return E_UNEXPECTED;
    try {
        auto& m=*media_;
        // Playback commands are serialized by the UI. Design the new
        // kernel before taking the queue lock so the worker can keep feeding.
        if (db==m.eq.current) return S_OK;
        const auto rate=m.firRate(m.graphRate());
        if (dragging && rate>96000 && db.mode==EqMode::minimumPhaseFir && m.eq.current.mode==db.mode) {
            std::lock_guard lock(m.mutex);
            m.queuePreview(db,window_,request_);
            return S_OK;
        }
        auto kernel=designFir(db,rate);
        std::lock_guard lock(m.mutex);
        const bool changePath=(db.mode==EqMode::minimumPhaseFir)!=(m.eq.current.mode==EqMode::minimumPhaseFir);
        // A buffer must pass through exactly one of the native and software
        // paths. Re-submit only on path changes or to update a paused start.
        if (changePath || (!m.playing && kernel!=m.firKernel)) m.requeue();
        effects::adjust(m.eq,db);
        m.cancelPreview();
        m.firKernel=std::move(kernel);
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
}

HRESULT Player::setVolume(double volume) noexcept {
    if (!media_ || !media_->ready) return E_UNEXPECTED;
    try {
        // The UI master is 0..1, but a peak-checked track correction can boost quiet material.
        std::lock_guard lock(media_->mutex);
        effects::setVolume(media_->eq,std::max(volume,0.));
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
}

spectrum::Levels Player::spectrumAtPlayback(int bands,spectrum::Marker* marker) const noexcept {
    if (marker) *marker={};
    if (!media_ || !media_->ready) return {};
    try {
        auto& m=*media_;
        std::lock_guard lock(m.mutex);
        if (!m.playing || !m.analyzeSpectrum) return {};
        auto queued=m.input.QueuedSampleCount();
        if (!queued) return {};
        return m.visual.at(m.position(queued),bands,marker);
    } catch (...) { return {}; }
}

Player::State Player::state() const noexcept {
    if (!media_ || !media_->ready) return {};
    try {
        auto& m=*media_;
        std::lock_guard lock(m.mutex);
        auto queued=m.input.QueuedSampleCount();
        const auto cursor=m.position(queued);
        return {static_cast<double>(cursor)/m.sampleRate,m.duration,m.speed,m.playing,m.duration>0,
                m.eq.volume,m.lastBlock,(m.decoded-cursor)*m.channels*sizeof(float),m.keepPitch};
    } catch (...) { return {}; }
}
