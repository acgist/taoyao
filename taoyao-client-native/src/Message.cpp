#include "taoyao/Message.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <exception>

#include "taoyao/Log.h"

namespace taoyao {

namespace {

std::atomic<int> g_client_index {99999};
std::atomic<int> g_message_index {0};

} // namespace

void SetClientIndex(int index) {
    g_client_index.store(index);
}

int ClientIndex() {
    return g_client_index.load();
}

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
    // ID 规则参考 Android IdUtils：日期 + 时分秒 + 终端索引 + 自增索引
    int index = g_message_index.fetch_add(1);
    if (index > 999) {
        g_message_index.store(1);
        index = 0;
    }
    const auto tp = std::chrono::system_clock::now();
    const auto tt = std::chrono::system_clock::to_time_t(tp);
    std::tm local {};
#ifdef _WIN32
    localtime_s(&local, &tt);
#else
    localtime_r(&tt, &local);
#endif
    // clang-format off
    const int64_t id = 100000000000000LL * local.tm_mday  +
                       1000000000000LL   * local.tm_hour  +
                       10000000000LL     * local.tm_min   +
                       100000000LL       * local.tm_sec   +
                       1000000LL         * g_client_index.load() +
                       index;
    // clang-format on
    Message message;
    message.header.id = id;
    message.header.signal = signal;
    message.header.version = kProtocolVersion;
    message.body = body.is_null() ? nlohmann::json::object() : std::move(body);
    return message;
}

} // namespace taoyao
