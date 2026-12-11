#include "taoyao/SessionClient.h"

#include <atomic>
#include <utility>

#include "api/jsep.h"
#include "api/media_stream_interface.h"
#include "api/media_types.h"
#include "api/ref_count.h"
#include "api/rtp_receiver_interface.h"
#include "api/rtp_transceiver_interface.h"

#include "taoyao/Log.h"

namespace taoyao {

namespace {

class CreateSdpObserver : public webrtc::CreateSessionDescriptionObserver {
public:
    CreateSdpObserver(std::function<void(const std::string&)> success, std::function<void(const std::string&)> failure) {
        this->on_success = std::move(success);
        this->on_failure = std::move(failure);
    }

    void OnSuccess(webrtc::SessionDescriptionInterface* description) override {
        std::string sdp;
        if (description != nullptr) {
            description->ToString(&sdp);
            delete description;
        }
        if (this->on_success) {
            this->on_success(sdp);
        }
    }

    void OnFailure(webrtc::RTCError error) override {
        if (this->on_failure) {
            this->on_failure(std::string(error.message()));
        }
    }

    void AddRef() const override {
        this->refs.fetch_add(1);
    }

    webrtc::RefCountReleaseStatus Release() const override {
        if (this->refs.fetch_sub(1) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }
private:
    ~CreateSdpObserver() override = default;

    std::function<void(const std::string&)> on_success;
    std::function<void(const std::string&)> on_failure;
    mutable std::atomic<int> refs {0};
};

class SetSdpObserver : public webrtc::SetSessionDescriptionObserver {
public:
    SetSdpObserver(std::function<void()> success, std::function<void(const std::string&)> failure) {
        this->on_success = std::move(success);
        this->on_failure = std::move(failure);
    }

    void OnSuccess() override {
        if (this->on_success) {
            this->on_success();
        }
    }

    void OnFailure(webrtc::RTCError error) override {
        if (this->on_failure) {
            this->on_failure(std::string(error.message()));
        }
    }

    void AddRef() const override {
        this->refs.fetch_add(1);
    }

    webrtc::RefCountReleaseStatus Release() const override {
        if (this->refs.fetch_sub(1) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }
private:
    ~SetSdpObserver() override = default;

    std::function<void()> on_success;
    std::function<void(const std::string&)> on_failure;
    mutable std::atomic<int> refs {0};
};

} // namespace

class SessionClient::Observer : public webrtc::PeerConnectionObserver {
public:
    explicit Observer(std::weak_ptr<SessionClient> session) {
        this->session = std::move(session);
    }

    void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState state) override {
        TAOYAO_LOG_DEBUG("监控会话信令状态：%d", static_cast<int>(state));
    }

    void OnAddStream(webrtc::scoped_refptr<webrtc::MediaStreamInterface> stream) override {
    }

    void OnRemoveStream(webrtc::scoped_refptr<webrtc::MediaStreamInterface> stream) override {
    }

    void OnDataChannel(webrtc::scoped_refptr<webrtc::DataChannelInterface> channel) override {
    }

    void OnRenegotiationNeeded() override {
    }

    void OnIceConnectionChange(webrtc::PeerConnectionInterface::IceConnectionState state) override {
        TAOYAO_LOG_INFO("监控会话ICE状态：%d", static_cast<int>(state));
    }

    void OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState state) override {
    }

    void OnIceCandidate(const webrtc::IceCandidateInterface* candidate) override {
        if (candidate == nullptr) {
            return;
        }
        const std::string mid = candidate->sdp_mid();
        const int index = candidate->sdp_mline_index();
        std::string value;
        candidate->ToString(&value);
        if (value.empty()) {
            return;
        }
        const auto strong = this->session.lock();
        if (!strong || strong->closed()) {
            return;
        }
        std::weak_ptr<SessionClient> weak = this->session;
        strong->Post([weak, mid, index, value]() {
            const auto client = weak.lock();
            if (client && !client->closed()) {
                client->SendLocalCandidate(mid, index, value);
            }
        });
    }

