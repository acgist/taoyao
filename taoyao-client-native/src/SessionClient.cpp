#include "taoyao/SessionClient.h"

#include <atomic>
#include <utility>

#include "api/jsep.h"
#include "api/media_stream_interface.h"
#include "api/rtp_receiver_interface.h"
#include "api/rtp_transceiver_interface.h"

#include "taoyao/Log.h"

class CreateSdpObserver : public webrtc::CreateSessionDescriptionObserver {
private:
    ~CreateSdpObserver() override = default;
private:
    std::function<void(const std::string&)> on_success;
    std::function<void(const std::string&)> on_failure;
    mutable std::atomic<int> refs {0};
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
};

class SetSdpObserver : public webrtc::SetSessionDescriptionObserver {
private:
    ~SetSdpObserver() override = default;
private:
    std::function<void()> on_success;
    std::function<void(const std::string&)> on_failure;
    mutable std::atomic<int> refs {0};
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
};

class taoyao::SessionClient::Observer : public webrtc::PeerConnectionObserver {
private:
    std::weak_ptr<SessionClient> session;
public:
    explicit Observer(std::weak_ptr<SessionClient> session) : session(std::move(session)) {
    }

    void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState state) override {
        auto strong = this->session.lock();
        if (strong) {
            TAOYAO_LOG_DEBUG("监控会话信令状态: %s = %d", strong->SourceId().c_str(), static_cast<int>(state));
        }
    }

    void OnAddStream(webrtc::scoped_refptr<webrtc::MediaStreamInterface> stream) override {
        auto strong = this->session.lock();
        if (strong) {
            TAOYAO_LOG_DEBUG("监控会话添加流: %s", strong->SourceId().c_str());
        }
    }

    void OnRemoveStream(webrtc::scoped_refptr<webrtc::MediaStreamInterface> stream) override {
        auto strong = this->session.lock();
        if (strong) {
            TAOYAO_LOG_DEBUG("监控会话移除流: %s", strong->SourceId().c_str());
        }
    }

    void OnDataChannel(webrtc::scoped_refptr<webrtc::DataChannelInterface> channel) override {
    }

    void OnRenegotiationNeeded() override {
    }

    void OnIceConnectionChange(webrtc::PeerConnectionInterface::IceConnectionState state) override {
        auto strong = this->session.lock();
        if (strong) {
            TAOYAO_LOG_DEBUG("监控会话ICE连接状态: %s = %d", strong->SourceId().c_str(), static_cast<int>(state));
        }
    }

    void OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState state) override {
        auto strong = this->session.lock();
        if (strong) {
            TAOYAO_LOG_DEBUG("监控会话ICE收集状态: %s = %d", strong->SourceId().c_str(), static_cast<int>(state));
        }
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
        if (strong) {
            TAOYAO_LOG_DEBUG("监控会话添加候选者: %s", strong->SourceId().c_str());
            auto weak = this->session;
            strong->Post([weak, mid, index, value]() {
                auto client = weak.lock();
                if (client) {
                    client->SendLocalCandidate(mid, index, value);
                }
            });
        }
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
        if (strong) {
            TAOYAO_LOG_DEBUG("监控会话添加轨道: %s", strong->SourceId().c_str());
            auto weak = this->session;
            strong->Post([weak, receiver]() {
                auto client = weak.lock();
                if (client) {
                    client->OnRemoteTrack(receiver);
                }
            });
        }
    }
};

taoyao::SessionClient::SessionClient(
    Options options,
    MediaEngine* media_engine,
    VideoWindow* video_window,
    TaskRunner* task_runner,
    Sender sender,
    Requester requester
) :
    options(std::move(options)),
    engine(media_engine),
    window(video_window),
    runner(task_runner),
    sender(std::move(sender)),
    requester(std::move(requester)) {
}

taoyao::SessionClient::~SessionClient() {
    this->Close();
}

void taoyao::SessionClient::SetLocalTracks(
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio, webrtc::scoped_refptr<webrtc::VideoTrackInterface> video
) {
    this->local_audio = std::move(audio);
    this->local_video = std::move(video);
}

void taoyao::SessionClient::Start() {
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->Post([weak]() {
        const auto client = weak.lock();
        if (!client || client->closed_flag.load()) {
            return;
        }
        if (!client->CreatePeerConnection()) {
            client->Close();
            return;
        }
        client->CreateOffer();
    });
}

