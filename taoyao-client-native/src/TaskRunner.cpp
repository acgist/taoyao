#include "taoyao/TaskRunner.h"

#include <exception>

#include "taoyao/Log.h"

taoyao::TaskRunner::~TaskRunner() {
    this->Stop();
}

void taoyao::TaskRunner::Start(const std::string& name) {
    std::lock_guard<std::mutex> lock(this->mutex);
    if (this->started.load()) {
        return;
    }
    this->started.store(true);
    try {
        this->worker = std::thread([this, name]() {
            this->thread_id.store(std::this_thread::get_id());
            TAOYAO_LOG_INFO("任务线程开始: %s", name.c_str());
            this->Loop();
            TAOYAO_LOG_INFO("任务线程结束: %s", name.c_str());
        });
    } catch (...) {
        this->started.store(false);
        throw;
    }
}

void taoyao::TaskRunner::Stop() {
    {
        std::lock_guard<std::mutex> lock(this->mutex);
        if (!this->started.load()) {
            return;
        }
        this->started.store(false);
    }
    this->condition.notify_all();
    if (this->worker.joinable()) {
        this->worker.join();
    }
    {
        std::lock_guard<std::mutex> lock(this->mutex);
        this->tasks.clear();
    }
    this->thread_id.store(std::thread::id {});
}

void taoyao::TaskRunner::Post(std::function<void()> task) {
    if (!task) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(this->mutex);
        if (!this->started.load()) {
            return;
        }
        this->tasks.push_back(std::move(task));
    }
    this->condition.notify_one();
}

bool taoyao::TaskRunner::IsCurrentThread() const {
    return this->thread_id.load() == std::this_thread::get_id();
}

void taoyao::TaskRunner::Loop() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(this->mutex);
            this->condition.wait(lock, [this]() {
                return !this->started.load() || !this->tasks.empty();
            });
            if (!this->started.load() && this->tasks.empty()) {
                return;
            }
            task = std::move(this->tasks.front());
            this->tasks.pop_front();
        }
        try {
            task();
        } catch (const std::exception& e) {
            TAOYAO_LOG_ERROR("任务执行异常: %s", e.what());
        } catch (...) {
            TAOYAO_LOG_ERROR("任务执行异常: 未知异常");
        }
    }
}
