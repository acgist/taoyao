#include "taoyao/MediaEngine.h"

#ifdef _WIN32
#pragma comment(lib, "strmiids.lib") // IID_IBaseFilter / IAMStreamConfig / IPin / IMemAllocator ...
#pragma comment(lib, "amstrmid.lib") // CLSID_CWMAudioAEC
#pragma comment(lib, "dmoguids.lib") // IID_IMediaObject / IID_IMediaBuffer
#pragma comment(lib, "msdmo.lib")    // MoInitMediaType / MoFreeMediaType
#pragma comment(lib, "wmcodecdspuuid.lib")
#pragma comment(lib, "winmm.lib")    // timeGetTime / timeBeginPeriod / timeSetEvent
#pragma comment(lib, "iphlpapi.lib") // GetAdaptersAddresses
#pragma comment(lib, "wlanapi.lib")
#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#endif

#define WEBRTC_USE_H264

#include "api/audio/audio_processing.h"
#include "api/audio/builtin_audio_processing_builder.h"
#include "api/audio_codecs/builtin_audio_decoder_factory.h"
#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/create_peerconnection_factory.h"
#include "api/environment/environment.h"
#include "api/environment/environment_factory.h"
#include "api/video_codecs/builtin_video_decoder_factory.h"
#include "api/video_codecs/builtin_video_encoder_factory.h"
#include "api/video_codecs/video_decoder_factory_template.h"
#include "api/video_codecs/video_decoder_factory_template_libvpx_vp8_adapter.h"
#include "api/video_codecs/video_decoder_factory_template_open_h264_adapter.h"
#include "api/video_codecs/video_encoder_factory_template.h"
#include "api/video_codecs/video_encoder_factory_template_libvpx_vp8_adapter.h"
#include "api/video_codecs/video_encoder_factory_template_open_h264_adapter.h"
#include "rtc_base/ssl_adapter.h"

#include "taoyao/Log.h"

