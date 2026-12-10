#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace taoyao {

class TaskRunner {
private:
    std::thread worker;
    std::mutex mutex;
    std::condition_variable condition;
    std::deque<std::function<void()>> tasks;
    bool started = false;
    std::thread::id thread_id;
private:
    void Loop();
public:
    TaskRunner() = default;
    ~TaskRunner();
public:
    bool running() const {
        return this->started;
    };
    void Start(const std::string& name);
    void Stop();
    void Post(std::function<void()> task);
    bool IsCurrentThread() const;
};

} // namespace taoyao