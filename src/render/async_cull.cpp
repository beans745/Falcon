#include "falcon/render/async_cull.hpp"

#include <utility>

namespace falcon {

CullWorker::CullWorker() { thread_ = std::thread([this] { loop(); }); }

CullWorker::~CullWorker() { stop(); }

void CullWorker::loop() {
    for (;;) {
        std::function<void()> work;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stopping_ || job_ != nullptr; });
            if (stopping_) return;
            // (emptied by exchange, not left to the move: libc++, the library on Android and macOS, leaves a small moved-from
            // std::function holding its target, and the job then ran again and again under the thread that owns its data)
            work = std::exchange(job_, nullptr);
        }
        work();
        work = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            running_ = false;
        }
        cv_.notify_all();
    }
}

bool CullWorker::start(std::function<void()> job) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_ || stopping_) return false;
    job_ = std::move(job);
    running_ = true;
    cv_.notify_one();
    return true;
}

void CullWorker::wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this] { return !running_; });
}

bool CullWorker::busy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return running_;
}

void CullWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

}  // namespace falcon
