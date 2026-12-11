#include "taoyao/RoomClient.h"

#include <future>
#include <utility>

#include "api/media_stream_interface.h"

#include "taoyao/Log.h"

class taoyao::RoomClient::SendTransportListener : public mediasoupclient::SendTransport::Listener {
private:
    std::weak_ptr<RoomClient> room;
public:
    SendTransportListener(std::weak_ptr<RoomClient> room) : room(std::move(room)) {
    }

    std::future<void> OnConnect(mediasoupclient::Transport* transport, const nlohmann::json& dtls_parameters) override {
        const auto client = this->room.lock();
        if (client != nullptr && transport != nullptr) {
            // clang-format off
            nlohmann::json body = {
                {"roomId",         client->options.room_id},
                {"transportId",    transport->GetId()     },
                {"dtlsParameters", dtls_parameters        },
            };
            // clang-format on
            TAOYAO_LOG_INFO("发送通道连接: %s - %s", client->options.room_id.c_str(), transport->GetId().c_str());
            client->Request("media::transport::webrtc::connect", std::move(body), nullptr);
        }
        std::promise<void> promise;
        promise.set_value();
        return promise.get_future();
    }

    void OnConnectionStateChange(mediasoupclient::Transport* transport, const std::string& connection_state) override {
        if (transport != nullptr) {
            TAOYAO_LOG_INFO("发送通道状态: %s - %s", transport->GetId().c_str(), connection_state.c_str());
        }
    }

    std::future<std::string> OnProduce(
        mediasoupclient::SendTransport* transport,
        const std::string& kind,
        nlohmann::json rtp_parameters,
        const nlohmann::json& app_data
    ) override {
        std::string producer_id;
        const auto client = this->room.lock();
        if (client != nullptr && transport != nullptr) {
            // clang-format off
            nlohmann::json body = {
                {"kind",          kind                     },
                {"roomId",        client->options.room_id  },
                {"transportId",   transport->GetId()       },
                {"rtpParameters", std::move(rtp_parameters)},
            };
            // clang-format on
            nlohmann::json response;
            if (client->Request("media::produce", std::move(body), &response)) {
                producer_id = response.value("producerId", std::string());
            }
            TAOYAO_LOG_INFO(
                "生产媒体: %s - %s - %s => %s",
                client->options.room_id.c_str(),
                kind.c_str(),
                transport->GetId().c_str(),
                producer_id.c_str()
            );
        }
        std::promise<std::string> promise;
        promise.set_value(producer_id);
        return promise.get_future();
    }

    std::future<std::string> OnProduceData(
        mediasoupclient::SendTransport* transport,
        const nlohmann::json& sctp_stream_parameters,
        const std::string& label,
        const std::string& protocol,
        const nlohmann::json& app_data
    ) override {
        std::promise<std::string> promise;
        promise.set_value(std::string());
        return promise.get_future();
    }
};

class taoyao::RoomClient::RecvTransportListener : public mediasoupclient::RecvTransport::Listener {
private:
    std::weak_ptr<RoomClient> room;
public:
    RecvTransportListener(std::weak_ptr<RoomClient> room) : room(std::move(room)) {
    }

    std::future<void> OnConnect(mediasoupclient::Transport* transport, const nlohmann::json& dtls_parameters) override {
        const auto client = this->room.lock();
        if (client != nullptr && transport != nullptr) {
            // clang-format off
            nlohmann::json body = {
                {"roomId",         client->options.room_id},
                {"transportId",    transport->GetId()     },
                {"dtlsParameters", dtls_parameters        },
            };
            // clang-format on
            TAOYAO_LOG_INFO("接收通道连接: %s - %s", client->options.room_id.c_str(), transport->GetId().c_str());
            client->Request("media::transport::webrtc::connect", std::move(body), nullptr);
        }
        std::promise<void> promise;
        promise.set_value();
        return promise.get_future();
    }

    void OnConnectionStateChange(mediasoupclient::Transport* transport, const std::string& connection_state) override {
        if (transport != nullptr) {
            TAOYAO_LOG_INFO("接收通道状态: %s - %s", transport->GetId().c_str(), connection_state.c_str());
        }
    }
};

class taoyao::RoomClient::ProducerListener : public mediasoupclient::Producer::Listener {
private:
    std::weak_ptr<RoomClient> room;
public:
    ProducerListener(std::weak_ptr<RoomClient> room) : room(std::move(room)) {
    }

