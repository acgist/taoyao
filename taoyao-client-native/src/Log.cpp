#include "taoyao/Log.h"

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>

static std::mutex log_mutex;
static std::atomic<int> log_level {static_cast<int>(taoyao::LogLevel::kInfo)};

static const char* LevelName(taoyao::LogLevel level) {
    // clang-format off
    switch (level) {
    case taoyao::LogLevel::kDebug: return "D";
    case taoyao::LogLevel::kInfo : return "I";
    case taoyao::LogLevel::kWarn : return "W";
    case taoyao::LogLevel::kError: return "E";
    }
    // clang-format on
    return "?";
}

static const char* FileName(const char* file) {
    if (file == nullptr) {
        return "";
    }
    // clang-format off
    const char* slash     = std::strrchr(file, '/');
    const char* backslash = std::strrchr(file, '\\');
    // clang-format on
    if (backslash != nullptr && (slash == nullptr || backslash > slash)) {
        slash = backslash;
    }
    return slash == nullptr ? file : slash + 1;
}

void taoyao::SetLogLevel(LogLevel level) {
    log_level.store(static_cast<int>(level));
}

void taoyao::LogMessage(LogLevel level, const char* file, int line, const char* format, ...) {
    if (static_cast<int>(level) < log_level.load()) {
        return;
    }
    char message[4096];
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    const auto tp = std::chrono::system_clock::now();
    const auto tt = std::chrono::system_clock::to_time_t(tp);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count() % 1000;
    std::tm local {};
#ifdef _WIN32
    localtime_s(&local, &tt);
#else
    localtime_r(&tt, &local);
#endif
    const auto thread_id = std::hash<std::thread::id> {}(std::this_thread::get_id()) % 100000;
    std::lock_guard<std::mutex> lock(log_mutex);
    std::fprintf(
        stdout,
        "%02d:%02d:%02d.%03d [%s] [%05zu] %s:%d %s\n",
        local.tm_hour,
        local.tm_min,
        local.tm_sec,
        static_cast<int>(ms),
        LevelName(level),
        static_cast<size_t>(thread_id),
        FileName(file),
        line,
        message
    );
    std::fflush(stdout);
}