    void OnTrack(webrtc::scoped_refptr<webrtc::RtpTransceiverInterface> transceiver) override {
        if (transceiver == nullptr) {
            return;
        }
        auto receiver = transceiver->receiver();
        if (receiver == nullptr) {
            return;
        }
        const auto strong = this->session.lock();
        if (!strong || strong->closed()) {
            return;
        }
        std::weak_ptr<SessionClient> weak = this->session;
        strong->Post([weak, receiver]() {
            const auto client = weak.lock();
            if (client && !client->closed()) {
                client->OnRemoteTrack(receiver);
            }
        });
    }
private:
    std::weak_ptr<SessionClient> session;
};

SessionClient::SessionClient(
    Options value, MediaEngine* media_engine, VideoWindow* video_window, TaskRunner* task_runner, Sender message_sender
) {
    this->options = std::move(value);
    this->engine = media_engine;
    this->window = video_window;
    this->runner = task_runner;
    this->sender = std::move(message_sender);
}

SessionClient::~SessionClient() {
    this->Close();
}

std::string SessionClient::SourceId() const {
    const std::string source = this->options.name.empty() ? this->options.peer_client_id : this->options.name;
    // 加会话前缀：监控会话与会议消费者共用同一个VideoWindow，必须做命名空间隔离
    return "session:" + this->options.session_id + ":" + source;
}

void SessionClient::SetLocalTracks(
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio, webrtc::scoped_refptr<webrtc::VideoTrackInterface> video
) {
    this->local_audio = std::move(audio);
    this->local_video = std::move(video);
}

void SessionClient::Post(std::function<void()> task) {
    if (!task) {
        return;
    }
    if (this->runner != nullptr && !this->runner->IsCurrentThread()) {
        this->runner->Post(std::move(task));
    } else {
        task();
    }
}

void SessionClient::Start() {
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->Post([weak]() {
        const auto self = weak.lock();
        if (!self || self->closing.load()) {
            return;
        }
        if (!self->CreatePeerConnection()) {
            self->Close();
            return;
        }
        // 被监控端负责创建 Offer（与 Android、Web 端一致）
        self->CreateOffer();
    });
}

bool SessionClient::CreatePeerConnection() {
    if (this->peer_connection != nullptr) {
        return true;
    }
    if (this->engine == nullptr || this->engine->factory() == nullptr) {
        TAOYAO_LOG_ERROR("媒体引擎未初始化，无法创建监控会话");
        return false;
    }
    this->observer = std::make_unique<SessionClient::Observer>(this->shared_from_this());
    webrtc::PeerConnectionDependencies dependencies(this->observer.get());
    auto result = this->engine->factory()->CreatePeerConnectionOrError(
        this->engine->BuildConfiguration(true), std::move(dependencies)
    );
    if (!result.ok()) {
        TAOYAO_LOG_ERROR("创建PeerConnection失败：%s", std::string(result.error().message()).c_str());
        return false;
    }
    this->peer_connection = result.value();

    // 有本地轨道：sendrecv（发送本地媒体 + 接收对端媒体）
    // 没有本地轨道：recvonly（只接收）
    if (this->options.audio) {
        if (this->local_audio != nullptr) {
            auto added = this->peer_connection->AddTrack(this->local_audio, {"taoyao"});
            if (!added.ok()) {
                TAOYAO_LOG_WARN("添加本地音频轨道失败：%s", std::string(added.error().message()).c_str());
            }
        } else {
            webrtc::RtpTransceiverInit init;
            init.direction = webrtc::RtpTransceiverDirection::kRecvOnly;
            auto transceiver = this->peer_connection->AddTransceiver(webrtc::MediaType::AUDIO, init);
            if (!transceiver.ok()) {
                TAOYAO_LOG_WARN("添加音频接收通道失败：%s", std::string(transceiver.error().message()).c_str());
            }
        }
    }
    if (this->options.video) {
        if (this->local_video != nullptr) {
            auto added = this->peer_connection->AddTrack(this->local_video, {"taoyao"});
            if (!added.ok()) {
                TAOYAO_LOG_WARN("添加本地视频轨道失败：%s", std::string(added.error().message()).c_str());
            }
        } else {
            webrtc::RtpTransceiverInit init;
            init.direction = webrtc::RtpTransceiverDirection::kRecvOnly;
            auto transceiver = this->peer_connection->AddTransceiver(webrtc::MediaType::VIDEO, init);
            if (!transceiver.ok()) {
                TAOYAO_LOG_WARN("添加视频接收通道失败：%s", std::string(transceiver.error().message()).c_str());
            }
        }
    }
    TAOYAO_LOG_INFO(
        "监控会话创建：%s - %s - 发送音频：%s 发送视频：%s",
        this->options.session_id.c_str(),
        this->options.name.c_str(),
        this->local_audio != nullptr ? "是" : "否",
        this->local_video != nullptr ? "是" : "否"
    );
    return true;
}

void SessionClient::CreateOffer() {
    if (this->peer_connection == nullptr) {
        return;
    }
    webrtc::PeerConnectionInterface::RTCOfferAnswerOptions options;
    options.offer_to_receive_audio = this->options.audio ? 1 : 0;
    options.offer_to_receive_video = this->options.video ? 1 : 0;
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->peer_connection->CreateOffer(
        new CreateSdpObserver(
            [weak](const std::string& sdp) {
                const auto self = weak.lock();
                if (!self || sdp.empty()) {
                    return;
                }
                self->Post([weak, sdp]() {
                    const auto client = weak.lock();
                    if (client && !client->closing.load()) {
                        client->SetLocalSdp(sdp, true);
                    }
                });
            },
            [](const std::string& message) {
                TAOYAO_LOG_ERROR("监控会话创建Offer失败：%s", message.c_str());
            }
        ),
        options
    );
}

void SessionClient::CreateAnswer() {
    if (this->peer_connection == nullptr) {
        return;
    }
    webrtc::PeerConnectionInterface::RTCOfferAnswerOptions options;
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->peer_connection->CreateAnswer(
        new CreateSdpObserver(
            [weak](const std::string& sdp) {
                const auto self = weak.lock();
                if (!self || sdp.empty()) {
                    return;
                }
                self->Post([weak, sdp]() {
                    const auto client = weak.lock();
                    if (client && !client->closing.load()) {
                        client->SetLocalSdp(sdp, false);
                    }
                });
            },
            [](const std::string& message) {
                TAOYAO_LOG_ERROR("监控会话创建Answer失败：%s", message.c_str());
            }
        ),
        options
    );
}

void SessionClient::SetLocalSdp(const std::string& sdp, bool offer) {
    if (this->peer_connection == nullptr) {
        return;
    }
    webrtc::SdpParseError error;
    auto description = webrtc::CreateSessionDescription(
        offer ? webrtc::SdpType::kOffer : webrtc::SdpType::kAnswer, sdp, &error
    );
    if (!description) {
        TAOYAO_LOG_ERROR("本地SDP解析失败：%s", error.description.c_str());
        return;
    }
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->peer_connection->SetLocalDescription(
        new SetSdpObserver(
            [weak, sdp, offer]() {
                const auto self = weak.lock();
                if (!self) {
                    return;
                }
                self->Post([weak, sdp, offer]() {
                    const auto client = weak.lock();
                    if (client && !client->closing.load()) {
                        client->SendSdp(sdp, offer);
                    }
                });
            },
            [](const std::string& message) {
                TAOYAO_LOG_ERROR("设置本地SDP失败：%s", message.c_str());
            }
        ),
        description.release()
    );
}

void SessionClient::SetRemoteSdp(const std::string& sdp, bool offer) {
    if (this->peer_connection == nullptr) {
        return;
    }
    const auto state = this->peer_connection->signaling_state();
    if (offer && state == webrtc::PeerConnectionInterface::SignalingState::kHaveLocalOffer) {
        // 被动监控不会主动发起会话，正常不会出现双方同时Offer；忽略冲突Offer
        TAOYAO_LOG_WARN("监控会话收到冲突Offer，忽略：%s", this->options.session_id.c_str());
        return;
    }
    webrtc::SdpParseError error;
    auto description = webrtc::CreateSessionDescription(
        offer ? webrtc::SdpType::kOffer : webrtc::SdpType::kAnswer, sdp, &error
    );
    if (!description) {
        TAOYAO_LOG_ERROR("远端SDP解析失败：%s", error.description.c_str());
        return;
    }
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->peer_connection->SetRemoteDescription(
        new SetSdpObserver(
            [weak, offer]() {
                const auto self = weak.lock();
                if (!self) {
                    return;
                }
                self->Post([weak, offer]() {
                    const auto client = weak.lock();
                    if (!client || client->closing.load()) {
                        return;
                    }
                    client->remote_description_set.store(true);
                    client->FlushCandidates();
                    if (offer) {
                        client->CreateAnswer();
                    }
                });
            },
            [](const std::string& message) {
                TAOYAO_LOG_ERROR("设置远端SDP失败：%s", message.c_str());
            }
        ),
        description.release()
    );
}

void SessionClient::SendSdp(const std::string& sdp, bool offer) {
    if (this->closing.load()) {
        return;
    }
    nlohmann::json body = {
        {"sessionId", this->options.session_id},
        {"type", offer ? "offer" : "answer"},
        {"sdp", sdp},
    };
    this->SendExchange(std::move(body));
}

void SessionClient::SendLocalCandidate(const std::string& mid, int index, const std::string& candidate) {
    if (this->closing.load()) {
        return;
    }
    // 注意：type 必须为 candidate，否则对端（Android/Web）无法识别媒体交换类型
    nlohmann::json body = {
        {"sessionId", this->options.session_id},
        {"type", "candidate"},
        {"candidate",
         {
             {"sdpMid", mid},
             {"sdpMLineIndex", index},
             {"candidate", candidate},
         }},
    };
    this->SendExchange(std::move(body));
}

void SessionClient::SendExchange(nlohmann::json body) {
    if (!this->sender) {
        return;
    }
    this->sender(MakeMessage("session::exchange", std::move(body)));
}

void SessionClient::AddRemoteCandidate(const std::string& mid, int index, const std::string& candidate) {
    if (this->peer_connection == nullptr) {
        return;
    }
    if (!this->remote_description_set.load()) {
        if (this->candidates.size() < 128) {
            this->candidates.push_back(CandidateInfo {mid, index, candidate});
        }
        return;
    }
    webrtc::SdpParseError error;
    auto ice_candidate = webrtc::CreateIceCandidate(mid, index, candidate, &error);
    if (!ice_candidate) {
        TAOYAO_LOG_WARN("远端Candidate解析失败：%s", error.description.c_str());
        return;
    }
    if (!this->peer_connection->AddIceCandidate(ice_candidate)) {
        TAOYAO_LOG_WARN("添加远端Candidate失败：%s", this->options.session_id.c_str());
    }
}

void SessionClient::FlushCandidates() {
    const auto candidates = std::move(this->candidates);
    this->candidates.clear();
    for (const auto& item : candidates) {
        this->AddRemoteCandidate(item.mid, item.index, item.candidate);
    }
}

void SessionClient::OnRemoteTrack(webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver) {
    if (this->closing.load() || receiver == nullptr) {
        return;
    }
    const auto track = receiver->track();
    if (track == nullptr) {
        return;
    }
    if (track->kind() == webrtc::MediaStreamTrackInterface::kAudioKind) {
        this->remote_audio = webrtc::scoped_refptr<webrtc::AudioTrackInterface>(
            static_cast<webrtc::AudioTrackInterface*>(track.get())
        );
        this->remote_audio->set_enabled(true);
        TAOYAO_LOG_INFO("监控会话接收音频：%s", this->options.session_id.c_str());
        return;
    }
    if (track->kind() != webrtc::MediaStreamTrackInterface::kVideoKind) {
        return;
    }
    this->remote_video = webrtc::scoped_refptr<webrtc::VideoTrackInterface>(
        static_cast<webrtc::VideoTrackInterface*>(track.get())
    );
    this->remote_video->set_enabled(true);
    if (this->video_sink == nullptr) {
        this->video_sink = std::make_unique<VideoSink>(this->window, this->SourceId());
    }
    this->remote_video->AddOrUpdateSink(this->video_sink.get(), webrtc::VideoSinkWants {});
    TAOYAO_LOG_INFO("监控会话接收视频：%s - %s", this->options.session_id.c_str(), this->SourceId().c_str());
}

void SessionClient::Exchange(const Message& message) {
    const nlohmann::json body = message.body.is_object() ? message.body : nlohmann::json::object();
    const std::string type = body.value("type", std::string());
    const std::string sdp = body.value("sdp", std::string());
    std::string mid;
    int index = 0;
    std::string candidate;
    if (body.contains("candidate") && body["candidate"].is_object()) {
        const nlohmann::json& item = body["candidate"];
        mid = item.value("sdpMid", std::string());
        index = item.value("sdpMLineIndex", 0);
        candidate = item.value("candidate", std::string());
    }

    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->Post([weak, type, sdp, mid, index, candidate]() {
        const auto self = weak.lock();
        if (!self || self->closing.load()) {
            return;
        }
        if (!sdp.empty() && (type == "offer" || type == "answer")) {
            self->SetRemoteSdp(sdp, type == "offer");
            return;
        }
        if (type == "candidate" && !candidate.empty()) {
            self->AddRemoteCandidate(mid, index, candidate);
            return;
        }
        TAOYAO_LOG_WARN("监控会话媒体交换类型无效：%s", type.c_str());
    });
}

void SessionClient::Pause(const std::string& type, bool pause) {
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->Post([weak, type, pause]() {
        const auto self = weak.lock();
        if (!self || self->closing.load()) {
            return;
        }
        // 对端控制的是本端发送的媒体：暂停/恢复本地轨道
        if (type == "audio") {
            if (self->local_audio != nullptr) {
                self->local_audio->set_enabled(!pause);
            }
        } else if (type == "video") {
            if (self->local_video != nullptr) {
                self->local_video->set_enabled(!pause);
            }
        } else {
            if (self->local_audio != nullptr) {
                self->local_audio->set_enabled(!pause);
            }
            if (self->local_video != nullptr) {
                self->local_video->set_enabled(!pause);
            }
        }
        TAOYAO_LOG_INFO(
            "监控会话%s本地媒体：%s - %s",
            pause ? "暂停" : "恢复",
            type.empty() ? "全部" : type.c_str(),
            self->options.session_id.c_str()
        );
    });
}

void SessionClient::CloseSink() {
    if (this->remote_video != nullptr && this->video_sink != nullptr) {
        this->remote_video->RemoveSink(this->video_sink.get());
    }
    this->video_sink.reset();
}

void SessionClient::Close() {
    if (this->closing.exchange(true)) {
        return;
    }
    this->CloseSink();
    this->remote_video = nullptr;
    this->remote_audio = nullptr;
    if (this->peer_connection != nullptr) {
        this->peer_connection->Close();
        this->peer_connection = nullptr;
    }
    this->observer.reset();
    this->candidates.clear();
    if (this->window != nullptr) {
        this->window->RemoveSource(this->SourceId());
    }
    TAOYAO_LOG_INFO("监控会话关闭：%s", this->options.session_id.c_str());
}

} // namespace taoyao
