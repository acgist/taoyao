#include "taoyao/SignalChannel.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

#include "taoyao/Log.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalid = INVALID_SOCKET;
constexpr uintptr_t kInvalidValue = static_cast<uintptr_t>(INVALID_SOCKET);
#else
using NativeSocket = int;
constexpr NativeSocket kInvalid = -1;
constexpr uintptr_t kInvalidValue = static_cast<uintptr_t>(-1);
#endif

static NativeSocket ToNative(uintptr_t value) {
    return static_cast<NativeSocket>(value);
}

static bool SetNonBlocking(NativeSocket handle, bool enabled) {
#ifdef _WIN32
    u_long mode = enabled ? 1 : 0;
    return ioctlsocket(handle, FIONBIO, &mode) == 0;
#else
    const int flags = fcntl(handle, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    const int value = enabled ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return fcntl(handle, F_SETFL, value) == 0;
#endif
}

static void CloseNative(NativeSocket handle) {
    if (handle == kInvalid) {
        return;
    }
#ifdef _WIN32
    closesocket(handle);
#else
    ::close(handle);
#endif
}

static int LastError() {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

static bool IsWouldBlock(int error) {
#ifdef _WIN32
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
#else
    return error == EWOULDBLOCK || error == EAGAIN || error == EINPROGRESS;
#endif
}

static bool IsInterrupted(int error) {
#ifdef _WIN32
    return error == WSAEINTR;
#else
    return error == EINTR;
#endif
}

taoyao::SignalChannel::SignalChannel(taoyao::AppConfig::Signal options, MessageHandler message_handler) {
    this->options = std::move(options);
    this->message_handler = std::move(message_handler);
}

taoyao::SignalChannel::~SignalChannel() {
    this->Stop();
}

bool taoyao::SignalChannel::Start() {
    if (this->running.exchange(true)) {
        return true;
    }
#ifdef _WIN32
    WSADATA data {};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        TAOYAO_LOG_WARN("Socket加载失败");
        this->running.store(false);
        return false;
    }
#endif
    // clang-format off
    this->supervisor = std::thread(&SignalChannel::Supervisor, this);
    this->heartbeat  = std::thread(&SignalChannel::HeartbeatLoop, this);
    // clang-format on
    TAOYAO_LOG_INFO("Socket信令启动");
    return true;
}

void taoyao::SignalChannel::Stop() {
    if (!this->running.exchange(false)) {
        return;
    }
    this->CloseSocket();
    {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        for (auto& value : this->pending) {
            {
                std::lock_guard<std::mutex> guard(value.second->mutex);
                value.second->done = true;
                value.second->cancelled = true;
            }
            value.second->condition.notify_all();
        }
        this->pending.clear();
    }
    if (this->heartbeat.joinable()) {
        this->heartbeat.join();
    }
    if (this->supervisor.joinable()) {
        this->supervisor.join();
    }
#ifdef _WIN32
    WSACleanup();
#endif
    TAOYAO_LOG_INFO("Socket信令关闭");
}

bool taoyao::SignalChannel::Send(const Message& message) {
    std::string text;
    if (!this->Pack(message, &text)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(this->send_mutex);
    const NativeSocket handle = ToNative(this->socket.load());
    if (handle == kInvalid) {
        return false;
    }
    size_t sent = 0;
    while (sent < text.size()) {
        const int result = static_cast<int>(::send(handle, text.data() + sent, static_cast<int>(text.size() - sent), 0));
        if (result == 0) {
            return false;
        }
        if (result < 0) {
            const int error = LastError();
            if (IsWouldBlock(error)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if (IsInterrupted(error)) {
                continue;
            }
            TAOYAO_LOG_WARN("信令发送失败: %d = %s", error, message.header.signal.c_str());
            return false;
        }
        sent += static_cast<size_t>(result);
    }
    return true;
}

bool taoyao::SignalChannel::Request(const Message& message, Message* response, int timeout_ms) {
    auto waiter = std::make_shared<Pending>();
    {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        if (!this->pending.emplace(message.header.id, waiter).second) {
            TAOYAO_LOG_WARN("信令请求重复: %s", message.header.signal.c_str());
            return false;
        }
    }
    if (!this->Send(message)) {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        this->pending.erase(message.header.id);
        TAOYAO_LOG_WARN("信令请求失败: %s", message.header.signal.c_str());
        return false;
    }
    bool done = false;
    bool cancelled = false;
    timeout_ms = std::max(timeout_ms, this->options.request_timeout_ms);
    {
        std::unique_lock<std::mutex> lock(waiter->mutex);
        done = waiter->condition.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&waiter]() {
            return waiter->done;
        });
        cancelled = waiter->cancelled;
        if (done && !cancelled && response != nullptr) {
            *response = std::move(waiter->response);
        }
        if (!done) {
            TAOYAO_LOG_WARN("信令请求超时: %s", message.header.signal.c_str());
        }
        if (cancelled) {
            TAOYAO_LOG_WARN("信令请求取消: %s", message.header.signal.c_str());
        }
    }
    {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        this->pending.erase(message.header.id);
    }
    return done && !cancelled;
}

void taoyao::SignalChannel::Supervisor() {
    int delay = std::max(2000, this->options.reconnect_min_ms);
    while (this->running.load()) {
        if (!this->ConnectSocket()) {
            TAOYAO_LOG_WARN("信令连接失败: %s:%d 等待 %dms 重连", this->options.host.c_str(), this->options.port, delay);
            for (int elapsed = 0; elapsed < delay && this->running.load(); elapsed += 100) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            delay = std::min(std::max(delay * 2, this->options.reconnect_min_ms), this->options.reconnect_max_ms);
            continue;
        }
        delay = std::max(2000, this->options.reconnect_min_ms);
        TAOYAO_LOG_INFO("信令连接成功: %s:%d", this->options.host.c_str(), this->options.port);
        this->online.store(true);
        std::thread read_loop_thread(&SignalChannel::ReadLoop, this);
        if (this->open_handler) {
            try {
                this->open_handler();
            } catch (const std::exception& e) {
                TAOYAO_LOG_ERROR("信令连接回调异常: %s", e.what());
            }
        }
        if (read_loop_thread.joinable()) {
            read_loop_thread.join();
        }
        TAOYAO_LOG_INFO("信令连接断开: %s:%d", this->options.host.c_str(), this->options.port);
        this->online.store(false);
        this->CloseSocket();
        if (this->close_handler) {
            try {
                this->close_handler();
            } catch (const std::exception& e) {
                TAOYAO_LOG_ERROR("信令断开回调异常: %s", e.what());
            }
        }
        if (!this->running.load()) {
            break;
        }
        for (int elapsed = 0; elapsed < delay && this->running.load(); elapsed += 100) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

bool taoyao::SignalChannel::ConnectSocket() {
    addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* result = nullptr;
    const std::string port = std::to_string(this->options.port);
    if (getaddrinfo(this->options.host.c_str(), port.c_str(), &hints, &result) != 0) {
        TAOYAO_LOG_WARN("信令地址解析失败: %s:%d", this->options.host.c_str(), this->options.port);
        return false;
    }
    NativeSocket connected = kInvalid;
    for (addrinfo* address = result; address != nullptr; address = address->ai_next) {
        const NativeSocket handle = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (handle == kInvalid) {
            continue;
        }
        SetNonBlocking(handle, true);
        const int connect_result = ::connect(handle, address->ai_addr, static_cast<int>(address->ai_addrlen));
        bool success = connect_result == 0;
        if (!success) {
            const int error = LastError();
            const bool connecting = IsWouldBlock(error);
            if (connecting) {
                fd_set write_set;
                fd_set error_set;
                FD_ZERO(&write_set);
                FD_ZERO(&error_set);
                FD_SET(handle, &write_set);
                FD_SET(handle, &error_set);
                timeval timeout {};
                timeout.tv_sec = this->options.connect_timeout_ms / 1000;
                timeout.tv_usec = (this->options.connect_timeout_ms % 1000) * 1000;
#ifdef _WIN32
                const int selected = ::select(0, nullptr, &write_set, &error_set, &timeout);
#else
                const int selected = ::select(handle + 1, nullptr, &write_set, &error_set, &timeout);
#endif
                if (selected > 0 && FD_ISSET(handle, &write_set) && !FD_ISSET(handle, &error_set)) {
                    int optval = 0;
                    socklen_t optlen = sizeof(optval);
                    getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&optval), &optlen);
                    success = optval == 0;
                }
            }
        }
        if (success) {
            SetNonBlocking(handle, false);
            int value = 1;
            setsockopt(handle, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&value), sizeof(value));
            setsockopt(handle, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&value), sizeof(value));
            connected = handle;
            break;
        }
        CloseNative(handle);
    }
    freeaddrinfo(result);
    if (connected == kInvalid) {
        return false;
    }
    this->socket.store(static_cast<uintptr_t>(connected));
    return true;
}

