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
#include "taoyao/TaoyaoClient.h"

static std::atomic<bool> stop {false};

static void OnSignal(int) {
    stop.store(true);
}

static void Usage() {
    std::printf(
        "桃夭原生终端（只被动接收监控和会议）\n"
        "\n"
        "用法：taoyao-client-native [选项]\n"
        "\n"
        "  --host <地址>          信令地址（默认 127.0.0.1）\n"
        "  --port <端口>          信令端口（默认 9999）\n"
        "  --username <帐号>      信令帐号（默认 taoyao）\n"
        "  --password <密码>      信令密码（默认 taoyao）\n"
        "  --name <名称>          终端名称\n"
        "  --client-id <标识>     终端标识\n"
        "  --encrypt <算法>       PLAINTEXT|AES|DES（默认 DES）\n"
        "  --secret <密钥>        Socket信令密钥（Base64）\n"
        "  --device <设备>        摄像头设备ID或名称\n"
        "  --width <宽度>         视频宽度（默认 1280）\n"
        "  --height <高度>        视频高度（默认 720）\n"
        "  --fps <帧率>           视频帧率（默认 30）\n"
        "  --no-audio             不采集音频\n"
        "  --no-video             不采集视频\n"
        "  --log <级别>           debug|info|warn|error（默认 info）\n"
        "  --help                 显示帮助\n"
    );
}

static bool Next(int argc, char* argv[], int* index, std::string* value) {
    if (*index + 1 >= argc) {
        std::fprintf(stderr, "选项缺少参数：%s\n", argv[*index]);
        return false;
    }
    *index += 1;
    *value = argv[*index];
    return true;
}

static bool ParseArgs(int argc, char* argv[], taoyao::AppConfig* config) {
    for (int index = 1; index < argc; ++index) {
        const std::string key = argv[index];
        std::string value;
        if (key == "--help" || key == "-h") {
            Usage();
            std::exit(0);
        } else if (key == "--host") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->signal.host = value;
        } else if (key == "--port") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->signal.port = std::atoi(value.c_str());
        } else if (key == "--username") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->client.username = value;
        } else if (key == "--password") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->client.password = value;
        } else if (key == "--name") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->client.name = value;
        } else if (key == "--client-id") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->client.client_id = value;
        } else if (key == "--encrypt") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->signal.encrypt = value;
        } else if (key == "--secret") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->signal.secret = value;
        } else if (key == "--device") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->media.device = value;
        } else if (key == "--width") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->media.width = std::atoi(value.c_str());
        } else if (key == "--height") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->media.height = std::atoi(value.c_str());
        } else if (key == "--fps") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            config->media.fps = std::atoi(value.c_str());
        } else if (key == "--no-audio") {
            config->media.audio = false;
        } else if (key == "--no-video") {
            config->media.video = false;
        } else if (key == "--log") {
            if (!Next(argc, argv, &index, &value)) {
                return false;
            }
            if (value == "debug") {
                taoyao::SetLogLevel(taoyao::LogLevel::kDebug);
            } else if (value == "warn") {
                taoyao::SetLogLevel(taoyao::LogLevel::kWarn);
            } else if (value == "error") {
                taoyao::SetLogLevel(taoyao::LogLevel::kError);
            } else {
                taoyao::SetLogLevel(taoyao::LogLevel::kInfo);
            }
        } else {
            std::fprintf(stderr, "未知选项：%s\n\n", key.c_str());
            Usage();
            return false;
        }
    }
    return true;
}

int main(int argc, char* argv[]) {
#if _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    taoyao::SetLogLevel(taoyao::LogLevel::kInfo);
    taoyao::AppConfig config;
    if (!ParseArgs(argc, argv, &config)) {
        return 2;
    }
    taoyao::TaoyaoClient client(config);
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
