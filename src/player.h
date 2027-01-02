#pragma once
#include <windows.h>
#include <memory>
#include <string>
#include "sound.h"
#include "cue.h"
#include "spectrum.h"

namespace navidrome {struct Connection;}

// Playback notifications are posted from Windows media threads to the UI.
// wParam identifies the open request. lParam is the HRESULT or the seek generation.
class Player {
public:
    static constexpr UINT opened = WM_APP + 1;
    static constexpr UINT ended  = WM_APP + 2;
    static constexpr UINT failed = WM_APP + 3;

    static constexpr UINT buffered = WM_APP + 9;
    static constexpr UINT previewReady = WM_APP + 13;
    static constexpr UINT boundary = WM_APP + 16;
    static constexpr size_t maxQueueBytes = 1024*1024;

    struct State {
        double seconds{};
        double duration{};
        double rate{1.0};
        bool playing{};
        bool canSeek{};
        double gain{};
        bool lastBlock{};
        uint64_t queuedBytes{};
        bool keepPitch{};
    };

    explicit Player(HWND window);
    ~Player();
    HRESULT open(const std::wstring& path, double volume, bool analyzeSpectrum=true,AudioRange range={},
                 std::shared_ptr<const navidrome::Connection> connection={}) noexcept;
    void setBoundary(double seconds);
    bool acceptsBoundary(WPARAM request,LPARAM generation) const;
    void enableSpectrum(bool enabled);
    void close(bool waitForRelease=true) noexcept;
    bool active() const { return media_ != nullptr; }
    WPARAM requestId() const { return request_; }
    bool accepts(WPARAM request) const { return active() && request == request_; }
    bool acceptsEnd(WPARAM request,LPARAM generation) const;
    HRESULT play(bool playing) noexcept;
    HRESULT seek(double seconds) noexcept;
    HRESULT setRate(double rate,bool keepPitch=false) noexcept;
    HRESULT setBands(const Bands& db,bool dragging=false) noexcept;
    HRESULT applyPreview() noexcept;
    EqResponse response(const Bands& target) const;
    unsigned eqSampleRate() const noexcept;
    HRESULT setVolume(double volume) noexcept;
    State state() const noexcept;
    spectrum::Levels spectrumAtPlayback(int bands,spectrum::Marker* marker=nullptr) const noexcept;

private:
    struct Media;
    struct Worker;
    std::unique_ptr<Worker> worker_;
    std::shared_ptr<Media> media_;
    HWND window_;
    WPARAM request_{};
};
