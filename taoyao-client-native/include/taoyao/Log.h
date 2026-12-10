#pragma once

#include <string>

namespace taoyao {

enum class LogLevel {
    kDebug = 0,
    kInfo,
    kWarn,
    kError,
};

void SetLogLevel(LogLevel level);

void LogMessage(LogLevel level, const char* file, int line, const char* format, ...);

} // namespace taoyao

// clang-format off
#define TAOYAO_LOG_DEBUG(...) ::taoyao::LogMessage(::taoyao::LogLevel::kDebug, __FILE__, __LINE__, __VA_ARGS__)
#define TAOYAO_LOG_INFO(...)  ::taoyao::LogMessage(::taoyao::LogLevel::kInfo,  __FILE__, __LINE__, __VA_ARGS__)
#define TAOYAO_LOG_WARN(...)  ::taoyao::LogMessage(::taoyao::LogLevel::kWarn,  __FILE__, __LINE__, __VA_ARGS__)
#define TAOYAO_LOG_ERROR(...) ::taoyao::LogMessage(::taoyao::LogLevel::kError, __FILE__, __LINE__, __VA_ARGS__)
// clang-format on
