#include "taoyao/Message.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <exception>

#include "taoyao/Log.h"

static std::atomic<int> client_index {0};
static std::atomic<uint32_t> message_index {0};

std::string taoyao::Message::Dump() const {
    nlohmann::json json;
    if (!this->code.empty()) {
        json["code"] = this->code;
    }
    if (!this->message.empty()) {
        json["message"] = this->message;
    }
    // clang-format off
    json["header"] = {
        {"v",      this->header.version},
        {"id",     this->header.id     },
        {"signal", this->header.signal },
    };
    // clang-format on
    json["body"] = this->body.is_null() ? nlohmann::json::object() : this->body;
    return json.dump();
}

bool taoyao::Message::Parse(const std::string& text, Message* message) {
    if (message == nullptr) {
        return false;
    }
    nlohmann::json json;
    try {
        json = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("信令JSON解析异常: %s => %s", e.what(), text.c_str());
        return false;
    }
    if (!json.is_object()) {
        TAOYAO_LOG_WARN("信令JSON格式错误: %s", text.c_str());
        return false;
    }
    // clang-format off
    message->code    = json.value("code", std::string());
    message->message = json.value("message", std::string());
    // clang-format on
    if (!json.contains("header") || !json["header"].is_object()) {
        TAOYAO_LOG_WARN("信令缺少消息头部: %s", text.c_str());
        return false;
    }
    const nlohmann::json& header = json["header"];
    // clang-format off
    message->header.id      = header.value("id",     0LL);
    message->header.signal  = header.value("signal", std::string());
    message->header.version = header.value("v",      std::string(kProtocolVersion));
    // clang-format on
    if (json.contains("body") && !json["body"].is_null()) {
        message->body = json["body"];
    } else {
        message->body = nlohmann::json::object();
    }
    return message->header.id != 0 && !message->header.signal.empty() && message->header.version == kProtocolVersion;
}

taoyao::Message taoyao::MakeMessage(const std::string& signal, nlohmann::json body) {
    int index = message_index.fetch_add(1) % 10000;
    const auto tp = std::chrono::system_clock::now();
    const auto tt = std::chrono::system_clock::to_time_t(tp);
    std::tm local {};
#ifdef _WIN32
    localtime_s(&local, &tt);
#else
    localtime_r(&tt, &local);
#endif
    // clang-format off
    const int64_t id = 100000000000000LL * local.tm_mday +
                       1000000000000LL   * local.tm_hour +
                       10000000000LL     * local.tm_min  +
                       100000000LL       * local.tm_sec  +
                       1000000LL         * client_index  +
                       index;
    // clang-format on
    Message message;
    // clang-format off
    message.header.id      = id;
    message.header.signal  = signal;
    message.header.version = kProtocolVersion;
    message.body           = std::move(body);
    // clang-format on
    return message;
}

void taoyao::Message::set_client_index(int index) {
    client_index = index;
}
