#pragma once

#include <cstdint>
#include <string>

#include "nlohmann/json.hpp"

namespace taoyao {

// clang-format off
constexpr const char* kProtocolVersion = "1.0.0";
constexpr const char* kSuccessCode     = "0000";
// clang-format on

/**
 * 消息头部
 *
 * 注意：协议字段名为 v（不是 version），必须和 Android、Web、信令服务保持一致。
 */
struct Header {
    int64_t id = 0;
    std::string signal;
    std::string version = kProtocolVersion;
};

struct Message {
    std::string code;
    std::string message;
    Header header;
    nlohmann::json body = nlohmann::json::object();

    bool IsSuccess() const {
        return this->code.empty() || this->code == kSuccessCode;
    }

    bool IsResponse() const {
        return this->header.id != 0;
    }

    const std::string& Signal() const {
        return this->header.signal;
    }

    std::string Dump() const;

    static bool Parse(const std::string& text, Message* message);
};

/**
 * 设置终端索引
 *
 * 注册成功以后信令服务会返回终端索引，用于生成全局唯一的消息ID。
 */
void SetClientIndex(int index);

int ClientIndex();

Message MakeMessage(const std::string& signal, nlohmann::json body);

} // namespace taoyao
