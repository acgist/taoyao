#include "taoyao/LocalMedia.h"

#include <algorithm>
#include <utility>

#include "api/video/video_sink_interface.h"
#include "modules/video_capture/video_capture_factory.h"
#include "rtc_base/ref_counted_object.h"

#include "taoyao/Log.h"
#include "taoyao/MediaEngine.h"

namespace taoyao {

LocalMedia::~LocalMedia() {
    this->Stop();
}

bool LocalMedia::Start(
    MediaEngine* media_engine, bool audio_enabled, bool video_enabled, std::string device, int width, int height, int fps
) {
    this->engine = media_engine;
    if (this->engine == nullptr || this->engine->factory() == nullptr) {
        TAOYAO_LOG_WARN("本地媒体加载失败");
        return false;
    }
    bool ok = true;
    if (ok && audio_enabled) {
        ok = this->StartAudio();
    }
    if (ok && video_enabled) {
        ok = this->StartVideo(std::move(device), width, height, fps);
    }
    return ok;
}

bool LocalMedia::StartAudio() {
    if (this->audio != nullptr) {
        return true;
    }
    webrtc::AudioOptions options;
    // 桌面端同样开启基础音频处理，避免监控/会议回声和底噪
    options.echo_cancellation = true;
    options.noise_suppression = true;
    options.auto_gain_control = true;
    options.highpass_filter = true;
    this->audio_source = this->engine->factory()->CreateAudioSource(options);
    if (this->audio_source == nullptr) {
        TAOYAO_LOG_WARN("音频源创建失败");
        return false;
    }
    this->audio = this->engine->factory()->CreateAudioTrack("taoyao-audio", this->audio_source.get());
    if (this->audio == nullptr) {
        TAOYAO_LOG_WARN("音频轨道创建失败");
        return false;
    }
    TAOYAO_LOG_INFO("本地音频采集就绪");
    return true;
}

webrtc::scoped_refptr<webrtc::AudioTrackInterface> LocalMedia::CreateAudioTrack() {
    if (this->engine == nullptr || this->engine->factory() == nullptr || this->audio_source == nullptr) {
        return nullptr;
    }
    const std::string id = "taoyao-audio-" + std::to_string(++this->track_index);
    return this->engine->factory()->CreateAudioTrack(id, this->audio_source.get());
}

webrtc::scoped_refptr<webrtc::VideoTrackInterface> LocalMedia::CreateVideoTrack() {
    if (this->engine == nullptr || this->engine->factory() == nullptr || this->source == nullptr) {
        return nullptr;
    }
    const std::string id = "taoyao-video-" + std::to_string(++this->track_index);
    return this->engine->factory()->CreateVideoTrack(this->source, id);
}

std::string LocalMedia::SelectDevice(const std::string& device) {
    auto info = webrtc::VideoCaptureFactory::CreateDeviceInfo();
    if (info == nullptr) {
        TAOYAO_LOG_WARN("摄像头设备查询失败");
        return {};
    }
    const int count = info->NumberOfDevices();
    if (count <= 0) {
        TAOYAO_LOG_WARN("摄像头设备数量为零");
        return {};
    }
    // clang-format off
    char id[256]   = {0};
    char name[256] = {0};
    // clang-format on
    for (int index = 0; index < count; ++index) {
        // clang-format off
        char item_id[256]   = {0};
        char item_name[256] = {0};
        // clang-format on
        if (info->GetDeviceName(index, item_name, sizeof(item_name), item_id, sizeof(item_id)) != 0) {
            continue;
        }
        TAOYAO_LOG_INFO("摄像头设备：%d - %s - %s", index, item_name, item_id);
        if (device.empty() || device == item_id || device == item_name) {
            this->device_name_value = item_name;
            return item_id;
        }
    }
    if (info->GetDeviceName(0, name, sizeof(name), id, sizeof(id)) != 0) {
        return {};
    }
    this->device_name_value = name;
    return id;
}

bool LocalMedia::StartVideo(std::string device, int width, int height, int fps) {
    if (this->video != nullptr) {
        return true;
    }
    const std::string device_id = this->SelectDevice(device);
    if (device_id.empty()) {
        TAOYAO_LOG_WARN("摄像头不可用");
        return false;
    }
    this->device_id_value = device_id;
    this->capture = webrtc::VideoCaptureFactory::Create(device_id.c_str());
    if (this->capture == nullptr) {
        TAOYAO_LOG_WARN("摄像头打开失败: %s", device_id.c_str());
        return false;
    }
    this->source = webrtc::make_ref_counted<Source>();
    this->sink = std::make_unique<Sink>(this->source.get());
    this->capture->RegisterCaptureDataCallback(this->sink.get());
    webrtc::VideoCaptureCapability capability;
    capability.width = width;
    capability.height = height;
    capability.maxFPS = std::clamp(fps, 16, 30);
    capability.videoType = webrtc::VideoType::kI420;
    int32_t result = this->capture->StartCapture(capability);
    if (result != 0) {
        TAOYAO_LOG_WARN("摄像头启动失败: %s - %dx%d@%d - %d", device_id.c_str(), width, height, fps, result);
        this->capture->StopCapture();
        this->capture->DeRegisterCaptureDataCallback();
        this->sink = nullptr;
        this->source = nullptr;
        this->capture = nullptr;
        return false;
    }
    this->video = this->engine->factory()->CreateVideoTrack(this->source, "taoyao-video");
    if (this->video == nullptr) {
        TAOYAO_LOG_WARN("视频轨道创建失败");
        this->capture->StopCapture();
        this->capture->DeRegisterCaptureDataCallback();
        this->sink = nullptr;
        this->source = nullptr;
        this->capture = nullptr;
        return false;
    }
    TAOYAO_LOG_INFO("本地视频采集就绪: %s - %dx%d@%d", this->device_name_value.c_str(), width, height, fps);
    return true;
}

void LocalMedia::SetAudioEnabled(bool enabled) {
    if (this->audio != nullptr) {
        this->audio->set_enabled(enabled);
    }
}

void LocalMedia::SetVideoEnabled(bool enabled) {
    if (this->video != nullptr) {
        this->video->set_enabled(enabled);
    }
}

void LocalMedia::Stop() {
    if (this->audio != nullptr) {
        this->audio = nullptr;
    }
    this->audio_source = nullptr;
    if (this->video != nullptr) {
        this->video = nullptr;
    }
    if (this->capture != nullptr) {
        this->capture->StopCapture();
        this->capture->DeRegisterCaptureDataCallback();
    }
    this->sink = nullptr;
    this->source = nullptr;
    this->capture = nullptr;
    this->engine = nullptr;
    this->track_index = 0;
}

} // namespace taoyao