void taoyao::SessionClient::Exchange(const nlohmann::json& body) {
    const std::string sdp = body.value("sdp", std::string());
    const std::string type = body.value("type", std::string());
    std::string mid;
    int index = 0;
    std::string candidate;
    if (body.contains("candidate") && body["candidate"].is_object()) {
        const nlohmann::json& value = body["candidate"];
        mid = value.value("sdpMid", std::string());
        index = value.value("sdpMLineIndex", 0);
        candidate = value.value("candidate", std::string());
    }
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->Post([weak, sdp, type, mid, index, candidate]() {
        const auto client = weak.lock();
        if (!client || client->closed_flag.load()) {
            return;
        }
        if (type == "offer" || type == "answer") {
            client->SetRemoteSdp(sdp, type == "offer");
            return;
        }
        if (type == "candidate") {
            client->AddRemoteCandidate(mid, index, candidate);
            return;
        }
        TAOYAO_LOG_WARN("没有适配交换类型: %s", type.c_str());
    });
}

void taoyao::SessionClient::Pause(const std::string& type, bool pause) {
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->Post([weak, type, pause]() {
        const auto client = weak.lock();
        if (!client || client->closed_flag.load()) {
            return;
        }
        TAOYAO_LOG_DEBUG("监控会话媒体操作: %s => %s", type.c_str(), pause ? "暂停" : "恢复");
        if (type == "audio") {
            if (client->local_audio != nullptr) {
                client->local_audio->set_enabled(!pause);
            }
        } else if (type == "video") {
            if (client->local_video != nullptr) {
                client->local_video->set_enabled(!pause);
            }
        } else {
            if (client->local_audio != nullptr) {
                client->local_audio->set_enabled(!pause);
            }
            if (client->local_video != nullptr) {
                client->local_video->set_enabled(!pause);
            }
        }
    });
}

std::string taoyao::SessionClient::SourceId() const {
    return "session:" + this->options.session_id + ":" + this->options.remote_client_id;
}

void taoyao::SessionClient::Post(std::function<void()> task) {
    if (!task) {
        return;
    }
    if (this->runner != nullptr && !this->runner->IsCurrentThread()) {
        this->runner->Post(std::move(task));
    } else {
        task();
    }
}

void taoyao::SessionClient::Close() {
    if (this->closed_flag.exchange(true)) {
        return;
    }
    if (this->remote_video != nullptr && this->video_sink != nullptr) {
        this->remote_video->RemoveSink(this->video_sink.get());
    }
    this->video_sink.reset();
    this->remote_audio = nullptr;
    this->remote_video = nullptr;
    if (this->peer_connection != nullptr) {
        this->peer_connection->Close();
        this->peer_connection = nullptr;
    }
    this->local_audio = nullptr;
    this->local_video = nullptr;
    this->observer.reset();
    this->pending_candidates.clear();
    if (this->window != nullptr) {
        this->window->RemoveSource(this->SourceId());
    }
    TAOYAO_LOG_INFO("监控会话关闭: %s", this->options.session_id.c_str());
}

bool taoyao::SessionClient::CreatePeerConnection() {
    if (this->peer_connection != nullptr) {
        return true;
    }
    if (this->engine == nullptr || this->engine->factory() == nullptr) {
        return false;
    }
    this->observer = std::make_unique<SessionClient::Observer>(this->shared_from_this());
    webrtc::PeerConnectionDependencies dependencies(this->observer.get());
    auto result = this->engine->factory()->CreatePeerConnectionOrError(
        this->engine->BuildConfiguration(true), std::move(dependencies)
    );
    if (!result.ok()) {
        TAOYAO_LOG_WARN("创建PeerConnection失败: %s", std::string(result.error().message()).c_str());
        return false;
    }
    this->peer_connection = result.value();
    if (this->options.audio) {
        if (this->local_audio != nullptr) {
            auto added = this->peer_connection->AddTrack(this->local_audio, {"taoyao-audio"});
            if (!added.ok()) {
                TAOYAO_LOG_WARN("添加本地音频轨道失败: %s", std::string(added.error().message()).c_str());
            }
        } else {
            webrtc::RtpTransceiverInit init;
            init.direction = webrtc::RtpTransceiverDirection::kRecvOnly;
            auto transceiver = this->peer_connection->AddTransceiver(webrtc::MediaType::AUDIO, init);
            if (!transceiver.ok()) {
                TAOYAO_LOG_WARN("添加音频接收通道失败: %s", std::string(transceiver.error().message()).c_str());
            }
        }
    }
    if (this->options.video) {
        if (this->local_video != nullptr) {
            auto added = this->peer_connection->AddTrack(this->local_video, {"taoyao-video"});
            if (!added.ok()) {
                TAOYAO_LOG_WARN("添加本地视频轨道失败: %s", std::string(added.error().message()).c_str());
            }
        } else {
            webrtc::RtpTransceiverInit init;
            init.direction = webrtc::RtpTransceiverDirection::kRecvOnly;
            auto transceiver = this->peer_connection->AddTransceiver(webrtc::MediaType::VIDEO, init);
            if (!transceiver.ok()) {
                TAOYAO_LOG_WARN("添加视频接收通道失败: %s", std::string(transceiver.error().message()).c_str());
            }
        }
    }
    TAOYAO_LOG_INFO("监控会话创建: %s - %s", this->options.session_id.c_str(), this->options.name.c_str());
    return true;
}

