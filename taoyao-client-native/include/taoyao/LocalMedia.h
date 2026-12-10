#pragma once

#include <memory>
#include <string>

#include "api/media_stream_interface.h"
#include "api/scoped_refptr.h"
#include "api/video/video_frame.h"
#include "media/base/adapted_video_track_source.h"
#include "modules/video_capture/video_capture.h"

namespace taoyao {

class MediaEngine;

class LocalMedia {
public:
    LocalMedia() = default;
    ~LocalMedia();

    bool Start(MediaEngine* engine, bool audio, bool video, std::string device, int width, int height, int fps);
    void Stop();

    void SetAudioEnabled(bool enabled);
    void SetVideoEnabled(bool enabled);

    std::string device_name() const {
        return this->device_name_value;
    }

    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio_track() const {
        return this->audio;
    }

    webrtc::scoped_refptr<webrtc::VideoTrackInterface> video_track() const {
        return this->video;
    }
private:
    class Source : public webrtc::AdaptedVideoTrackSource {
    public:
        void Push(const webrtc::VideoFrame& frame) {
            this->OnFrame(frame);
        }

        SourceState state() const override {
            return SourceState::kLive;
        };

        bool remote() const override {
            return false;
        };

        bool is_screencast() const override {
            return false;
        };

        std::optional<bool> needs_denoising() const override {
            return false;
        };
    };

    class Sink : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
    public:
        explicit Sink(Source* source) {
            this->source = source;
        }

        void OnFrame(const webrtc::VideoFrame& frame) override {
            if (this->source != nullptr) {
                this->source->Push(frame);
            }
        }
    private:
        Source* source = nullptr;
    };

    bool StartAudio();
    bool StartVideo(std::string device, int width, int height, int fps);
    std::string SelectDevice(const std::string& device);

    std::string device_name_value;
    std::string device_id_value;
    MediaEngine* engine = nullptr;
    // clang-format off
    std::unique_ptr<Sink>         sink;
    webrtc::scoped_refptr<Source> source;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio;
    webrtc::scoped_refptr<webrtc::VideoTrackInterface> video;
    webrtc::scoped_refptr<webrtc::VideoCaptureModule>  capture;
    // clang-format on
};

} // namespace taoyao