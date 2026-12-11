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

/**
 * 暂时支持明文信令通道，加密自行实现。
 */
class SignalChannel {
public:
    using MessageHandler = std::function<void(const Message&)>;
    using OpenHandler = std::function<void()>;
    using CloseHandler = std::function<void()>;
    using HeartbeatProvider = std::function<nlohmann::json()>;

    SignalChannel(taoyao::AppConfig::Signal value, MessageHandler handler);
    ~SignalChannel();

    SignalChannel(const SignalChannel&) = delete;
    SignalChannel& operator=(const SignalChannel&) = delete;

    void SetOpenHandler(OpenHandler value) {
        this->open_handler = std::move(value);
    }
    void SetCloseHandler(CloseHandler value) {
        this->close_handler = std::move(value);
    }
    void SetHeartbeatProvider(HeartbeatProvider value) {
        this->heartbeat_provider = std::move(value);
    }

    bool Start();
    void Stop();

    bool Send(const Message& message);

    bool Request(const Message& message, Message* response, int timeout_ms = -1);

    bool connected() const {
        return this->online.load();
    }
private:
    struct Pending {
        std::mutex mutex;
        std::condition_variable condition;
        bool done = false;
        bool cancelled = false;
        Message response;
    };

    void Supervisor();
    bool ConnectSocket();
    void ReadLoop();
    void HeartbeatLoop();
    void CloseSocket();

    bool WriteFrame(const std::string& payload);
    bool ReadExact(uint8_t* buffer, size_t length);
    void Dispatch(const std::string& text);

    bool Encode(const Message& message, std::string* frame);
    size_t FrameLimit() const;
    int EffectiveTimeout(int timeout_ms) const;

    taoyao::AppConfig::Signal options;
    MessageHandler handler;
    OpenHandler open_handler;
    CloseHandler close_handler;
    HeartbeatProvider heartbeat_provider;

    std::atomic<bool> running {false};
    std::atomic<bool> online {false};
    std::atomic<uintptr_t> socket {~static_cast<uintptr_t>(0)};

    std::mutex write_mutex;
    std::mutex pending_mutex;
    std::map<int64_t, std::shared_ptr<Pending>> pending;

    std::thread supervisor;
    std::thread heartbeat;
};

} // namespace taoyao
