#include "meter.h"
#include <winrt/base.h>

void Meter::cancel(const std::filesystem::path& keep) {
    std::lock_guard lock(mutex_);
    if (requested_.empty() || (!keep.empty() && samePath(requested_,keep))) return;
    interrupt_.request_stop();
    queued_=false;
    requested_.clear();
    result_.reset();
    stamp_={};
}

void Meter::request(const std::filesystem::path& path,FileStamp stamp,AudioRange range) {
    std::lock_guard lock(mutex_);
    if (range_==range && samePath(requested_,path) && (!stamp.modified || !stamp_.modified || stamp_==stamp)) return;
    interrupt_.request_stop();
    interrupt_=std::stop_source{};
    result_.reset();
    requested_=path;
    stamp_=stamp;
    range_=range;
    queued_=!path.empty();
    if (!queued_) return;
    if (!thread_.joinable()) thread_=std::jthread([this](std::stop_token stop){run(stop);});
    signal_.notify_one();
}

std::optional<Meter::Result> Meter::take() {
    std::lock_guard lock(mutex_);
    if (!result_) return {};
    requested_.clear();
    stamp_={};
    auto result=std::move(result_);
    result_.reset();
    return result;
}

void Meter::run(std::stop_token stop) {
    winrt::init_apartment();
    while (!stop.stop_requested()) {
        Result result;
        std::stop_source cancel;
        {
            std::unique_lock lock(mutex_);
            signal_.wait(lock,stop,[&]{return queued_;});
            if (stop.stop_requested()) break;
            queued_=false;
            result.path=requested_;
            result.range=range_;
            cancel=interrupt_;
        }
        std::stop_callback onExit(stop,[&] { cancel.request_stop(); });
        result.stamp=fileStamp(result.path);
        if (result.stamp.modified)
            result.level=measureFile(result.path,cancel.get_token(),result.range);
        result.changed=result.stamp!=fileStamp(result.path);
        if (result.changed) result.level={};
        std::lock_guard lock(mutex_);
        if (cancel.stop_requested()) continue;
        result_=std::move(result);
        PostMessageW(window_,ready,0,0);
    }
    winrt::uninit_apartment();
}