    void OnTransportClose(mediasoupclient::Producer* producer) override {
        if (producer == nullptr) {
            return;
        }
        const auto client = this->room.lock();
        if (client == nullptr) {
            return;
        }
        const std::string producer_id = producer->GetId();
        std::weak_ptr<RoomClient> weak = this->room;
        client->Post([weak, producer_id]() {
            const auto strong = weak.lock();
            if (strong) {
                strong->CloseProducer(producer_id);
            }
        });
    }
};

class taoyao::RoomClient::ConsumerListener : public mediasoupclient::Consumer::Listener {
private:
    std::weak_ptr<RoomClient> room;
public:
    ConsumerListener(std::weak_ptr<RoomClient> room) : room(std::move(room)) {
    }

    void OnTransportClose(mediasoupclient::Consumer* consumer) override {
        if (consumer == nullptr) {
            return;
        }
        const auto client = this->room.lock();
        if (client == nullptr) {
            return;
        }
        const std::string consumer_id = consumer->GetId();
        std::weak_ptr<RoomClient> weak = this->room;
        client->Post([weak, consumer_id]() {
            const auto strong = weak.lock();
            if (strong) {
                strong->CloseConsumer(consumer_id);
            }
        });
    }
};

taoyao::RoomClient::RoomClient(
    Options options,
    MediaEngine* media_engine,
    VideoWindow* video_window,
    TaskRunner* task_runner,
    Sender message_sender,
    Requester message_requester
) :
    options(std::move(options)),
    engine(media_engine),
    window(video_window),
    runner(task_runner),
    sender(std::move(message_sender)),
    requester(std::move(message_requester)),
    producer_listener(std::make_unique<ProducerListener>(this->weak_from_this())) {
}

taoyao::RoomClient::~RoomClient() {
    this->Close();
}

void taoyao::RoomClient::SetLocalTracks(
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio, webrtc::scoped_refptr<webrtc::VideoTrackInterface> video
) {
    this->local_audio = std::move(audio);
    this->local_video = std::move(video);
}

bool taoyao::RoomClient::Enter() {
    std::lock_guard<std::mutex> lock(this->enter_mutex);
    if (this->closed_flag.load()) {
        return false;
    }
    if (this->entered_flag.load()) {
        return true;
    }
    if (this->engine == nullptr || this->engine->factory() == nullptr) {
        return false;
    }
    nlohmann::json capabilities;
    if (!this->Request("media::router::rtp::capabilities", nlohmann::json {{"roomId", this->options.room_id}}, &capabilities)) {
        return false;
    }
    const nlohmann::json rtp_capabilities = capabilities.value("rtpCapabilities", nlohmann::json::object());
    if (!rtp_capabilities.is_object() || rtp_capabilities.empty()) {
        TAOYAO_LOG_WARN("房间路由能力为空: %s", this->options.room_id.c_str());
        return false;
    }
    mediasoupclient::PeerConnection::Options options;
    options.factory = this->engine->factory();
    options.config = this->engine->BuildConfiguration(false);
    try {
        this->device = std::make_unique<mediasoupclient::Device>();
        this->device->Load(rtp_capabilities, &options, false);
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("加载路由能力异常: %s - %s", this->options.room_id.c_str(), e.what());
        return false;
    }
    // clang-format off
    nlohmann::json enter = {
        {"roomId",          this->options.room_id             },
        {"password",        this->options.password            },
        {"rtpCapabilities", this->device->GetRtpCapabilities()},
    };
    // clang-format on
    if (!this->Request("room::enter", std::move(enter), nullptr)) {
        return false;
    }
    if (!this->CreateSendTransport()) {
        return false;
    }
    if (!this->CreateRecvTransport()) {
        return false;
    }
    this->ProduceLocal();
    if (!this->pending_consumes.empty()) {
        const auto consumes = std::move(this->pending_consumes);
        this->pending_consumes.clear();
        for (const auto& value : consumes) {
            this->Consume(value);
        }
    }
    TAOYAO_LOG_INFO("进入房间成功: %s", this->options.room_id.c_str());
    this->entered_flag.store(true);
    return true;
}

