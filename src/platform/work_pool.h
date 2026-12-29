#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace platform {

// Small bounded worker pool shared by shell icon extraction, thumbnail decoding and drives
// snapshots. Previously each request spawned a detached std::thread: a cold heavy-folder
// navigation created ~25-30 short-lived threads (COM STA init, stacks, handles) that piled up
// behind the serialized shell call mutex. A fixed pool keeps the thread count flat.
class WorkPool {
public:
    explicit WorkPool(size_t workers)
    {
        workers_.reserve(workers);
        for (size_t i = 0; i < workers; ++i)
            workers_.emplace_back([this]() { run(); });
    }

    ~WorkPool()
    {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable())
                t.join();
        }
    }

    WorkPool(const WorkPool&) = delete;
    WorkPool& operator=(const WorkPool&) = delete;

    void post(std::function<void()> job)
    {
        if (!job)
            return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stop_)
                return;
            queue_.push_back(std::move(job));
        }
        cv_.notify_one();
    }

    size_t worker_count() const { return workers_.size(); }

private:
    void run()
    {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this]() { return stop_ || !queue_.empty(); });
                if (stop_)
                    return;
                job = std::move(queue_.front());
                queue_.pop_front();
            }
            job();
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    std::vector<std::thread> workers_;
    bool stop_ = false;
};

// Two workers cover the serialized shell-image path plus disk-cache/thumbnail work without
// letting bursts fan out into a thread per visible item.
inline WorkPool& shared_work_pool()
{
    static WorkPool pool(2);
    return pool;
}

}  // namespace platform
