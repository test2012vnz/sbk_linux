#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace sbk::edge::manager::web::detail {
class Executor final {
public:
    using Work = std::function<void()>;
    using ThreadFactory = std::function<std::thread(Work)>;
    explicit Executor(ThreadFactory start = [](Work work) { return std::thread(std::move(work)); }) {
        threads_.reserve(2);
        try {
            for (unsigned i = 0; i < 2; ++i) { threads_.push_back(start([this] { run(); })); }
        } catch (...) { stop(); throw; }
    }
    ~Executor() { stop(); }
    bool submit(Work work) {
        std::lock_guard lock(mutex_);
        if (closing_ || outstanding_ >= 4) { return false; }
        queue_.push_back(std::move(work));
        ++outstanding_;
        wake_.notify_one();
        return true;
    }
    void stop() {
        std::lock_guard stop_lock(stop_mutex_);
        { std::lock_guard lock(mutex_); closing_ = true; }
        wake_.notify_all();
        for (auto& thread : threads_) { if (thread.joinable()) { thread.join(); } }
    }
private:
    void run() {
        for (;;) {
            Work job;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return closing_ || !queue_.empty(); });
                if (queue_.empty()) { return; }
                job = std::move(queue_.front()); queue_.pop_front();
            }
            job();
            { std::lock_guard lock(mutex_); --outstanding_; }
        }
    }
    std::mutex mutex_, stop_mutex_;
    std::condition_variable wake_;
    std::deque<Work> queue_;
    std::vector<std::thread> threads_;
    unsigned outstanding_{};
    bool closing_{};
};
}  // namespace sbk::edge::manager::web::detail
