#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "nlohmann/json.hpp"

namespace taoyao {

// clang-format off
constexpr const char* kProtocolVersion = "1.0.0";
constexpr const char* kSuccessCode     = "0000";
// clang-format on

struct Header {
    int64_t id;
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

    const std::string& Signal() const {
        return this->header.signal;
    }

    std::string Dump() const;

    static bool Parse(const std::string& text, Message* message);
};

Message MakeMessage(const std::string& signal, nlohmann::json body);

} // namespace taoyao