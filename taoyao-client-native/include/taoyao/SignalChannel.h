#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "taoyao/AppConfig.h"
#include "taoyao/Message.h"

namespace taoyao {

class SignalChannel {
public:
    // clang-format off
    using OpenHandler       = std::function<void()>;
    using CloseHandler      = std::function<void()>;
    using MessageHandler    = std::function<void(const Message&)>;
    using HeartbeatProvider = std::function<nlohmann::json()>;
    // clang-format on
private:
    struct Pending {
        std::mutex mutex;
        std::condition_variable condition;
        bool done = false;
        bool cancelled = false;
        Message response;
    };

    // clang-format off
    OpenHandler       open_handler;
    CloseHandler      close_handler;
    MessageHandler    message_handler;
    HeartbeatProvider heartbeat_provider;
    // clang-format on
    taoyao::AppConfig::Signal options;
    std::atomic<bool> online {false};
    std::atomic<bool> running {false};
    std::atomic<uintptr_t> socket {~static_cast<uintptr_t>(0)};
    std::mutex send_mutex;
    std::mutex pending_mutex;
    std::map<int64_t, std::shared_ptr<Pending>> pending;
    std::thread supervisor;
    std::thread heartbeat;
public:
    SignalChannel(taoyao::AppConfig::Signal value, MessageHandler handler);
    ~SignalChannel();
public:
    void SetOpenHandler(OpenHandler value) {
        this->open_handler = std::move(value);
    }

    void SetCloseHandler(CloseHandler value) {
        this->close_handler = std::move(value);
    }

    void SetHeartbeatProvider(HeartbeatProvider value) {
        this->heartbeat_provider = std::move(value);
    }

    bool connected() const {
        return this->online.load();
    }

    bool Start();
    void Stop();
    bool Send(const Message& message);
    bool Request(const Message& message, Message* response, int timeout_ms = -1);
private:
    void Supervisor();
    bool ConnectSocket();
    void CloseSocket();
    void ReadLoop();
    void HeartbeatLoop();
    bool Pack(const Message& message, std::string* text);
    bool ReadExact(uint8_t* buffer, size_t length);
    void Dispatch(const std::string& text);
};

} // namespace taoyao