namespace taoyao {

MediaEngine& MediaEngine::Instance() {
    static MediaEngine engine;
    return engine;
}

MediaEngine::~MediaEngine() {
    this->Shutdown();
}

bool MediaEngine::Init(const std::vector<std::string>& servers) {
    std::lock_guard<std::mutex> lock(this->mutex);
    if (this->started) {
        return true;
    }
    if (!webrtc::InitializeSSL()) {
        TAOYAO_LOG_WARN("SSL初始化失败");
        return false;
    }
    // clang-format off
    this->network_thread   = webrtc::Thread::CreateWithSocketServer();
    this->worker_thread    = webrtc::Thread::Create();
    this->signaling_thread = webrtc::Thread::Create();
    // clang-format on
    if (!this->network_thread || !this->worker_thread || !this->signaling_thread) {
        TAOYAO_LOG_WARN("WebRTC线程创建失败");
        return false;
    }
    this->network_thread->SetName("taoyao-network", nullptr);
    this->worker_thread->SetName("taoyao-worker", nullptr);
    this->signaling_thread->SetName("taoyao-signaling", nullptr);
    this->network_thread->Start();
    this->worker_thread->Start();
    this->signaling_thread->Start();
    const auto audio_encoder_factory = webrtc::CreateBuiltinAudioEncoderFactory();
    const auto audio_decoder_factory = webrtc::CreateBuiltinAudioDecoderFactory();
    // auto video_encoder_factory = webrtc::CreateBuiltinVideoEncoderFactory();
    // auto video_decoder_factory = webrtc::CreateBuiltinVideoDecoderFactory();
    auto video_encoder_factory = std::make_unique<webrtc::VideoEncoderFactoryTemplate<
        webrtc::LibvpxVp8EncoderTemplateAdapter,
        // webrtc::LibvpxVp9EncoderTemplateAdapter,
        webrtc::OpenH264EncoderTemplateAdapter>>();
    auto video_decoder_factory = std::make_unique<webrtc::VideoDecoderFactoryTemplate<
        webrtc::LibvpxVp8DecoderTemplateAdapter,
        // webrtc::LibvpxVp9DecoderTemplateAdapter,
        webrtc::OpenH264DecoderTemplateAdapter>>();
    webrtc::AudioProcessing::Config apm_config;
    webrtc::Environment env = webrtc::CreateEnvironment();
    this->audio_processing = webrtc::BuiltinAudioProcessingBuilder(apm_config).Build(env);
    this->peer_connection_factory = webrtc::CreatePeerConnectionFactory(
        this->network_thread.get(),
        this->worker_thread.get(),
        this->signaling_thread.get(),
        nullptr,
        audio_encoder_factory,
        audio_decoder_factory,
        std::move(video_encoder_factory),
        std::move(video_decoder_factory),
        nullptr,
        this->audio_processing
    );
    if (this->peer_connection_factory == nullptr) {
        TAOYAO_LOG_WARN("WebRTC工厂创建失败");
        return false;
    }
    this->ice_servers.clear();
    for (const auto& url : servers) {
        if (!url.empty()) {
            IceServerConfig server;
            server.urls.push_back(url);
            this->ice_servers.push_back(std::move(server));
        }
    }
    this->started = true;
    webrtc::CleanupSSL();
    TAOYAO_LOG_INFO("WebRTC加载成功");
    return true;
}

void MediaEngine::Shutdown() {
    std::lock_guard<std::mutex> lock(this->mutex);
    this->audio_processing = nullptr;
    this->peer_connection_factory = nullptr;
    if (this->signaling_thread) {
        this->signaling_thread->Stop();
        this->signaling_thread.reset();
    }
    if (this->worker_thread) {
        this->worker_thread->Stop();
        this->worker_thread.reset();
    }
    if (this->network_thread) {
        this->network_thread->Stop();
        this->network_thread.reset();
    }
    this->started = false;
    TAOYAO_LOG_INFO("WebRTC已经关闭");
}

webrtc::PeerConnectionFactoryInterface* MediaEngine::factory() const {
    return this->peer_connection_factory.get();
}

webrtc::PeerConnectionInterface::RTCConfiguration MediaEngine::BuildConfiguration(bool with_ice_servers) const {
    webrtc::PeerConnectionInterface::RTCConfiguration configuration;
    configuration.sdp_semantics = webrtc::SdpSemantics::kUnifiedPlan;
    configuration.continual_gathering_policy = webrtc::PeerConnectionInterface::GATHER_CONTINUALLY;
    configuration.ice_candidate_pool_size = 4;
    if (!with_ice_servers) {
        return configuration;
    }
    std::lock_guard<std::mutex> lock(this->mutex);
    for (const auto& value : this->ice_servers) {
        webrtc::PeerConnectionInterface::IceServer server;
        server.urls = value.urls;
        server.username = value.username;
        server.password = value.password;
        configuration.servers.push_back(server);
    }
    return configuration;
}

void MediaEngine::SetWebrtcConfig(const nlohmann::json& webrtc) {
    std::vector<IceServerConfig> servers;
    if (webrtc.contains("stun") && webrtc["stun"].is_array()) {
        for (const auto& value : webrtc["stun"]) {
            const std::string host = value.value("host", std::string());
            if (host.empty()) {
                continue;
            }
            IceServerConfig server;
            server.urls.push_back("stun:" + host + ":" + std::to_string(value.value("port", 3478)));
            servers.push_back(std::move(server));
        }
    }
    if (webrtc.contains("turn") && webrtc["turn"].is_array()) {
        for (const auto& value : webrtc["turn"]) {
            const std::string host = value.value("host", std::string());
            if (host.empty()) {
                continue;
            }
            IceServerConfig server;
            server.urls.push_back("turn:" + host + ":" + std::to_string(value.value("port", 3478)));
            server.username = value.value("username", std::string());
            server.password = value.value("password", std::string());
            servers.push_back(std::move(server));
        }
    }
    if (servers.empty()) {
        return;
    }
    this->SetIceServers(std::move(servers));
}

void MediaEngine::SetIceServers(std::vector<IceServerConfig> servers) {
    std::lock_guard<std::mutex> lock(this->mutex);
    this->ice_servers = std::move(servers);
}

} // namespace taoyao