void taoyao::RoomClient::Consume(const Message& message) {
    const nlohmann::json body = message.body.is_object() ? message.body : nlohmann::json::object();
    const std::string kind = body.value("kind", std::string());
    const std::string consumer_id = body.value("consumerId", std::string());
    const std::string producer_id = body.value("producerId", std::string());
    if (kind.empty() || consumer_id.empty() || producer_id.empty()) {
        TAOYAO_LOG_WARN("消费媒体参数错误: %s", body.dump().c_str());
        return;
    }
    if (this->recv_transport == nullptr) {
        if (this->pending_consumes.size() < 128) {
            this->pending_consumes.push_back(message);
        } else {
            TAOYAO_LOG_WARN("接收通道未就绪暂存消费消息队列已满: %s", consumer_id.c_str());
        }
        return;
    }
    if (this->consumers.find(consumer_id) != this->consumers.end()) {
        TAOYAO_LOG_DEBUG("消费者已经存在: %s", consumer_id.c_str());
        return;
    }
    nlohmann::json rtp_parameters = body.value("rtpParameters", nlohmann::json::object());
    std::string source_id = body.value("sourceId", std::string());
    std::unique_ptr<mediasoupclient::Consumer> consumer;
    try {
        consumer.reset(
            this->recv_transport->Consume(this->consumer_listener.get(), consumer_id, producer_id, kind, &rtp_parameters)
        );
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("创建消费者异常: %s - %s", consumer_id.c_str(), e.what());
        return;
    }
    if (consumer == nullptr) {
        TAOYAO_LOG_WARN("创建消费者失败: %s", consumer_id.c_str());
        return;
    }
    if (body.value("producerPaused", false)) {
        consumer->Pause();
    }
    if (kind == "video" && this->window != nullptr) {
        auto* track = consumer->GetTrack();
        if (track != nullptr) {
            auto* video_track = static_cast<webrtc::VideoTrackInterface*>(track);
            auto sink = std::make_unique<VideoSink>(this->window, consumer_id);
            video_track->AddOrUpdateSink(sink.get(), webrtc::VideoSinkWants {});
            this->sinks[consumer_id] = std::move(sink);
        }
    }
    this->consumer_clients[consumer_id] = source_id;
    this->consumers[consumer_id] = std::move(consumer);
    this->sender(message);
    TAOYAO_LOG_INFO("消费远端媒体: %s - %s - %s", consumer_id.c_str(), kind.c_str(), source_id.c_str());
}

void taoyao::RoomClient::PauseConsumer(const std::string& consumer_id, bool pause) {
    const auto iterator = this->consumers.find(consumer_id);
    if (iterator == this->consumers.end() || iterator->second == nullptr) {
        return;
    }
    if (pause) {
        iterator->second->Pause();
    } else {
        iterator->second->Resume();
    }
}

void taoyao::RoomClient::CloseConsumer(const std::string& consumer_id) {
    const auto iterator = this->consumers.find(consumer_id);
    if (iterator == this->consumers.end()) {
        return;
    }
    TAOYAO_LOG_INFO("消费者关闭: %s", consumer_id.c_str());
    if (this->window != nullptr) {
        this->window->RemoveSource(consumer_id);
    }
    if (iterator->second != nullptr) {
        iterator->second->Close();
    }
    this->sinks.erase(consumer_id);
    this->consumers.erase(iterator);
    this->consumer_clients.erase(consumer_id);
}

void taoyao::RoomClient::CloseRemoteSource(const std::string& client_id) {
    std::vector<std::string> keys;
    for (const auto& value : this->consumer_clients) {
        if (value.second == client_id) {
            keys.push_back(value.first);
        }
    }
    for (const auto& consumer_id : keys) {
        TAOYAO_LOG_INFO("关闭远端终端媒体: %s - %s", client_id.c_str(), consumer_id.c_str());
        this->CloseConsumer(consumer_id);
    }
}

void taoyao::RoomClient::PauseProducer(const std::string& producer_id, bool pause) {
    const auto iterator = this->producers.find(producer_id);
    if (iterator == this->producers.end() || iterator->second == nullptr) {
        return;
    }
    if (pause) {
        iterator->second->Pause();
    } else {
        iterator->second->Resume();
    }
}

void taoyao::RoomClient::CloseProducer(const std::string& producer_id) {
    const auto iterator = this->producers.find(producer_id);
    if (iterator == this->producers.end()) {
        return;
    }
    TAOYAO_LOG_INFO("生产者关闭: %s", producer_id.c_str());
    if (iterator->second != nullptr) {
        iterator->second->Close();
    }
    this->producers.erase(iterator);
}

