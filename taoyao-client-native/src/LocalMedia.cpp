#include "taoyao/LocalMedia.h"

#include <algorithm>
#include <utility>

#include "modules/video_capture/video_capture_factory.h"

#include "taoyao/Log.h"
#include "taoyao/MediaEngine.h"

taoyao::LocalMedia::~LocalMedia() {
    this->Stop();
}

bool taoyao::LocalMedia::Start(
    MediaEngine* media_engine, bool audio_enabled, bool video_enabled, std::string device, int width, int height, int fps
) {
    this->engine = media_engine;
    if (this->engine == nullptr || this->engine->factory() == nullptr) {
        TAOYAO_LOG_WARN("本地媒体加载失败");
        return false;
    }
    if (audio_enabled && !this->StartAudio()) {
        return false;
    }
    if (video_enabled && !this->StartVideo(std::move(device), width, height, fps)) {
        return false;
    }
    TAOYAO_LOG_INFO("本地媒体采集就绪");
    return true;
}

bool taoyao::LocalMedia::StartAudio() {
    if (this->audio != nullptr) {
        return true;
    }
    webrtc::AudioOptions options;
    // clang-format off
    options.echo_cancellation = true;
    options.noise_suppression = true;
    options.auto_gain_control = true;
    options.highpass_filter   = true;
    // clang-format on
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

bool taoyao::LocalMedia::StartVideo(std::string device, int width, int height, int fps) {
    if (this->video != nullptr) {
        return true;
    }
    const std::string device_id = this->SelectDevice(device);
    if (device_id.empty()) {
        TAOYAO_LOG_WARN("视频设备无效: %s", device.c_str());
        return false;
    }
    this->device_id_value = device_id;
    this->video_capture = webrtc::VideoCaptureFactory::Create(device_id.c_str());
    if (this->video_capture == nullptr) {
        TAOYAO_LOG_WARN("视频设备创建失败: %s", device_id.c_str());
        return false;
    }
    // clang-format off
    this->video_source = webrtc::make_ref_counted<Source>();
    this->video_sink   = std::make_unique<Sink>(this->video_source.get());
    // clang-format on
    this->video_capture->RegisterCaptureDataCallback(this->video_sink.get());
    webrtc::VideoCaptureCapability capability;
    // clang-format off
    capability.width     = width;
    capability.height    = height;
    capability.maxFPS    = std::clamp(fps, 16, 30);
    capability.videoType = webrtc::VideoType::kI420;
    // clang-format on
    int32_t result = this->video_capture->StartCapture(capability);
    if (result != 0) {
        TAOYAO_LOG_WARN("视频设备打开失败: %s - %dx%d@%d = %d", device_id.c_str(), width, height, fps, result);
        this->video_capture->StopCapture();
        this->video_capture->DeRegisterCaptureDataCallback();
        // clang-format off
        this->video_sink    = nullptr;
        this->video_source  = nullptr;
        this->video_capture = nullptr;
        // clang-format on
        return false;
    }
    this->video = this->engine->factory()->CreateVideoTrack(this->video_source, "taoyao-video");
    if (this->video == nullptr) {
        TAOYAO_LOG_WARN("视频轨道创建失败");
        this->video_capture->StopCapture();
        this->video_capture->DeRegisterCaptureDataCallback();
        // clang-format off
        this->video_sink    = nullptr;
        this->video_source  = nullptr;
        this->video_capture = nullptr;
        // clang-format on
        return false;
    }
    TAOYAO_LOG_INFO("本地视频采集就绪: %s - %dx%d@%d", this->device_name_value.c_str(), width, height, fps);
    return true;
}

std::string taoyao::LocalMedia::SelectDevice(const std::string& device) {
    auto info = webrtc::VideoCaptureFactory::CreateDeviceInfo();
    if (info == nullptr) {
        TAOYAO_LOG_WARN("视频设备查询失败");
        return {};
    }
    const int count = info->NumberOfDevices();
    if (count <= 0) {
        TAOYAO_LOG_WARN("视频设备数量为零");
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
        TAOYAO_LOG_INFO("视频设备：%d - %s - %s", index, item_name, item_id);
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

webrtc::scoped_refptr<webrtc::AudioTrackInterface> taoyao::LocalMedia::CreateAudioTrack() {
    if (this->engine == nullptr || this->engine->factory() == nullptr || this->audio_source == nullptr) {
        return nullptr;
    }
    const std::string id = "taoyao-audio-" + std::to_string(++this->track_index);
    return this->engine->factory()->CreateAudioTrack(id, this->audio_source.get());
}

webrtc::scoped_refptr<webrtc::VideoTrackInterface> taoyao::LocalMedia::CreateVideoTrack() {
    if (this->engine == nullptr || this->engine->factory() == nullptr || this->video_source == nullptr) {
        return nullptr;
    }
    const std::string id = "taoyao-video-" + std::to_string(++this->track_index);
    return this->engine->factory()->CreateVideoTrack(this->video_source, id);
}

void taoyao::LocalMedia::SetAudioEnabled(bool enabled) {
    if (this->audio != nullptr) {
        this->audio->set_enabled(enabled);
    }
}

void taoyao::LocalMedia::SetVideoEnabled(bool enabled) {
    if (this->video != nullptr) {
        this->video->set_enabled(enabled);
    }
}

void taoyao::LocalMedia::Stop() {
    if (this->video_capture != nullptr) {
        this->video_capture->StopCapture();
        this->video_capture->DeRegisterCaptureDataCallback();
    }
    // clang-format off
    this->engine = nullptr;
    this->audio  = nullptr;
    this->video  = nullptr;
    this->audio_source  = nullptr;
    this->video_sink    = nullptr;
    this->video_source  = nullptr;
    this->video_capture = nullptr;
    this->track_index   = 0;
    // clang-format on
}
