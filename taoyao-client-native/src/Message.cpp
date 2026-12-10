#include "taoyao/Message.h"

#include <chrono>
#include <ctime>
#include <exception>

#include "taoyao/Log.h"

namespace taoyao {

std::string Message::Dump() const {
    nlohmann::json json;
    json["header"] = {
        {"v", this->header.version},
        {"id", this->header.id},
        {"signal", this->header.signal},
    };
    json["body"] = this->body.is_null() ? nlohmann::json::object() : this->body;
    if (!this->code.empty()) {
        json["code"] = this->code;
    }
    if (!this->message.empty()) {
        json["message"] = this->message;
    }
    return json.dump();
}

bool Message::Parse(const std::string& text, Message* message) {
    if (message == nullptr) {
        return false;
    }
    nlohmann::json json;
    try {
        json = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        TAOYAO_LOG_WARN("信令JSON解析失败：%s - %s", e.what(), text.c_str());
        return false;
    }
    if (!json.is_object()) {
        TAOYAO_LOG_WARN("信令JSON格式错误：%s", text.c_str());
        return false;
    }
    message->code = json.value("code", std::string());
    message->message = json.value("message", std::string());
    if (!json.contains("header") || !json["header"].is_object()) {
        TAOYAO_LOG_WARN("信令缺少消息头部：%s", text.c_str());
        return false;
    }
    const nlohmann::json& header = json["header"];
    message->header.version = header.value("v", std::string(kProtocolVersion));
    message->header.id = header.value("id", static_cast<int64_t>(0));
    message->header.signal = header.value("signal", std::string());
    if (json.contains("body") && !json["body"].is_null()) {
        message->body = json["body"];
    } else {
        message->body = nlohmann::json::object();
    }
    return !message->header.signal.empty() || message->header.id != 0;
}

Message MakeMessage(const std::string& signal, nlohmann::json body) {
    static std::atomic<int> index {0};
    int v = index.load();
    do {
        v = index.fetch_add(1);
        if (v >= 100000000) {
            if (index.compare_exchange_strong(v, 0)) {
                break;
            }
        } else {
            break;
        }
    } while (true);
    const auto tp = std::chrono::system_clock::now();
    const auto tt = std::chrono::system_clock::to_time_t(tp);
    std::tm local {};
#ifdef _WIN32
    localtime_s(&local, &tt);
#else
    localtime_r(&tt, &local);
#endif
    // clang-format off
    int id = 100000000000000LL * local.tm_mday +
             1000000000000LL   * local.tm_hour +
             10000000000LL     * local.tm_min  +
             100000000LL       * local.tm_sec  +
             index;
    // clang-format on
    Message message;
    message.header.id = id;
    message.header.signal = signal;
    message.body = body.is_null() ? nlohmann::json::object() : std::move(body);
    return message;
}

} // namespace taoyao