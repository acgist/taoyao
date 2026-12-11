#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "taoyao/SignalChannel.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

#include "taoyao/Log.h"

#include "cryptopp/des.h"
#include "cryptopp/filters.h"
#include "cryptopp/modes.h"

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

static std::string DesEcbEncrypt(const std::string& plain, const CryptoPP::byte key[8]) {
    std::string cipher;
    CryptoPP::ECB_Mode<CryptoPP::DES>::Encryption enc;
    enc.SetKey(key, CryptoPP::DES::DEFAULT_KEYLENGTH);
    CryptoPP::StringSource ss(
        plain,
        true,
        new CryptoPP::StreamTransformationFilter(
            enc, new CryptoPP::StringSink(cipher), CryptoPP::StreamTransformationFilter::PKCS_PADDING
        )
    );
    return cipher;
}

static std::string DesEcbDecrypt(const std::string& cipher, const CryptoPP::byte key[8]) {
    std::string plain;
    CryptoPP::ECB_Mode<CryptoPP::DES>::Decryption dec;
    dec.SetKey(key, CryptoPP::DES::DEFAULT_KEYLENGTH);
    CryptoPP::StringSource ss(
        cipher,
        true,
        new CryptoPP::StreamTransformationFilter(
            dec, new CryptoPP::StringSink(plain), CryptoPP::StreamTransformationFilter::PKCS_PADDING
        )
    );
    return plain;
}