void taoyao::SessionClient::CreateOffer() {
    if (this->peer_connection == nullptr) {
        return;
    }
    webrtc::PeerConnectionInterface::RTCOfferAnswerOptions options;
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->peer_connection->CreateOffer(
        // TODO delete
        new CreateSdpObserver(
            [weak](const std::string& sdp) {
                const auto client = weak.lock();
                if (client) {
                    client->Post([weak, sdp]() {
                        const auto client = weak.lock();
                        if (client) {
                            client->SetLocalSdp(std::move(sdp), true);
                        }
                    });
                }
            },
            [](const std::string& message) {
                TAOYAO_LOG_WARN("监控会话创建Offer失败: %s", message.c_str());
            }
        ),
        options
    );
}

void taoyao::SessionClient::CreateAnswer() {
    if (this->peer_connection == nullptr) {
        return;
    }
    webrtc::PeerConnectionInterface::RTCOfferAnswerOptions options;
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->peer_connection->CreateAnswer(
        // TODO delete
        new CreateSdpObserver(
            [weak](const std::string& sdp) {
                const auto client = weak.lock();
                if (client) {
                    client->Post([weak, sdp]() {
                        const auto client = weak.lock();
                        if (client) {
                            client->SetLocalSdp(std::move(sdp), false);
                        }
                    });
                }
            },
            [](const std::string& message) {
                TAOYAO_LOG_WARN("监控会话创建Answer失败: %s", message.c_str());
            }
        ),
        options
    );
}

void taoyao::SessionClient::SetLocalSdp(const std::string& sdp, bool offer) {
    if (sdp.empty() || this->peer_connection == nullptr || this->closed_flag.load()) {
        return;
    }
    webrtc::SdpParseError error;
    auto description = webrtc::CreateSessionDescription(
        offer ? webrtc::SdpType::kOffer : webrtc::SdpType::kAnswer, sdp, &error
    );
    if (!description) {
        TAOYAO_LOG_WARN("本地SDP解析失败: %s", error.description.c_str());
        return;
    }
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->peer_connection->SetLocalDescription(
        // TODO delete
        new SetSdpObserver(
            [weak, sdp, offer]() {
                const auto client = weak.lock();
                if (client) {
                    client->Post([weak, sdp, offer]() {
                        const auto client = weak.lock();
                        if (client) {
                            client->SendSdp(sdp, offer);
                        }
                    });
                }
            },
            [](const std::string& message) {
                TAOYAO_LOG_WARN("设置本地SDP失败: %s", message.c_str());
            }
        ),
        description.release()
    );
}

