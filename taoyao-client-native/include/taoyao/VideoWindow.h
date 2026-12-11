#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "api/video/video_frame.h"
#include "api/video/video_sink_interface.h"

struct SDL_Window;
struct SDL_Renderer;
struct SDL_Texture;

namespace taoyao {

class VideoWindow {
public:
    struct Frame {
        int width = 0;
        int height = 0;
        int stride_y = 0;
        int stride_u = 0;
        int stride_v = 0;
        std::vector<uint8_t> y;
        std::vector<uint8_t> u;
        std::vector<uint8_t> v;
        bool dirty = false;
    };

    struct Tile {
        SDL_Texture* texture = nullptr;
        int width = 0;
        int height = 0;
        Frame frame;
    };
private:
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    bool initialized = false;
    std::mutex mutex;
    std::map<std::string, Tile> tiles;
public:
    VideoWindow() = default;
    ~VideoWindow();
public:
    bool opened() const {
        return this->window != nullptr;
    }
    bool Open(const std::string& title, int width, int height);
    void Close();
    void OnFrame(const std::string& source_id, const webrtc::VideoFrame& frame);
    void AddSource(const std::string& source_id);
    void RemoveSource(const std::string& source_id);
    bool Render();
};

class VideoSink : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
private:
    VideoWindow* window = nullptr;
    std::string source;
public:
    VideoSink(VideoWindow* window, std::string source) : window(window), source(std::move(source)) {
        this->window->AddSource(this->source);
    }

    ~VideoSink() {
        this->window->RemoveSource(this->source);
    }

    void OnFrame(const webrtc::VideoFrame& frame) override {
        if (this->window != nullptr) {
            this->window->OnFrame(this->source, frame);
        }
    }
};

} // namespace taoyao