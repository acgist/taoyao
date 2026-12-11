#include "taoyao/VideoWindow.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "SDL.h"

#include "taoyao/Log.h"

#include "api/video/i420_buffer.h"

taoyao::VideoWindow::~VideoWindow() {
    this->Close();
}

bool taoyao::VideoWindow::Open(const std::string& title, int width, int height) {
    if (this->window != nullptr) {
        return true;
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        TAOYAO_LOG_WARN("SDL加载失败: %s", SDL_GetError());
        return false;
    }
    this->initialized = true;
    this->window = SDL_CreateWindow(
        title.c_str(),
        SDL_WINDOWPOS_UNDEFINED,
        SDL_WINDOWPOS_UNDEFINED,
        width,
        height,
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI
    );
    if (this->window == nullptr) {
        TAOYAO_LOG_WARN("SDL窗口创建失败: %s", SDL_GetError());
        return false;
    }
    this->renderer = SDL_CreateRenderer(this->window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (this->renderer == nullptr) {
        TAOYAO_LOG_WARN("SDL硬件渲染加载失败使用软件渲染");
        this->renderer = SDL_CreateRenderer(this->window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (this->renderer == nullptr) {
        TAOYAO_LOG_WARN("SDL渲染器创建失败: %s", SDL_GetError());
        return false;
    }
    SDL_SetRenderDrawColor(this->renderer, 18, 18, 18, 255);
    SDL_RenderClear(this->renderer);
    SDL_RenderPresent(this->renderer);
    TAOYAO_LOG_INFO("SDL窗口打开成功: %dx%d", width, height);
    return true;
}

void taoyao::VideoWindow::Close() {
    {
        std::lock_guard<std::mutex> lock(this->mutex);
        for (auto& value : this->tiles) {
            if (value.second.texture != nullptr) {
                SDL_DestroyTexture(value.second.texture);
                value.second.texture = nullptr;
            }
        }
        this->tiles.clear();
    }
    if (this->renderer != nullptr) {
        SDL_DestroyRenderer(this->renderer);
        this->renderer = nullptr;
    }
    if (this->window != nullptr) {
        SDL_DestroyWindow(this->window);
        this->window = nullptr;
    }
    if (this->initialized) {
        this->initialized = false;
        SDL_Quit();
    }
}

void taoyao::VideoWindow::OnFrame(const std::string& source_id, const webrtc::VideoFrame& frame) {
    if (this->window == nullptr) {
        return;
    }
    const auto buffer = frame.video_frame_buffer();
    if (buffer == nullptr) {
        return;
    }
    webrtc::scoped_refptr<webrtc::I420BufferInterface> i420 = buffer->ToI420();
    if (i420 == nullptr) {
        return;
    }
    const int width = i420->width();
    const int height = i420->height();
    if (width <= 0 || height <= 0) {
        return;
    }
    const int stride_height = (height + 1) / 2;
    std::lock_guard<std::mutex> lock(this->mutex);
    if (this->window == nullptr) {
        return;
    }
    const auto iterator = this->tiles.find(source_id);
    if (iterator == this->tiles.end()) {
        return;
    }
    Tile& tile = iterator->second;
    Frame& target = tile.frame;
    target.width = width;
    target.height = height;
    target.stride_y = i420->StrideY();
    target.stride_u = i420->StrideU();
    target.stride_v = i420->StrideV();
    target.y.resize(static_cast<size_t>(target.stride_y) * height);
    target.u.resize(static_cast<size_t>(target.stride_u) * stride_height);
    target.v.resize(static_cast<size_t>(target.stride_v) * stride_height);
    std::memcpy(target.y.data(), i420->DataY(), target.y.size());
    std::memcpy(target.u.data(), i420->DataU(), target.u.size());
    std::memcpy(target.v.data(), i420->DataV(), target.v.size());
    target.dirty = true;
}

void taoyao::VideoWindow::AddSource(const std::string& source_id) {
    std::lock_guard<std::mutex> lock(this->mutex);
    if (this->tiles.find(source_id) != this->tiles.end()) {
        return;
    }
    this->tiles.emplace(source_id, Tile());
}

void taoyao::VideoWindow::RemoveSource(const std::string& source_id) {
    std::lock_guard<std::mutex> lock(this->mutex);
    const auto iterator = this->tiles.find(source_id);
    if (iterator == this->tiles.end()) {
        return;
    }
    if (iterator->second.texture != nullptr) {
        SDL_DestroyTexture(iterator->second.texture);
        iterator->second.texture = nullptr;
    }
    this->tiles.erase(iterator);
    TAOYAO_LOG_INFO("SDL移除视频源: %s = %d", source_id.c_str(), this->tiles.size());
}

bool taoyao::VideoWindow::Render() {
    if (this->window == nullptr || this->renderer == nullptr) {
        return false;
    }
    SDL_Event event;
    while (SDL_PollEvent(&event) != 0) {
        if (event.type == SDL_QUIT) {
            return false;
        }
        if (event.type == SDL_KEYDOWN) {
            if (event.key.keysym.sym == SDLK_ESCAPE) {
                return false;
            }
        }
    }
    SDL_SetRenderDrawColor(this->renderer, 18, 18, 18, 255);
    SDL_RenderClear(this->renderer);
    int window_width = 0;
    int window_height = 0;
    SDL_GetRendererOutputSize(this->renderer, &window_width, &window_height);
    std::lock_guard<std::mutex> lock(this->mutex);
    const size_t count = this->tiles.size();
    if (count == 0) {
        SDL_RenderPresent(this->renderer);
        return true;
    }
    int cols = 1;
    if (count > 1) {
        cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(count))));
    }
    cols = std::max(1, cols);
    const int rows = static_cast<int>((count + cols - 1) / cols);
    const int cell_width = window_width / cols;
    const int cell_height = window_height / rows;
    int index = 0;
    for (auto& value : this->tiles) {
        Tile& tile = value.second;
        Frame& frame = tile.frame;
        // 只有新帧才更新纹理，但每一帧都要重绘已有纹理，否则渲染帧率高于视频帧率时画面会被清屏后漏画而闪烁。
        if (frame.dirty && frame.width > 0 && frame.height > 0) {
            if (tile.texture == nullptr || tile.width != frame.width || tile.height != frame.height) {
                if (tile.texture != nullptr) {
                    SDL_DestroyTexture(tile.texture);
                    tile.texture = nullptr;
                }
                tile.texture = SDL_CreateTexture(
                    this->renderer, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, frame.width, frame.height
                );
                tile.width = frame.width;
                tile.height = frame.height;
            }
            if (tile.texture != nullptr) {
                SDL_UpdateYUVTexture(
                    tile.texture,
                    nullptr,
                    frame.y.data(),
                    frame.stride_y,
                    frame.u.data(),
                    frame.stride_u,
                    frame.v.data(),
                    frame.stride_v
                );
            }
            frame.dirty = false;
        }
        if (tile.texture == nullptr || tile.width <= 0 || tile.height <= 0) {
            ++index;
            continue;
        }
        const int col = index % cols;
        const int row = index / cols;
        const SDL_Rect cell = {col * cell_width, row * cell_height, cell_width, cell_height};
        const double scale = std::min(static_cast<double>(cell.w) / tile.width, static_cast<double>(cell.h) / tile.height);
        const int draw_width = std::max(1, static_cast<int>(tile.width * scale));
        const int draw_height = std::max(1, static_cast<int>(tile.height * scale));
        const SDL_Rect target = {
            cell.x + (cell.w - draw_width) / 2,
            cell.y + (cell.h - draw_height) / 2,
            draw_width,
            draw_height,
        };
        SDL_RenderCopy(this->renderer, tile.texture, nullptr, &target);
        SDL_SetRenderDrawColor(this->renderer, 60, 60, 60, 255);
        SDL_RenderDrawRect(this->renderer, &cell);
        ++index;
    }
    SDL_RenderPresent(this->renderer);
    return true;
}