void taoyao::SessionClient::SetRemoteSdp(const std::string& sdp, bool offer) {
    if (sdp.empty() || this->peer_connection == nullptr || this->closed_flag.load()) {
        return;
    }
    const auto state = this->peer_connection->signaling_state();
    if (offer && state == webrtc::PeerConnectionInterface::SignalingState::kHaveLocalOffer) {
        TAOYAO_LOG_WARN("监控会话收到冲突Offer忽略: %s", this->options.session_id.c_str());
        return;
    }
    webrtc::SdpParseError error;
    auto description = webrtc::CreateSessionDescription(
        offer ? webrtc::SdpType::kOffer : webrtc::SdpType::kAnswer, sdp, &error
    );
    if (!description) {
        TAOYAO_LOG_WARN("远端SDP解析失败: %s", error.description.c_str());
        return;
    }
    std::weak_ptr<SessionClient> weak = this->weak_from_this();
    this->peer_connection->SetRemoteDescription(
        // TODO delete
        new SetSdpObserver(
            [weak, offer]() {
                const auto client = weak.lock();
                if (client) {
                    client->Post([weak, offer]() {
                        const auto client = weak.lock();
                        if (client) {
                            client->remote_flag.store(true);
                            const auto candidates = std::move(client->pending_candidates);
                            client->pending_candidates.clear();
                            for (const auto& value : candidates) {
                                client->AddRemoteCandidate(value.mid, value.index, value.candidate);
                            }
                            if (offer) {
                                client->CreateAnswer();
                            }
                        }
                    });
                }
            },
            [](const std::string& message) {
                TAOYAO_LOG_WARN("设置远端SDP失败: %s", message.c_str());
            }
        ),
        description.release()
    );
}

void taoyao::SessionClient::SendSdp(const std::string& sdp, bool offer) {
    if (sdp.empty() || this->closed_flag.load()) {
        return;
    }
    // clang-format off
    nlohmann::json body = {
        {"sessionId", this->options.session_id  },
        {"type",      offer ? "offer" : "answer"},
        {"sdp",       sdp                       },
    };
    // clang-format on
    this->SendExchange(std::move(body));
}

void taoyao::SessionClient::SendExchange(nlohmann::json body) {
    if (!this->sender) {
        return;
    }
    this->sender(MakeMessage("session::exchange", std::move(body)));
}

void taoyao::SessionClient::SendLocalCandidate(const std::string& mid, int index, const std::string& candidate) {
    if (candidate.empty() || this->closed_flag.load()) {
        return;
    }
    // clang-format off
    nlohmann::json body = {
        {"sessionId", this->options.session_id},
        {"type",      "candidate"             },
        {"candidate",
         {
             {"sdpMid",        mid      },
             {"sdpMLineIndex", index    },
             {"candidate",     candidate},
         }},
    };
    // clang-format on
    this->SendExchange(std::move(body));
}

void taoyao::SessionClient::AddRemoteCandidate(const std::string& mid, int index, const std::string& candidate) {
    if (candidate.empty() || this->closed_flag.load() || this->peer_connection == nullptr) {
        return;
    }
    if (!this->remote_flag.load()) {
        if (this->pending_candidates.size() < 128) {
            this->pending_candidates.push_back(CandidateInfo {mid, index, candidate});
        } else {
            TAOYAO_LOG_WARN("监控会话收到远端Candidate队列已满: %s", this->options.session_id.c_str());
        }
        return;
    }
    webrtc::SdpParseError error;
    auto ice_candidate = webrtc::CreateIceCandidate(mid, index, candidate, &error);
    if (!ice_candidate) {
        TAOYAO_LOG_WARN("远端Candidate解析失败: %s", error.description.c_str());
        return;
    }
    if (!this->peer_connection->AddIceCandidate(ice_candidate)) {
        TAOYAO_LOG_WARN("远端Candidate添加失败: %s", this->options.session_id.c_str());
    }
}

void taoyao::SessionClient::OnRemoteTrack(webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver) {
    if (receiver == nullptr || this->closed_flag.load()) {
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
        TAOYAO_LOG_INFO("监控会话接收音频: %s", this->options.session_id.c_str());
    } else if (track->kind() == webrtc::MediaStreamTrackInterface::kVideoKind) {
        this->remote_video = webrtc::scoped_refptr<webrtc::VideoTrackInterface>(
            static_cast<webrtc::VideoTrackInterface*>(track.get())
        );
        this->remote_video->set_enabled(true);
        if (this->video_sink == nullptr) {
            this->video_sink = std::make_unique<VideoSink>(this->window, this->SourceId());
        }
        this->remote_video->AddOrUpdateSink(this->video_sink.get(), webrtc::VideoSinkWants {});
        TAOYAO_LOG_INFO("监控会话接收视频: %s", this->options.session_id.c_str());
    } else {
        TAOYAO_LOG_WARN("未知轨道类型: %s", track->kind().c_str());
    }
}
