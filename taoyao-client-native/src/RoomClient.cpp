#include "taoyao/RoomClient.h"

#include <future>
#include <utility>

#include "api/media_stream_interface.h"

#include "taoyao/Log.h"

namespace taoyao {

class RoomClient::SendTransportListener : public mediasoupclient::SendTransport::Listener {
public:
    explicit SendTransportListener(std::weak_ptr<RoomClient> room) {
        this->room = std::move(room);
    }

    std::future<void> OnConnect(mediasoupclient::Transport* transport, const nlohmann::json& dtls_parameters) override {
        const auto client = this->room.lock();
        if (client != nullptr && transport != nullptr && !client->closed()) {
            nlohmann::json body = {
                {"roomId", client->options.room_id},
                {"transportId", transport->GetId()},
                {"dtlsParameters", dtls_parameters},
            };
            TAOYAO_LOG_INFO("发送通道连接：%s - %s", client->options.room_id.c_str(), transport->GetId().c_str());
            // 同步等待媒体服务处理，避免 DTLS 先于通道连接
            client->Request("media::transport::webrtc::connect", std::move(body), nullptr);
        }
        std::promise<void> promise;
        promise.set_value();
        return promise.get_future();
    }

    void OnConnectionStateChange(mediasoupclient::Transport* transport, const std::string& connection_state) override {
        TAOYAO_LOG_INFO("发送通道状态：%s", connection_state.c_str());
    }

