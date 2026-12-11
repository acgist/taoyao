#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace taoyao {

/**
 * 串行任务执行器
 *
 * 所有 WebRTC / Mediasoup 操作都在同一个线程执行，避免多线程竞争。
 */
class TaskRunner {
private:
    std::thread worker;
    std::mutex mutex;
    std::condition_variable condition;
    std::deque<std::function<void()>> tasks;
    std::atomic<bool> started {false};
    std::atomic<std::thread::id> thread_id {};
private:
    void Loop();
public:
    TaskRunner() = default;
    ~TaskRunner();
public:
    bool running() const {
        return this->started.load();
    }
    void Start(const std::string& name);
    void Stop();
    void Post(std::function<void()> task);
    bool IsCurrentThread() const;
};

} // namespace taoyao
