#include "player.h"
#include "effect.h"
#include "pcm_reader.h"
#include "audio_frames.h"
#include <winrt/Windows.Media.Render.h>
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
    std::atomic<bool> ready{};
    std::mutex mutex;
    std::condition_variable_any wake;
    unsigned sampleRate{},channels{};
    double duration{};
    uint64_t submitted{},generation{};
    bool playing{},lastBlock{},analyzeSpectrum{true};
    double speed{1};
    spectrum::Timeline visual;
    std::jthread worker;

    ~Media() {
        worker.request_stop();
        if (worker.joinable()) worker.join();
        try { if (graph) graph.Close(); }
        catch (const winrt::hresult_error&) {}
    }

    void stream(std::stop_token stop,const std::wstring& path,double volume,HWND hwnd,WPARAM id) {
        PcmReader file(path,stop);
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
        if (stop.stop_requested()) return;
        auto device=graph.CreateDeviceOutputNodeAsync().get();
        if (device.Status()!=AudioDeviceNodeCreationStatus::Success)
            throw winrt::hresult_error(device.ExtendedError());
        output=device.DeviceOutputNode();
        input=frames::createInput(graph,sampleRate,channels);
        eq=effects::attach(graph,input);
        input.OutgoingGain(std::clamp(volume,0.,1.));
        input.AddOutgoingConnection(output);
        graph.UnrecoverableErrorOccurred([hwnd,id](auto&&,auto&&) {
            PostMessageW(hwnd,failed,id,E_FAIL);
        });

        // QueuedSampleCount is measured in sample frames, irrespective of channel count.
        // Bound both bytes and time, including while paused or awaiting a level result.
        std::array<float,PcmReader::blockBytes/sizeof(float)> scratch;
        const size_t framesPerBlock=std::min<size_t>(std::max(1u,sampleRate/10),scratch.size()/channels);
        const size_t limit=std::min<size_t>(16*framesPerBlock,maxQueueBytes/(channels*sizeof(float)));
        const auto block=std::span<float>(scratch).first(framesPerBlock*channels);
        // A hidden graph skips FFT work. Keep only the latest half-queue
        // of decoded samples to catch up on reopening, without seeking.
        // Split the same byte budget between the device and this history.
        constexpr size_t deferredBlocks=8;
        struct Block {uint64_t first; std::vector<float> pcm; bool last;};
        std::deque<Block> deferred;
        std::optional<spectrum::Analyzer> analyzer;
        auto analyze=[&](uint64_t first,std::span<const float> samples,bool last) {
            if (!analyzer) {
                analyzer.emplace(sampleRate,channels);
                analyzer->reset(first);
            }
            return analyzer->push(samples,last);
        };
        bool completed=false;
        uint64_t serial=0;
        std::unique_lock lock(mutex);
        while (!stop.stop_requested()) {
            if (serial!=generation) {
                serial=generation;
                completed=false;
                deferred.clear();
                analyzer.reset();
                // Some Windows decoders reject seeks to the exact duration.
                // At the right edge the next graph start should finish immediately.
                if (duration>0 && submitted==static_cast<uint64_t>(std::llround(duration*sampleRate))) {
                    lastBlock=true;
                    PostMessageW(hwnd,buffered,id,0);
                    continue;
                }
                const auto first=submitted;
                const double target=static_cast<double>(first)/sampleRate;
                lock.unlock();
                file.seek(target);
                lock.lock();
                continue;
            }
            const bool visible=analyzeSpectrum;
            if (!visible) analyzer.reset();
            else if (!deferred.empty()) {
                auto prior=std::move(deferred.front());
                deferred.pop_front();
                lock.unlock();
                auto slices=analyze(prior.first,prior.pcm,prior.last);
                lock.lock();
                if (serial==generation) visual.add(slices);
                continue;
            }
            const auto queued=input.QueuedSampleCount();
            const auto capacity=visible?limit:limit/2;
            if (!lastBlock && queued<=capacity-framesPerBlock) {
                // Disk I/O and decoding must never hold the UI's state lock.
                const auto first=submitted;
                lock.unlock();
                const size_t count=file.read(block,stop);
                auto frame=count?frames::makeFrame(block.first(count)):AudioFrame{nullptr};
                std::span<const spectrum::Slice> slices;
                if (visible) slices=analyze(first,block.first(count),file.atEnd());
                else if (count) {
                    if (deferred.size()==deferredBlocks) deferred.pop_front();
                    auto data=block.first(count);
                    deferred.push_back({first,{data.begin(),data.end()},file.atEnd()});
                } else if (!deferred.empty()) deferred.back().last=true;
                lock.lock();
                if (stop.stop_requested() || serial!=generation) continue;
                visual.add(slices);
                if (count) {
                    input.AddFrame(frame);
                    submitted+=count/channels;
                    if (!ready) {
                        ready=true;
                        PostMessageW(hwnd,opened,id,0);
                    }
                }
                if (file.atEnd()) {
                    if (!ready) winrt::throw_hresult(E_FAIL);
                    lastBlock=true;
                    PostMessageW(hwnd,buffered,id,0);
                }
                continue;
            }
            if (playing && lastBlock && !queued && !completed) {
                completed=true;
                PostMessageW(hwnd,ended,id,static_cast<LPARAM>(serial));
            }
            const bool wasPlaying=playing;
            const double rate=speed;
            auto changed=[&]{return serial!=generation || playing!=wasPlaying || visible!=analyzeSpectrum || speed!=rate;};
            if (!playing || completed) wake.wait(lock,stop,changed);
            else {
                // Wake when another block should fit, or close to the end.
                // Commands, including seeks and speed changes, interrupt this wait.
                const auto remaining=lastBlock?queued:queued-(capacity-framesPerBlock);
                const int delay=static_cast<int>(std::clamp(1000.*remaining/(sampleRate*rate)-3.,5.,90.));
                wake.wait_for(lock,stop,std::chrono::milliseconds(delay),changed);
            }
        }
    }

    void prepare(std::wstring path,double volume,HWND hwnd,WPARAM id) {
        worker=std::jthread([this,path=std::move(path),volume,hwnd,id](std::stop_token stop) {
            try {
                winrt::init_apartment();
                struct Uninit { ~Uninit(){winrt::uninit_apartment();} } uninit;
                stream(stop,path,volume,hwnd,id);
            } catch (...) {
                if (!stop.stop_requested()) PostMessageW(hwnd,failed,id,winrt::to_hresult().value);
            }
        });
    }
};

