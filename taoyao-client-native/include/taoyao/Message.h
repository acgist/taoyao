#pragma once

#include <cstdint>
#include <string>

#include "nlohmann/json.hpp"

namespace taoyao {

// clang-format off
constexpr const char* kProtocolVersion = "1.0.0";
constexpr const char* kSuccessCode     = "0000";
// clang-format on

struct Message {
    std::string code;
    std::string message;
    struct Header {
        int64_t id = 0;
        std::string signal;
        std::string version = kProtocolVersion;
    } header;
    nlohmann::json body = nlohmann::json::object();

    bool IsSuccess() const {
        return this->code.empty() || this->code == kSuccessCode;
    }

    const std::string& Signal() const {
        return this->header.signal;
    }

    std::string Dump() const;

    static bool Parse(const std::string& text, Message* message);

    static void set_client_index(int index);
};

Message MakeMessage(const std::string& signal, nlohmann::json body);

} // namespace taoyao
