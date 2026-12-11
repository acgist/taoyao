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

class SessionClient : public std::enable_shared_from_this<SessionClient> {
public:
    struct Options {
        std::string session_id;
        std::string remote_client_id;
        std::string name;
        bool audio = true;
        bool video = true;
    };

    using Sender = std::function<void(const Message&)>;
    using Requester = std::function<bool(const Message&, Message*)>;

    SessionClient(
        Options options, MediaEngine* engine, VideoWindow* window, TaskRunner* runner, Sender sender, Requester requester
    );
    ~SessionClient();
private:
    class Observer;
    struct CandidateInfo {
        std::string mid;
        int index = 0;
        std::string candidate;
    };
    Options options;
    Sender sender;
    Requester requester;
    MediaEngine* engine = nullptr;
    VideoWindow* window = nullptr;
    TaskRunner* runner = nullptr;
    std::atomic<bool> closed_flag {false};
    std::atomic<bool> remote_flag {false};
    std::vector<CandidateInfo> pending_candidates;
    std::unique_ptr<Observer> observer;
    std::unique_ptr<VideoSink> video_sink;
    webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer_connection;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> local_audio;
    webrtc::scoped_refptr<webrtc::VideoTrackInterface> local_video;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> remote_audio;
    webrtc::scoped_refptr<webrtc::VideoTrackInterface> remote_video;
public:
    void SetLocalTracks(
        webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio, webrtc::scoped_refptr<webrtc::VideoTrackInterface> video
    );
    void Start();
    void Exchange(const nlohmann::json& body);
    void Pause(const std::string& type, bool pause);
    std::string SourceId() const;
    void Post(std::function<void()> task);
    void Close();
private:
    bool CreatePeerConnection();
    void CreateOffer();
    void CreateAnswer();
    void SetLocalSdp(const std::string& sdp, bool offer);
    void SetRemoteSdp(const std::string& sdp, bool offer);
    void SendSdp(const std::string& sdp, bool offer);
    void SendExchange(nlohmann::json body);
    void SendLocalCandidate(const std::string& mid, int index, const std::string& candidate);
    void AddRemoteCandidate(const std::string& mid, int index, const std::string& candidate);
    void OnRemoteTrack(webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver);
};

} // namespace taoyao