void taoyao::SignalChannel::CloseSocket() {
    std::lock_guard<std::mutex> lock(this->send_mutex);
    const uintptr_t value = this->socket.exchange(kInvalidValue);
    const NativeSocket handle = ToNative(value);
    if (handle == kInvalid) {
        return;
    }
    TAOYAO_LOG_WARN("关闭信令连接");
#ifdef _WIN32
    ::shutdown(handle, SD_BOTH);
#else
    ::shutdown(handle, SHUT_RDWR);
#endif
    CloseNative(handle);
}

void taoyao::SignalChannel::ReadLoop() {
    const size_t limit = this->options.max_frame_size;
    while (this->running.load()) {
        uint8_t length_buffer[2] = {0, 0};
        if (!this->ReadExact(length_buffer, sizeof(length_buffer))) {
            break;
        }
        const size_t length = (static_cast<size_t>(length_buffer[0]) << 8) | length_buffer[1];
        if (length == 0) {
            continue;
        }
        if (length > limit) {
            TAOYAO_LOG_WARN("信令消息长度错误: %zu", length);
            break;
        }
        std::string cipher(length, '\0');
        if (!this->ReadExact(reinterpret_cast<uint8_t*>(&cipher[0]), length)) {
            break;
        }
        if (this->options.encrypt == "DES") {
            // TODO
        } else {
            this->Dispatch(cipher);
        }
    }
}

