#pragma once

#include <string>
#include <vector>

namespace taoyao {

struct AppConfig {
    struct Media {
        // clang-format off
        bool audio         = true;
        bool video         = true;
        std::string device = "";
        int  width         = 1280;
        int  height        = 720;
        int  fps           = 30;
        // clang-format on
    };

    struct Signal {
        // clang-format off
        std::string host       = "127.0.0.1";
        int port               = 9999;
        std::string encrypt    = "PLAINTEXT";
        uint8_t secret[8]      = {0xD9, 0x23, 0xD6, 0xCB, 0xE4, 0xC5, 0xD7, 0x33};
        int connect_timeout_ms = 5000;
        int request_timeout_ms = 5000;
        int heartbeat_ms       = 30000;
        int reconnect_min_ms   = 2000;
        int reconnect_max_ms   = 30000;
        size_t max_frame_size  = 128 * 1024;
        // clang-format on
    };

    struct Client {
        // clang-format off
        std::string username    = "taoyao";
        std::string password    = "taoyao";
        std::string name        = "桃夭原生终端";
        std::string client_id   = "taoyao-native";
        std::string client_type = "MOBILE";
        std::string version     = "1.0.0";
        int width               = 1280;
        int height              = 720;
        int client_index        = 99;
        // clang-format on
    };

    // clang-format off
    Media  media;
    Signal signal;
    Client client;
    // clang-format on
};

} // namespace taoyao