void taoyao::RoomClient::OnTransportClosed(const std::string& transport_id) {
    const bool recv_closed = transport_id.empty() || transport_id == this->recv_transport_id;
    const bool send_closed = transport_id.empty() || transport_id == this->send_transport_id;
    if (recv_closed) {
        this->pending_consumes.clear();
        this->CloseAllConsumers();
        if (this->recv_transport != nullptr) {
            this->recv_transport->Close();
            this->recv_transport.reset();
        }
        this->recv_listener.reset();
        this->recv_transport_id.clear();
    }
    if (send_closed) {
        this->CloseAllProducers();
        if (this->send_transport != nullptr) {
            this->send_transport->Close();
            this->send_transport.reset();
        }
        this->send_listener.reset();
        this->send_transport_id.clear();
    }
    if (this->recv_transport == nullptr && this->send_transport == nullptr) {
        this->entered_flag.store(false);
    }
}

void taoyao::RoomClient::Close() {
    if (this->closed_flag.exchange(true)) {
        return;
    }
    this->engine = nullptr;
    this->window = nullptr;
    this->runner = nullptr;
    this->CloseAllConsumers();
    this->CloseAllProducers();
    if (this->recv_transport != nullptr) {
        this->recv_transport->Close();
        this->recv_transport.reset();
    }
    if (this->send_transport != nullptr) {
        this->send_transport->Close();
        this->send_transport.reset();
    }
    this->device.reset();
    this->recv_listener.reset();
    this->send_listener.reset();
    this->consumer_listener.reset();
    this->producer_listener.reset();
    this->pending_consumes.clear();
    this->send_transport_id.clear();
    this->recv_transport_id.clear();
    this->entered_flag.store(false);
    TAOYAO_LOG_INFO("会议房间关闭: %s", this->options.room_id.c_str());
}

void taoyao::RoomClient::Post(std::function<void()> task) {
    if (!task) {
        return;
    }
    if (this->runner != nullptr && !this->runner->IsCurrentThread()) {
        this->runner->Post(std::move(task));
    } else {
        task();
    }
}

bool taoyao::RoomClient::Request(const std::string& signal, nlohmann::json body, nlohmann::json* result) {
    if (!this->requester || this->closed()) {
        return false;
    }
    Message response;
    if (!this->requester(MakeMessage(signal, std::move(body)), &response)) {
        TAOYAO_LOG_WARN("房间信令请求超时: %s - %s", signal.c_str(), this->options.room_id.c_str());
        return false;
    }
    if (!response.IsSuccess()) {
        TAOYAO_LOG_WARN(
            "房间信令失败: %s - %s - %s - %s",
            signal.c_str(),
            response.code.c_str(),
            response.message.c_str(),
            this->options.room_id.c_str()
        );
        return false;
    }
    if (result != nullptr) {
        *result = response.body;
    }
    return true;
}

bool taoyao::RoomClient::CreateSendTransport() {
    const bool need_send = (this->local_audio != nullptr && this->options.audio_send) ||
                           (this->local_video != nullptr && this->options.video_send);
    if (!need_send) {
        return true;
    }
    if (this->device == nullptr || this->closed()) {
        return false;
    }
    // clang-format off
    nlohmann::json create = {
        {"roomId",    this->options.room_id},
        {"forceTcp",  false                },
        {"producing", true                 },
        {"consuming", false                },
    };
    // clang-format on
    nlohmann::json transport;
    if (!this->Request("media::transport::webrtc::create", std::move(create), &transport)) {
        return false;
    }
    const std::string transport_id = transport.value("transportId", transport.value("id", std::string()));
    if (transport_id.empty()) {
        TAOYAO_LOG_WARN("发送通道ID为空: %s", this->options.room_id.c_str());
        return false;
    }
    mediasoupclient::PeerConnection::Options options;
    options.factory = this->engine->factory();
    options.config = this->engine->BuildConfiguration(false);
    try {
        this->send_listener = std::make_unique<SendTransportListener>(this->weak_from_this());
        this->send_transport.reset(this->device->CreateSendTransport(
            this->send_listener.get(),
            transport_id,
            transport.value("iceParameters", nlohmann::json::object()),
            transport.value("iceCandidates", nlohmann::json::array()),
            transport.value("dtlsParameters", nlohmann::json::object()),
            transport.value("sctpParameters", nullptr),
            &options
        ));
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("创建发送通道异常: %s - %s", this->options.room_id.c_str(), e.what());
        return false;
    }
    if (this->send_transport == nullptr) {
        return false;
    }
    this->send_transport_id = transport_id;
    TAOYAO_LOG_INFO("发送通道创建成功: %s - %s", this->options.room_id.c_str(), transport_id.c_str());
    return true;
}