void taoyao::SignalChannel::HeartbeatLoop() {
    if (!this->heartbeat_provider) {
        TAOYAO_LOG_WARN("没有设置心跳提供函数");
        return;
    }
    int elapsed = 0;
    const int heartbeat_ms = std::max(1000, this->options.heartbeat_ms);
    while (this->running.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        elapsed += 1000;
        if (elapsed < heartbeat_ms) {
            continue;
        }
        elapsed = 0;
        if (!this->online.load()) {
            continue;
        }
        nlohmann::json body;
        try {
            body = this->heartbeat_provider();
        } catch (...) {
            body = nlohmann::json::object();
        }
        this->Send(MakeMessage("client::heartbeat", std::move(body)));
    }
}

bool taoyao::SignalChannel::Pack(const Message& message, std::string* text) {
    const std::string payload = message.Dump();
    if (payload.empty()) {
        TAOYAO_LOG_WARN("信令导出失败: %s", message.header.signal.c_str());
        return false;
    }
    std::string body;
    if (this->options.encrypt == "DES") {
        // TODO
    } else {
        body = payload;
    }
    text->clear();
    text->reserve(body.size() + 2);
    const auto length = static_cast<uint16_t>(body.size());
    text->push_back(static_cast<char>((length >> 8) & 0xFF));
    text->push_back(static_cast<char>(length & 0xFF));
    text->append(body);
    return true;
}

bool taoyao::SignalChannel::ReadExact(uint8_t* buffer, size_t length) {
    const NativeSocket handle = ToNative(this->socket.load());
    if (handle == kInvalid) {
        return false;
    }
    size_t received = 0;
    while (received < length) {
        if (!this->running.load()) {
            return false;
        }
        const int result = static_cast<int>(
            ::recv(handle, reinterpret_cast<char*>(buffer + received), static_cast<int>(length - received), 0)
        );
        if (result == 0) {
            return false;
        }
        if (result < 0) {
            const int error = LastError();
            if (IsWouldBlock(error)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if (IsInterrupted(error)) {
                continue;
            }
            return false;
        }
        received += static_cast<size_t>(result);
    }
    return true;
}

void taoyao::SignalChannel::Dispatch(const std::string& text) {
    // TAOYAO_LOG_DEBUG("信令通道信令消息: %s", text.c_str());
    Message message;
    if (!Message::Parse(text, &message)) {
        return;
    }
    std::shared_ptr<Pending> waiter;
    {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        const auto iterator = this->pending.find(message.header.id);
        if (iterator != this->pending.end()) {
            waiter = iterator->second;
        }
    }
    if (waiter != nullptr) {
        {
            std::lock_guard<std::mutex> lock(waiter->mutex);
            waiter->done = true;
            waiter->response = message;
        }
        waiter->condition.notify_all();
        return;
    }
    if (this->message_handler) {
        this->message_handler(message);
    }
}
