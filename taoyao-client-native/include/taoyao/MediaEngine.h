#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "api/audio/audio_processing.h"
#include "api/peer_connection_interface.h"
#include "api/scoped_refptr.h"
#include "rtc_base/thread.h"

#include "nlohmann/json.hpp"

namespace taoyao {

struct IceServerConfig {
    std::vector<std::string> urls;
    std::string username;
    std::string password;
};

class MediaEngine {
public:
    static MediaEngine& Instance();

    ~MediaEngine();

    bool Init(const std::vector<std::string>& ice_servers);
    void Shutdown();
    webrtc::PeerConnectionFactoryInterface* factory() const;
    webrtc::PeerConnectionInterface::RTCConfiguration BuildConfiguration(bool with_ice_servers) const;
    void SetIceServers(std::vector<IceServerConfig> servers);
    void SetWebrtcConfig(const nlohmann::json& webrtc);
private:
    MediaEngine() = default;
private:
    mutable std::mutex mutex;
    bool started = false;
    std::vector<IceServerConfig> ice_servers;
    std::unique_ptr<webrtc::Thread> network_thread;
    std::unique_ptr<webrtc::Thread> worker_thread;
    std::unique_ptr<webrtc::Thread> signaling_thread;
    webrtc::scoped_refptr<webrtc::AudioProcessing> audio_processing {nullptr};
    webrtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> peer_connection_factory {nullptr};
};

} // namespace taoyao