#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "api/media_stream_interface.h"
#include "api/peer_connection_interface.h"
#include "api/rtp_receiver_interface.h"
#include "api/scoped_refptr.h"

#include "taoyao/MediaEngine.h"
#include "taoyao/Message.h"
#include "taoyao/TaskRunner.h"
#include "taoyao/VideoWindow.h"

namespace taoyao {

/**
 * 监控会话（被动）
 *
 * 终端收到信令服务的 session::call 后才会创建会话，创建 Offer 完成 P2P 协商。
 * 终端不会主动发起监控会话。
 */
class SessionClient : public std::enable_shared_from_this<SessionClient> {
public:
    struct Options {
        std::string session_id;
        std::string peer_client_id;
        std::string name;
        bool audio = true;
        bool video = true;
    };

    using Sender = std::function<void(const Message&)>;

    SessionClient(Options value, MediaEngine* engine, VideoWindow* window, TaskRunner* runner, Sender sender);
    ~SessionClient();

    void SetLocalTracks(
        webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio, webrtc::scoped_refptr<webrtc::VideoTrackInterface> video
    );

    void Start();
    void Exchange(const Message& message);
    void Pause(const std::string& type, bool pause);
    std::string SourceId() const;
    void Post(std::function<void()> task);
    void Close();

    bool closed() const {
        return this->closing.load();
    }

    bool sending_audio() const {
        return this->local_audio != nullptr;
    }

    bool sending_video() const {
        return this->local_video != nullptr;
    }
private:
    class Observer;

    struct CandidateInfo {
        std::string mid;
        int index = 0;
        std::string candidate;
    };

    bool CreatePeerConnection();
    void CreateOffer();
    void CreateAnswer();
    void SetLocalSdp(const std::string& sdp, bool offer);
    void SetRemoteSdp(const std::string& sdp, bool offer);
    void SendSdp(const std::string& sdp, bool offer);
    void SendLocalCandidate(const std::string& mid, int index, const std::string& candidate);
    void SendExchange(nlohmann::json body);
    void AddRemoteCandidate(const std::string& mid, int index, const std::string& candidate);
    void FlushCandidates();
    void OnRemoteTrack(webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver);
    void CloseSink();

    Options options;
    Sender sender;

    MediaEngine* engine = nullptr;
    VideoWindow* window = nullptr;
    TaskRunner* runner = nullptr;

    std::unique_ptr<Observer> observer;
    std::unique_ptr<VideoSink> video_sink;
    webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer_connection;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> local_audio;
    webrtc::scoped_refptr<webrtc::VideoTrackInterface> local_video;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> remote_audio;
    webrtc::scoped_refptr<webrtc::VideoTrackInterface> remote_video;

    std::vector<CandidateInfo> candidates;
    std::atomic<bool> remote_description_set {false};
    std::atomic<bool> closing {false};
};

} // namespace taoyao