namespace taoyao {

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalid = INVALID_SOCKET;
constexpr uintptr_t kInvalidValue = static_cast<uintptr_t>(INVALID_SOCKET);
#else
using NativeSocket = int;
constexpr NativeSocket kInvalid = -1;
constexpr uintptr_t kInvalidValue = static_cast<uintptr_t>(-1);
#endif

namespace {

NativeSocket ToNative(uintptr_t value) {
    return static_cast<NativeSocket>(value);
}

void SleepMs(int milliseconds) {
    if (milliseconds <= 0) {
        return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

bool SetNonBlocking(NativeSocket handle, bool enabled) {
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

void CloseNative(NativeSocket handle) {
    if (handle == kInvalid) {
        return;
    }
#ifdef _WIN32
    closesocket(handle);
#else
    ::close(handle);
#endif
}

int LastError() {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

bool IsWouldBlock(int error) {
#ifdef _WIN32
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
#else
    return error == EWOULDBLOCK || error == EAGAIN || error == EINPROGRESS;
#endif
}

bool IsInterrupted(int error) {
#ifdef _WIN32
    return error == WSAEINTR;
#else
    return error == EINTR;
#endif
}

} // namespace

SignalChannel::SignalChannel(taoyao::AppConfig::Signal value, MessageHandler message_handler) {
    this->options = std::move(value);
    this->handler = std::move(message_handler);
}

SignalChannel::~SignalChannel() {
    this->Stop();
}

bool SignalChannel::Start() {
    if (this->running.exchange(true)) {
        return true;
    }
#ifdef _WIN32
    WSADATA data {};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        TAOYAO_LOG_ERROR("WinSock初始化失败");
        this->running.store(false);
        return false;
    }
#endif
    this->supervisor = std::thread(&SignalChannel::Supervisor, this);
    if (this->options.heartbeat_ms > 0) {
        this->heartbeat = std::thread(&SignalChannel::HeartbeatLoop, this);
    }
    TAOYAO_LOG_INFO("Socket信令启动：%s:%d", this->options.host.c_str(), this->options.port);
    return true;
}

void SignalChannel::Stop() {
    if (!this->running.exchange(false)) {
        return;
    }
    this->CloseSocket();
    // 唤醒所有等待中的同步请求，避免关闭时阻塞
    {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        for (auto& item : this->pending) {
            std::lock_guard<std::mutex> guard(item.second->mutex);
            item.second->cancelled = true;
            item.second->done = true;
        }
        for (auto& item : this->pending) {
            item.second->condition.notify_all();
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

bool SignalChannel::Send(const Message& message) {
    std::string frame;
    if (!this->Encode(message, &frame)) {
        return false;
    }
    return this->WriteFrame(frame);
}

bool SignalChannel::Request(const Message& message, Message* response, int timeout_ms) {
    if (message.header.id == 0) {
        TAOYAO_LOG_WARN("同步请求缺少消息ID：%s", message.header.signal.c_str());
        return false;
    }
    auto waiter = std::make_shared<Pending>();
    {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        this->pending[message.header.id] = waiter;
    }
    if (!this->Send(message)) {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        this->pending.erase(message.header.id);
        TAOYAO_LOG_WARN("同步请求发送失败：%s", message.header.signal.c_str());
        return false;
    }
    bool done = false;
    bool cancelled = false;
    {
        std::unique_lock<std::mutex> lock(waiter->mutex);
        done = waiter->condition.wait_for(lock, std::chrono::milliseconds(this->EffectiveTimeout(timeout_ms)), [&waiter]() {
            return waiter->done;
        });
        cancelled = waiter->cancelled;
        if (done && !cancelled && response != nullptr) {
            *response = waiter->response;
        }
        if (!done) {
            TAOYAO_LOG_WARN(
                "同步请求超时：%s - %lld", message.header.signal.c_str(), static_cast<long long>(message.header.id)
            );
        } else if (cancelled) {
            TAOYAO_LOG_WARN("同步请求取消：%s", message.header.signal.c_str());
        }
    }
    {
        std::lock_guard<std::mutex> lock(this->pending_mutex);
        this->pending.erase(message.header.id);
    }
    return done && !cancelled;
}

int SignalChannel::EffectiveTimeout(int timeout_ms) const {
    if (timeout_ms > 0) {
        return timeout_ms;
    }
    return this->options.request_timeout_ms > 0 ? this->options.request_timeout_ms : 5000;
}

size_t SignalChannel::FrameLimit() const {
    const size_t value = this->options.max_frame_size == 0 ? 65535 : this->options.max_frame_size;
    // 长度字段只有两个字节
    return std::min<size_t>(value, 65535);
}

bool SignalChannel::Encode(const Message& message, std::string* frame) {
    const std::string payload = message.Dump();
    if (payload.empty()) {
        TAOYAO_LOG_ERROR("信令序列化失败：%s", message.header.signal.c_str());
        return false;
    }
    std::string body = payload;
    if (body.size() > this->FrameLimit()) {
        TAOYAO_LOG_ERROR("信令消息过大：%zu - %s", body.size(), message.header.signal.c_str());
        return false;
    }
    frame->clear();
    frame->reserve(body.size() + 2);
    const auto length = static_cast<uint16_t>(body.size());
    frame->push_back(static_cast<char>((length >> 8) & 0xFF));
    frame->push_back(static_cast<char>(length & 0xFF));
    frame->append(body);
    return true;
}

bool SignalChannel::WriteFrame(const std::string& frame) {
    std::lock_guard<std::mutex> lock(this->write_mutex);
    const NativeSocket handle = ToNative(this->socket.load());
    if (handle == kInvalid) {
        return false;
    }
    size_t sent = 0;
    while (sent < frame.size()) {
        const int result = static_cast<int>(::send(handle, frame.data() + sent, static_cast<int>(frame.size() - sent), 0));
        if (result <= 0) {
            const int error = LastError();
            if (result < 0 && IsWouldBlock(error)) {
                SleepMs(2);
                continue;
            }
            if (result < 0 && IsInterrupted(error)) {
                continue;
            }
            TAOYAO_LOG_WARN("信令发送失败：%d", error);
            return false;
        }
        sent += static_cast<size_t>(result);
    }
    return true;
}

bool SignalChannel::ReadExact(uint8_t* buffer, size_t length) {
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
                SleepMs(2);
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

bool SignalChannel::ConnectSocket() {
    addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* result = nullptr;
    const std::string port = std::to_string(this->options.port);
    if (getaddrinfo(this->options.host.c_str(), port.c_str(), &hints, &result) != 0) {
        TAOYAO_LOG_WARN("信令地址解析失败：%s:%d", this->options.host.c_str(), this->options.port);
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
        bool ok = connect_result == 0;
        if (!ok) {
            const int error = LastError();
            const bool in_progress = IsWouldBlock(error);
            if (in_progress) {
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
                    int so_error = 0;
                    socklen_t so_length = sizeof(so_error);
                    getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_error), &so_length);
                    ok = so_error == 0;
                }
            }
        }
        if (ok) {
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

void SignalChannel::CloseSocket() {
    std::lock_guard<std::mutex> lock(this->write_mutex);
    const uintptr_t value = this->socket.exchange(kInvalidValue);
    const NativeSocket handle = ToNative(value);
    if (handle == kInvalid) {
        return;
    }
#ifdef _WIN32
    ::shutdown(handle, SD_BOTH);
#else
    ::shutdown(handle, SHUT_RDWR);
#endif
    CloseNative(handle);
}

void SignalChannel::ReadLoop() {
    const size_t limit = this->FrameLimit();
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
            TAOYAO_LOG_ERROR("信令消息长度异常：%zu", length);
            break;
        }
        std::string cipher_text(length, '\0');
        if (!this->ReadExact(reinterpret_cast<uint8_t*>(&cipher_text[0]), length)) {
            break;
        }
        std::string text = cipher_text;
        this->Dispatch(text);
    }
    if (this->running.load()) {
        TAOYAO_LOG_WARN("信令通道读取结束");
    }
}

void SignalChannel::Dispatch(const std::string& text) {
    Message message;
    if (!Message::Parse(text, &message)) {
        return;
    }
    if (message.header.id != 0) {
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
                waiter->response = message;
                waiter->done = true;
            }
            waiter->condition.notify_all();
            return;
        }
    }
    if (this->handler) {
        this->handler(message);
    }
}

void SignalChannel::Supervisor() {
    int delay = std::max(100, this->options.reconnect_min_ms);
    while (this->running.load()) {
        if (!this->ConnectSocket()) {
            TAOYAO_LOG_WARN("信令连接失败：%s:%d（%d毫秒后重试）", this->options.host.c_str(), this->options.port, delay);
            for (int elapsed = 0; elapsed < delay && this->running.load(); elapsed += 100) {
                SleepMs(100);
            }
            delay = std::min(std::max(delay * 2, this->options.reconnect_min_ms), this->options.reconnect_max_ms);
            continue;
        }
        delay = std::max(100, this->options.reconnect_min_ms);
        this->online.store(true);
        TAOYAO_LOG_INFO("信令连接成功：%s:%d", this->options.host.c_str(), this->options.port);

        std::thread reader(&SignalChannel::ReadLoop, this);
        if (this->open_handler) {
            try {
                this->open_handler();
            } catch (const std::exception& e) {
                TAOYAO_LOG_ERROR("信令连接回调异常：%s", e.what());
            }
        }
        if (reader.joinable()) {
            reader.join();
        }
        this->online.store(false);
        this->CloseSocket();
        TAOYAO_LOG_WARN("信令连接断开");
        if (this->close_handler) {
            try {
                this->close_handler();
            } catch (const std::exception& e) {
                TAOYAO_LOG_ERROR("信令断开回调异常：%s", e.what());
            }
        }
        if (!this->running.load() || !this->options.reconnect) {
            break;
        }
        for (int elapsed = 0; elapsed < delay && this->running.load(); elapsed += 100) {
            SleepMs(100);
        }
    }
}

void SignalChannel::HeartbeatLoop() {
    const int heartbeat_ms = std::max(1000, this->options.heartbeat_ms);
    int elapsed = 0;
    while (this->running.load()) {
        SleepMs(200);
        elapsed += 200;
        if (elapsed < heartbeat_ms) {
            continue;
        }
        elapsed = 0;
        if (!this->online.load() || !this->heartbeat_provider) {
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

} // namespace taoyao
