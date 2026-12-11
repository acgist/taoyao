#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <future>
#include <string>
#include <thread>

#if _WIN32
#include <Windows.h>
#endif

#include "taoyao/AppConfig.h"
#include "taoyao/Log.h"
#include "taoyao/Message.h"
#include "taoyao/TaoyaoClient.h"

static std::atomic<bool> stop {false};

static void OnSignal(int) {
    stop.store(true);
}

int main(int argc, char* argv[]) {
#if _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    #ifdef _WIN32
    taoyao::SetLogLevel(taoyao::LogLevel::kDebug);
    #else
    taoyao::SetLogLevel(taoyao::LogLevel::kInfo);
    #endif
    taoyao::AppConfig config;
    taoyao::TaoyaoClient client(config);
    taoyao::Message::set_client_index(config.client.client_index);
    std::promise<int> promise;
    auto future = promise.get_future();
    std::thread worker([&client, &promise]() {
        int code = 1;
        try {
            code = client.Run() ? 0 : 1;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "终端运行异常: %s\n", e.what());
        } catch (...) {
            std::fprintf(stderr, "终端运行异常: 未知异常\n");
        }
        promise.set_value(code);
    });
    while (!stop.load()) {
        if (future.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready) {
            break;
        }
    }
    client.RequestStop();
    if (worker.joinable()) {
        worker.join();
    }
    return future.get();
}