Player::Player(HWND window) : window_(window) {}
Player::~Player() { close(); }

void Player::close() noexcept {
    ++request_;
    media_.reset();
}

HRESULT Player::open(const std::wstring& path,double volume,bool analyzeSpectrum) noexcept {
    close();
    try {
        if (GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES)
            return HRESULT_FROM_WIN32(GetLastError());
        media_=std::make_unique<Media>();
        media_->analyzeSpectrum=analyzeSpectrum;
        media_->prepare(path,volume,window_,request_);
        return S_OK;
    } catch (...) {
        auto hr=winrt::to_hresult();
        close();
        return hr;
    }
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
        m.submitted=std::llround(std::clamp(seconds,0.,m.duration)*m.sampleRate);
        m.lastBlock=false;
        ++m.generation;
        m.wake.notify_one();
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
}

HRESULT Player::setRate(double rate) noexcept {
    if (!media_ || !media_->ready) return E_UNEXPECTED;
    try {
        const auto next=std::clamp(rate,minRate,maxRate);
        std::lock_guard lock(media_->mutex);
        media_->input.PlaybackSpeedFactor(next);
        media_->speed=next;
        media_->wake.notify_one();
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
}

HRESULT Player::setBands(const Bands& db) noexcept {
    if (!media_ || !media_->ready) return E_UNEXPECTED;
    try {
        effects::adjust(media_->eq, db);
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
}

HRESULT Player::setVolume(double volume) noexcept {
    if (!media_ || !media_->ready) return E_UNEXPECTED;
    try {
        // The UI master is 0..1, but a peak-checked track correction can boost quiet material.
        media_->input.OutgoingGain(std::max(volume,0.));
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
        return m.visual.at(m.submitted-std::min(m.submitted,queued),bands,marker);
    } catch (...) { return {}; }
}

Player::State Player::state() const noexcept {
    if (!media_ || !media_->ready) return {};
    try {
        auto& m=*media_;
        std::lock_guard lock(m.mutex);
        auto queued=m.input.QueuedSampleCount();
        auto seconds=static_cast<double>(m.submitted-std::min(m.submitted,queued))/m.sampleRate;
        return {seconds,m.duration,m.input.PlaybackSpeedFactor(),m.playing,m.duration>0,
                m.input.OutgoingGain(),m.lastBlock,queued*m.channels*sizeof(float)};
    } catch (...) { return {}; }
}