    std::future<std::string> OnProduce(
        mediasoupclient::SendTransport* transport,
        const std::string& kind,
        nlohmann::json rtp_parameters,
        const nlohmann::json& app_data
    ) override {
        std::string producer_id;
        const auto client = this->room.lock();
        if (client != nullptr && transport != nullptr && !client->closed()) {
            nlohmann::json body = {
                {"kind", kind},
                {"roomId", client->options.room_id},
                {"transportId", transport->GetId()},
                {"rtpParameters", std::move(rtp_parameters)},
            };
            nlohmann::json response;
            if (client->Request("media::produce", std::move(body), &response)) {
                producer_id = response.value("producerId", std::string());
            }
            TAOYAO_LOG_INFO(
                "生产媒体：%s - %s - %s - %s",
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
private:
    std::weak_ptr<RoomClient> room;
};

class RoomClient::RecvTransportListener : public mediasoupclient::RecvTransport::Listener {
public:
    explicit RecvTransportListener(std::weak_ptr<RoomClient> room) {
        this->room = std::move(room);
    }

    std::future<void> OnConnect(mediasoupclient::Transport* transport, const nlohmann::json& dtls_parameters) override {
        const auto client = this->room.lock();
        if (client != nullptr && transport != nullptr && !client->closed()) {
            nlohmann::json body = {
                {"roomId", client->options.room_id},
                {"transportId", transport->GetId()},
                {"dtlsParameters", dtls_parameters},
            };
            TAOYAO_LOG_INFO("接收通道连接：%s - %s", client->options.room_id.c_str(), transport->GetId().c_str());
            // 同步等待媒体服务处理，避免 DTLS 先于通道连接
            client->Request("media::transport::webrtc::connect", std::move(body), nullptr);
        }
        std::promise<void> promise;
        promise.set_value();
        return promise.get_future();
    }

    void OnConnectionStateChange(mediasoupclient::Transport* transport, const std::string& connection_state) override {
        TAOYAO_LOG_INFO("接收通道状态：%s", connection_state.c_str());
    }
private:
    std::weak_ptr<RoomClient> room;
};

class RoomClient::ProducerListener : public mediasoupclient::Producer::Listener {
public:
    explicit ProducerListener(std::weak_ptr<RoomClient> room) {
        this->room = std::move(room);
    }

    void OnTransportClose(mediasoupclient::Producer* producer) override {
        if (producer == nullptr) {
            return;
        }
        const std::string producer_id = producer->GetId();
        const auto client = this->room.lock();
        if (client == nullptr) {
            return;
        }
        std::weak_ptr<RoomClient> weak = this->room;
        client->Post([weak, producer_id]() {
            const auto strong = weak.lock();
            if (strong) {
                TAOYAO_LOG_WARN("生产者通道关闭：%s", producer_id.c_str());
                strong->CloseProducer(producer_id);
            }
        });
    }
private:
    std::weak_ptr<RoomClient> room;
};

class RoomClient::ConsumerListener : public mediasoupclient::Consumer::Listener {
public:
    ConsumerListener(std::weak_ptr<RoomClient> room, std::string consumer_id) {
        this->room = std::move(room);
        this->consumer_id = std::move(consumer_id);
    }

    void OnTransportClose(mediasoupclient::Consumer* consumer) override {
        const auto client = this->room.lock();
        if (client == nullptr) {
            return;
        }
        std::weak_ptr<RoomClient> weak = this->room;
        const std::string id = this->consumer_id;
        client->Post([weak, id]() {
            const auto strong = weak.lock();
            if (strong) {
                TAOYAO_LOG_WARN("消费者通道关闭：%s", id.c_str());
                strong->CloseConsumer(id);
            }
        });
    }
private:
    std::weak_ptr<RoomClient> room;
    std::string consumer_id;
};

RoomClient::RoomClient(
    Options value,
    MediaEngine* media_engine,
    VideoWindow* video_window,
    TaskRunner* task_runner,
    Sender message_sender,
    Requester message_requester
) {
    this->options = std::move(value);
    this->engine = media_engine;
    this->window = video_window;
    this->runner = task_runner;
    this->sender = std::move(message_sender);
    this->requester = std::move(message_requester);
}

RoomClient::~RoomClient() {
    this->Close();
}

void RoomClient::SetLocalTracks(
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio, webrtc::scoped_refptr<webrtc::VideoTrackInterface> video
) {
    this->local_audio = std::move(audio);
    this->local_video = std::move(video);
}

void RoomClient::Post(std::function<void()> task) {
    if (!task) {
        return;
    }
    if (this->runner != nullptr && !this->runner->IsCurrentThread()) {
        this->runner->Post(std::move(task));
    } else {
        task();
    }
}

bool RoomClient::Request(const std::string& signal, nlohmann::json body, nlohmann::json* result) {
    if (!this->requester) {
        return false;
    }
    Message response;
    if (!this->requester(MakeMessage(signal, std::move(body)), &response)) {
        TAOYAO_LOG_WARN("房间信令请求超时：%s - %s", signal.c_str(), this->options.room_id.c_str());
        return false;
    }
    if (!response.IsSuccess()) {
        TAOYAO_LOG_WARN(
            "房间信令失败：%s - %s - %s - %s",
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

std::string RoomClient::BuildSourceClient(const nlohmann::json& body) const {
    std::string source = body.value("sourceId", std::string());
    if (source.empty()) {
        source = body.value("clientId", std::string());
    }
    if (source.empty()) {
        source = this->options.client_id;
    }
    return source;
}

std::string RoomClient::BuildSourceId(const nlohmann::json& body) const {
    // 加房间前缀：多个房间、以及监控会话共用同一个VideoWindow，必须做命名空间隔离
    return "room:" + this->options.room_id + ":" + this->BuildSourceClient(body);
}

bool RoomClient::Enter() {
    if (this->closed_flag.load()) {
        return false;
    }
    if (this->entered_flag.load()) {
        return true;
    }
    if (this->entering.exchange(true)) {
        return false;
    }
    struct Guard {
        std::atomic<bool>* flag;
        ~Guard() {
            flag->store(false);
        }
    } guard {&this->entering};
    (void) guard;

    if (this->engine == nullptr || this->engine->factory() == nullptr) {
        TAOYAO_LOG_WARN("没有加载WebRTC，无法进入房间：%s", this->options.room_id.c_str());
        return false;
    }
    nlohmann::json capabilities;
    if (!this->Request("media::router::rtp::capabilities", nlohmann::json {{"roomId", this->options.room_id}}, &capabilities)) {
        return false;
    }
    const nlohmann::json router_rtp_capabilities = capabilities.value("rtpCapabilities", nlohmann::json::object());
    if (!router_rtp_capabilities.is_object() || router_rtp_capabilities.empty()) {
        TAOYAO_LOG_WARN("房间路由能力为空：%s", this->options.room_id.c_str());
        return false;
    }
    mediasoupclient::PeerConnection::Options options;
    options.factory = this->engine->factory();
    options.config = this->engine->BuildConfiguration(false);
    try {
        this->device = std::make_unique<mediasoupclient::Device>();
        this->device->Load(router_rtp_capabilities, &options, false);
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("加载路由能力异常：%s - %s", this->options.room_id.c_str(), e.what());
        this->device.reset();
        return false;
    }
    nlohmann::json enter = {
        {"roomId", this->options.room_id},
        {"password", this->options.password},
        {"rtpCapabilities", this->device->GetRtpCapabilities()},
    };
    if (!this->Request("room::enter", std::move(enter), nullptr)) {
        this->device.reset();
        return false;
    }
    const bool need_send = (this->local_audio != nullptr && this->options.audio_send) ||
                           (this->local_video != nullptr && this->options.video_send);
    if (need_send && !this->CreateSendTransport()) {
        // 发送通道失败不影响接收远端媒体
        TAOYAO_LOG_WARN("创建发送通道失败：%s", this->options.room_id.c_str());
    } else if (need_send) {
        this->ProduceLocal();
    }
    if (!this->CreateRecvTransport()) {
        TAOYAO_LOG_WARN("创建接收通道失败：%s", this->options.room_id.c_str());
        this->CloseAllProducers();
        if (this->send_transport != nullptr) {
            this->send_transport->Close();
            this->send_transport.reset();
        }
        this->send_listener.reset();
        this->send_transport_id.clear();
        this->device.reset();
        return false;
    }
    this->entered_flag.store(true);
    TAOYAO_LOG_INFO("进入房间成功：%s", this->options.room_id.c_str());
    this->FlushConsumes();
    return true;
}

bool RoomClient::CreateSendTransport() {
    if (this->device == nullptr) {
        return false;
    }
    nlohmann::json create = {
        {"roomId", this->options.room_id},
        {"forceTcp", false},
        {"producing", true},
        {"consuming", false},
    };
    nlohmann::json transport;
    if (!this->Request("media::transport::webrtc::create", std::move(create), &transport)) {
        return false;
    }
    const std::string transport_id = transport.value("transportId", transport.value("id", std::string()));
    if (transport_id.empty()) {
        TAOYAO_LOG_WARN("发送通道ID为空：%s", this->options.room_id.c_str());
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
            transport.value("sctpParameters", nlohmann::json::object()),
            &options
        ));
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("创建发送通道失败：%s - %s", this->options.room_id.c_str(), e.what());
        return false;
    }
    if (this->send_transport == nullptr) {
        return false;
    }
    this->send_transport_id = transport_id;
    TAOYAO_LOG_INFO("发送通道创建成功：%s - %s", this->options.room_id.c_str(), transport_id.c_str());
    return true;
}

bool RoomClient::CreateRecvTransport() {
    if (this->device == nullptr) {
        return false;
    }
    nlohmann::json create = {
        {"roomId", this->options.room_id},
        {"forceTcp", false},
        {"producing", false},
        {"consuming", true},
    };
    nlohmann::json transport;
    if (!this->Request("media::transport::webrtc::create", std::move(create), &transport)) {
        return false;
    }
    const std::string transport_id = transport.value("transportId", transport.value("id", std::string()));
    if (transport_id.empty()) {
        TAOYAO_LOG_WARN("接收通道ID为空：%s", this->options.room_id.c_str());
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
            transport.value("sctpParameters", nlohmann::json::object()),
            &options
        ));
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("创建接收通道失败：%s - %s", this->options.room_id.c_str(), e.what());
        return false;
    }
    if (this->recv_transport == nullptr) {
        return false;
    }
    this->recv_transport_id = transport_id;
    TAOYAO_LOG_INFO("接收通道创建成功：%s - %s", this->options.room_id.c_str(), transport_id.c_str());
    return true;
}

void RoomClient::ProduceLocal() {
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

void RoomClient::Produce(webrtc::MediaStreamTrackInterface* track, const std::string& kind) {
    if (track == nullptr || this->send_transport == nullptr || this->device == nullptr) {
        return;
    }
    if (!this->device->CanProduce(kind)) {
        TAOYAO_LOG_WARN("不能生产媒体：%s - %s", this->options.room_id.c_str(), kind.c_str());
        return;
    }
    nlohmann::json codec_options;
    if (kind == "audio") {
        codec_options = {
            {"opusStereo", true},
            {"opusDtx", true},
        };
    } else {
        codec_options = {
            {"videoGoogleStartBitrate", 1200},
            {"videoGoogleMinBitrate", 800},
            {"videoGoogleMaxBitrate", 1600},
        };
    }
    try {
        mediasoupclient::Producer* producer = this->send_transport->Produce(
            this->producer_listener.get(), track, nullptr, &codec_options, nullptr, true
        );
        if (producer == nullptr) {
            TAOYAO_LOG_WARN("生产媒体失败：%s - %s", this->options.room_id.c_str(), kind.c_str());
            return;
        }
        const std::string producer_id = producer->GetId();
        this->producers[producer_id].reset(producer);
        TAOYAO_LOG_INFO("生产媒体成功：%s - %s - %s", this->options.room_id.c_str(), kind.c_str(), producer_id.c_str());
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("生产媒体异常：%s - %s - %s", this->options.room_id.c_str(), kind.c_str(), e.what());
    }
}

void RoomClient::Consume(const Message& message) {
    const nlohmann::json body = message.body.is_object() ? message.body : nlohmann::json::object();
    const std::string consumer_id = body.value("consumerId", std::string());
    const std::string producer_id = body.value("producerId", std::string());
    const std::string kind = body.value("kind", std::string());
    if (consumer_id.empty() || producer_id.empty() || kind.empty()) {
        TAOYAO_LOG_WARN("消费媒体参数错误：%s", body.dump().c_str());
        return;
    }
    if (this->recv_transport == nullptr) {
        if (this->pending_consumes.size() < 64) {
            this->pending_consumes.push_back(message);
            TAOYAO_LOG_INFO("接收通道未就绪暂存消费消息：%s", consumer_id.c_str());
        }
        return;
    }
    if (this->consumers.find(consumer_id) != this->consumers.end()) {
        TAOYAO_LOG_DEBUG("消费者已经存在：%s", consumer_id.c_str());
        return;
    }
    nlohmann::json rtp_parameters = body.value("rtpParameters", nlohmann::json::object());
    std::string source_client = this->BuildSourceClient(body);
    std::string source_id = this->BuildSourceId(body);
    // 同一客户端可能有多路视频（摄像头 + 屏幕共享），用 producerId 再区分一次
    for (const auto& item : this->consumer_sources) {
        if (item.second == source_id) {
            source_id += "#" + producer_id;
            break;
        }
    }
    auto listener = std::make_unique<ConsumerListener>(this->weak_from_this(), consumer_id);
    std::unique_ptr<mediasoupclient::Consumer> consumer;
    try {
        consumer.reset(this->recv_transport->Consume(listener.get(), consumer_id, producer_id, kind, &rtp_parameters));
    } catch (const std::exception& e) {
        TAOYAO_LOG_ERROR("创建消费者失败：%s - %s", consumer_id.c_str(), e.what());
        return;
    }
    if (consumer == nullptr) {
        TAOYAO_LOG_WARN("创建消费者失败：%s", consumer_id.c_str());
        return;
    }
    if (body.value("producerPaused", false)) {
        consumer->Pause();
    }
    if (kind == "video" && this->window != nullptr) {
        auto* track = consumer->GetTrack();
        if (track != nullptr) {
            auto* video_track = static_cast<webrtc::VideoTrackInterface*>(track);
            auto sink = std::make_unique<VideoSink>(this->window, source_id);
            video_track->AddOrUpdateSink(sink.get(), webrtc::VideoSinkWants {});
            this->sinks[consumer_id] = std::move(sink);
        }
    }
    this->consumer_sources[consumer_id] = source_id;
    this->consumer_clients[consumer_id] = source_client;
    this->consumer_listeners[consumer_id] = std::move(listener);
    this->consumers[consumer_id] = std::move(consumer);
    // 通知信令服务消费通道就绪（服务端据此向媒体服务确认）
    this->sender(message);
    TAOYAO_LOG_INFO("消费远端媒体：%s - %s - %s", consumer_id.c_str(), kind.c_str(), source_id.c_str());
}

void RoomClient::FlushConsumes() {
    if (this->pending_consumes.empty()) {
        return;
    }
    const auto pending = std::move(this->pending_consumes);
    this->pending_consumes.clear();
    for (const auto& message : pending) {
        this->Consume(message);
    }
}

void RoomClient::PauseConsumer(const std::string& consumer_id, bool pause) {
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

void RoomClient::CloseConsumer(const std::string& consumer_id) {
    const auto iterator = this->consumers.find(consumer_id);
    if (iterator == this->consumers.end()) {
        return;
    }
    if (iterator->second != nullptr) {
        iterator->second->Close();
    }
    this->consumers.erase(iterator);
    const auto source = this->consumer_sources.find(consumer_id);
    if (source != this->consumer_sources.end()) {
        if (this->window != nullptr) {
            this->window->RemoveSource(source->second);
        }
        this->consumer_sources.erase(source);
    }
    this->consumer_clients.erase(consumer_id);
    this->sinks.erase(consumer_id);
    this->consumer_listeners.erase(consumer_id);
}

void RoomClient::CloseRemoteSource(const std::string& client_id) {
    if (client_id.empty()) {
        return;
    }
    std::vector<std::string> targets;
    for (const auto& item : this->consumer_clients) {
        if (item.second == client_id) {
            targets.push_back(item.first);
        }
    }
    for (const auto& consumer_id : targets) {
        TAOYAO_LOG_INFO("关闭远端终端媒体：%s - %s", client_id.c_str(), consumer_id.c_str());
        this->CloseConsumer(consumer_id);
    }
}

void RoomClient::CloseProducer(const std::string& producer_id) {
    const auto iterator = this->producers.find(producer_id);
    if (iterator == this->producers.end()) {
        return;
    }
    if (iterator->second != nullptr) {
        iterator->second->Close();
    }
    this->producers.erase(iterator);
}

void RoomClient::PauseProducer(const std::string& producer_id, bool pause) {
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

void RoomClient::CloseAllConsumers() {
    for (auto& item : this->consumers) {
        if (item.second != nullptr) {
            item.second->Close();
        }
    }
    this->consumers.clear();
    this->consumer_listeners.clear();
    if (this->window != nullptr) {
        for (const auto& item : this->consumer_sources) {
            this->window->RemoveSource(item.second);
        }
    }
    this->sinks.clear();
    this->consumer_sources.clear();
    this->consumer_clients.clear();
}

void RoomClient::CloseAllProducers() {
    for (auto& item : this->producers) {
        if (item.second != nullptr) {
            item.second->Close();
        }
    }
    this->producers.clear();
}

void RoomClient::OnTransportClosed(const std::string& transport_id) {
    const bool recv_closed = transport_id.empty() || transport_id == this->recv_transport_id;
    const bool send_closed = transport_id.empty() || transport_id == this->send_transport_id;
    if (recv_closed) {
        this->CloseAllConsumers();
        this->pending_consumes.clear();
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
    TAOYAO_LOG_WARN(
        "房间通道关闭：%s - %s", this->options.room_id.c_str(), transport_id.empty() ? "全部" : transport_id.c_str()
    );
}

void RoomClient::Close() {
    if (this->closed_flag.exchange(true)) {
        return;
    }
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
    this->recv_listener.reset();
    this->send_listener.reset();
    this->producer_listener.reset();
    this->device.reset();
    this->pending_consumes.clear();
    this->send_transport_id.clear();
    this->recv_transport_id.clear();
    this->entered_flag.store(false);
    TAOYAO_LOG_INFO("会议房间关闭：%s", this->options.room_id.c_str());
}

} // namespace taoyao
