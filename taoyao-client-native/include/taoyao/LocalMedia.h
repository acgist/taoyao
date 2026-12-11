#pragma once

#include <memory>
#include <string>

#include "media/base/adapted_video_track_source.h"
#include "modules/video_capture/video_capture.h"

namespace taoyao {

class MediaEngine;

class LocalMedia {
private:
    class Source : public webrtc::AdaptedVideoTrackSource {
    public:
        void Push(const webrtc::VideoFrame& frame) {
            this->OnFrame(frame);
        }

        bool remote() const override {
            return false;
        }

        bool is_screencast() const override {
            return false;
        }

        SourceState state() const override {
            return SourceState::kLive;
        }

        std::optional<bool> needs_denoising() const override {
            return false;
        }
    };

    class Sink : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
    private:
        Source* source = nullptr;
    public:
        Sink(Source* source) : source(source) {
        }
    public:
        void OnFrame(const webrtc::VideoFrame& frame) override {
            if (this->source != nullptr) {
                this->source->Push(frame);
            }
        }
    };
private:
    int track_index = 0;
    std::string device_id_value;
    std::string device_name_value;
    MediaEngine* engine = nullptr;
    // clang-format off
    std::unique_ptr<Sink>         video_sink;
    webrtc::scoped_refptr<Source> video_source;
    webrtc::scoped_refptr<webrtc::AudioSourceInterface> audio_source;
    webrtc::scoped_refptr<webrtc::VideoCaptureModule>   video_capture;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface>  audio;
    webrtc::scoped_refptr<webrtc::VideoTrackInterface>  video;
    // clang-format on
public:
    LocalMedia() = default;
    ~LocalMedia();
public:
    bool Start(MediaEngine* engine, bool audio, bool video, std::string device, int width, int height, int fps);
    void Stop();
    void SetAudioEnabled(bool enabled);
    void SetVideoEnabled(bool enabled);
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> CreateAudioTrack();
    webrtc::scoped_refptr<webrtc::VideoTrackInterface> CreateVideoTrack();

    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio_track() const {
        return this->audio;
    }

    webrtc::scoped_refptr<webrtc::VideoTrackInterface> video_track() const {
        return this->video;
    }
private:
    bool StartAudio();
    bool StartVideo(std::string device, int width, int height, int fps);
    std::string SelectDevice(const std::string& device);
};

} // namespace taoyao