bool taoyao::RoomClient::CreateRecvTransport() {
    if (this->device == nullptr || this->closed()) {
        return false;
    }
    // clang-format off
    nlohmann::json create = {
        {"roomId",    this->options.room_id},
        {"forceTcp",  false                },
        {"producing", false                },
        {"consuming", true                 },
    };
    // clang-format on
    nlohmann::json transport;
    if (!this->Request("media::transport::webrtc::create", std::move(create), &transport)) {
        return false;
    }
    const std::string transport_id = transport.value("transportId", transport.value("id", std::string()));
    if (transport_id.empty()) {
        TAOYAO_LOG_WARN("接收通道ID为空: %s", this->options.room_id.c_str());
        return false;
    }
    mediasoupclient::PeerConnection::Options options;
    options.factory = this->engine->factory();
    options.config = this->engine->BuildConfiguration(false);
    try {
        this->recv_listener = std::make_unique<RecvTransportListener>(this->weak_from_this());
        this->recv_transport.reset(this->device->CreateRecvTransport(
            this->recv_listener.get(),
            transport_id,
            transport.value("iceParameters", nlohmann::json::object()),
            transport.value("iceCandidates", nlohmann::json::array()),
            transport.value("dtlsParameters", nlohmann::json::object()),
            transport.value("sctpParameters", nullptr),
            &options
        ));
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("创建接收通道异常: %s - %s", this->options.room_id.c_str(), e.what());
        return false;
    }
    if (this->recv_transport == nullptr) {
        return false;
    }
    this->recv_transport_id = transport_id;
    TAOYAO_LOG_INFO("接收通道创建成功: %s - %s", this->options.room_id.c_str(), transport_id.c_str());
    return true;
}

void taoyao::RoomClient::ProduceLocal() {
    if (this->send_transport == nullptr) {
        return;
    }
    if (this->producer_listener == nullptr) {
        this->producer_listener = std::make_unique<ProducerListener>(this->weak_from_this());
    }
    if (this->local_audio != nullptr && this->options.audio_send) {
        this->Produce(this->local_audio.get(), "audio");
    }
    if (this->local_video != nullptr && this->options.video_send) {
        this->Produce(this->local_video.get(), "video");
    }
}

void taoyao::RoomClient::Produce(webrtc::MediaStreamTrackInterface* track, const std::string& kind) {
    if (track == nullptr || this->device == nullptr || this->send_transport == nullptr) {
        return;
    }
    if (!this->device->CanProduce(kind)) {
        TAOYAO_LOG_WARN("不能生产媒体: %s - %s", this->options.room_id.c_str(), kind.c_str());
        return;
    }
    nlohmann::json codec_options;
    if (kind == "audio") {
        // clang-format off
        codec_options = {
            {"opusStereo", true},
            {"opusDtx",    true},
        };
        // clang-format on
    } else {
        // clang-format off
        codec_options = {
            {"videoGoogleStartBitrate", 1200},
            {"videoGoogleMinBitrate",   800 },
            {"videoGoogleMaxBitrate",   1600},
        };
        // clang-format on
    }
    try {
        mediasoupclient::Producer* producer = this->send_transport->Produce(
            this->producer_listener.get(), track, nullptr, &codec_options, nullptr, true
        );
        if (producer == nullptr) {
            TAOYAO_LOG_WARN("生产媒体失败: %s - %s", this->options.room_id.c_str(), kind.c_str());
            return;
        }
        const std::string producer_id = producer->GetId();
        this->producers[producer_id].reset(producer);
        TAOYAO_LOG_INFO("生产媒体成功: %s - %s - %s", this->options.room_id.c_str(), kind.c_str(), producer_id.c_str());
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("生产媒体异常: %s - %s - %s", this->options.room_id.c_str(), kind.c_str(), e.what());
    }
}

void taoyao::RoomClient::CloseAllConsumers() {
    for (auto& consumer : this->consumers) {
        if (consumer.second != nullptr) {
            if (this->window != nullptr) {
                this->window->RemoveSource(consumer.first);
            }
            consumer.second->Close();
        }
    }
    this->sinks.clear();
    this->consumers.clear();
    this->consumer_clients.clear();
}

void taoyao::RoomClient::CloseAllProducers() {
    for (auto& producer : this->producers) {
        if (producer.second != nullptr) {
            producer.second->Close();
        }
    }
    this->producers.clear();
}
