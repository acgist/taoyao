#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "api/media_stream_interface.h"
#include "api/scoped_refptr.h"

#include "Consumer.hpp"
#include "Device.hpp"
#include "Producer.hpp"
#include "Transport.hpp"

#include "taoyao/MediaEngine.h"
#include "taoyao/Message.h"
#include "taoyao/TaskRunner.h"
#include "taoyao/VideoWindow.h"

namespace taoyao {

/**
 * 会议房间（被动）
 *
 * 终端收到信令服务的 room::invite 后才会进入房间（创建 Mediasoup Device、
 * 建立收发通道、生产本地媒体、消费远端媒体）。终端不会主动创建房间。
 */
class RoomClient : public std::enable_shared_from_this<RoomClient> {
public:
    struct Options {
        std::string room_id;
        std::string password;
        std::string client_id;
        std::string name;
        bool audio_send = true;
        bool video_send = true;
    };

    using Sender = std::function<void(const Message&)>;
    using Requester = std::function<bool(const Message&, Message*)>;

    RoomClient(Options value, MediaEngine* engine, VideoWindow* window, TaskRunner* runner, Sender sender, Requester requester);
    ~RoomClient();

    void SetLocalTracks(
        webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio, webrtc::scoped_refptr<webrtc::VideoTrackInterface> video
    );

    bool entered() const {
        return this->entered_flag.load();
    }

    bool closed() const {
        return this->closed_flag.load();
    }

    std::string password() const {
        return this->options.password;
    }

    bool Enter();
    void Consume(const Message& message);
    void PauseConsumer(const std::string& consumer_id, bool pause);
    void CloseConsumer(const std::string& consumer_id);
    void CloseRemoteSource(const std::string& client_id);
    void PauseProducer(const std::string& producer_id, bool pause);
    void CloseProducer(const std::string& producer_id);
    void OnTransportClosed(const std::string& transport_id);
    void Close();
    void Post(std::function<void()> task);
private:
    class SendTransportListener;
    class RecvTransportListener;
    class ProducerListener;
    class ConsumerListener;

    bool Request(const std::string& signal, nlohmann::json body, nlohmann::json* result);
    bool CreateSendTransport();
    bool CreateRecvTransport();
    void ProduceLocal();
    void Produce(webrtc::MediaStreamTrackInterface* track, const std::string& kind);
    std::string BuildSourceId(const nlohmann::json& body) const;
    std::string BuildSourceClient(const nlohmann::json& body) const;
    void FlushConsumes();
    void CloseAllConsumers();
    void CloseAllProducers();

    Options options;
    Sender sender;
    Requester requester;

    MediaEngine* engine = nullptr;
    VideoWindow* window = nullptr;
    TaskRunner* runner = nullptr;

    webrtc::scoped_refptr<webrtc::AudioTrackInterface> local_audio;
    webrtc::scoped_refptr<webrtc::VideoTrackInterface> local_video;

    std::unique_ptr<mediasoupclient::Device> device;
    std::unique_ptr<mediasoupclient::SendTransport> send_transport;
    std::unique_ptr<mediasoupclient::RecvTransport> recv_transport;
    std::unique_ptr<SendTransportListener> send_listener;
    std::unique_ptr<RecvTransportListener> recv_listener;
    std::unique_ptr<ProducerListener> producer_listener;

    std::string send_transport_id;
    std::string recv_transport_id;

    std::map<std::string, std::unique_ptr<mediasoupclient::Producer>> producers;
    std::map<std::string, std::unique_ptr<mediasoupclient::Consumer>> consumers;
    std::map<std::string, std::unique_ptr<ConsumerListener>> consumer_listeners;
    std::map<std::string, std::unique_ptr<VideoSink>> sinks;
    std::map<std::string, std::string> consumer_sources;
    std::map<std::string, std::string> consumer_clients;

    std::vector<Message> pending_consumes;

    std::atomic<bool> entered_flag {false};
    std::atomic<bool> entering {false};
    std::atomic<bool> closed_flag {false};
};

} // namespace taoyao
