#include "taoyao/TaoyaoClient.h"

#include <chrono>
#include <exception>
#include <thread>
#include <utility>
#include <vector>

#include "mediasoupclient.hpp"

#include "taoyao/Log.h"
#include "taoyao/MediaEngine.h"
#include "taoyao/RoomClient.h"
#include "taoyao/SessionClient.h"

namespace taoyao {

TaoyaoClient::TaoyaoClient(AppConfig value) {
    this->config = std::move(value);
}

TaoyaoClient::~TaoyaoClient() {
    this->Stop();
}

bool TaoyaoClient::Run() {
    std::string error;
    if (!MediaEngine::Instance().Init(this->config.webrtc.ice_servers)) {
        return false;
    }
    mediasoupclient::Initialize();
    this->window.Open(this->config.client.name, this->config.client.width, this->config.client.height);
    this->local_media.Start(
        &MediaEngine::Instance(),
        this->config.media.audio,
        this->config.media.video,
        this->config.media.device,
        this->config.media.width,
        this->config.media.height,
        this->config.media.fps
    );
    this->runner.Start("taoyao-media");
    this->channel = std::make_unique<SignalChannel>(this->config.signal, [this](const Message& message) {
        this->OnSignal(message);
    });
    this->channel->SetOpenHandler([this]() {
        this->OnChannelOpen();
    });
    this->channel->SetCloseHandler([this]() {
        this->OnChannelClose();
    });
    this->channel->SetHeartbeatProvider([this]() {
        return this->HeartbeatBody();
    });
    this->running.store(true);
    TAOYAO_LOG_INFO("桃夭原生终端启动: %s - %s", this->config.client.client_id.c_str(), this->config.client.name.c_str());
    this->channel->Start();

    while (this->running.load()) {
        if (this->window.opened() && !this->window.Render()) {
            TAOYAO_LOG_INFO("视频窗口关闭，退出");
            this->running.store(false);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    this->Stop();
    return 0;
}

void TaoyaoClient::Stop() {
    if (this->stopped.exchange(true)) {
        return;
    }
    this->running.store(false);
    if (this->channel != nullptr) {
        this->channel->Stop();
    }
    if (this->runner.running()) {
        this->runner.Post([this]() {
            this->CloseAllMedia();
        });
        this->runner.Stop();
    }
    this->CloseAllMedia();
    this->local_media.Stop();
    this->window.Close();
    MediaEngine::Instance().Shutdown();
    TAOYAO_LOG_INFO("桃夭原生终端停止");
}

void TaoyaoClient::OnChannelOpen() {
    this->Register();
}

void TaoyaoClient::OnChannelClose() {
    this->registered.store(false);
    this->runner.Post([this]() {
        this->CloseAllMedia();
    });
}

void TaoyaoClient::Register() {
    if (this->channel == nullptr) {
        return;
    }
    nlohmann::json body = {
        {"username", this->config.client.username},
        {"password", this->config.client.password},
        {"name", this->config.client.name},
        {"clientId", this->config.client.client_id},
        {"clientType", this->config.client.client_type},
        {"version", this->config.client.version},
        {"clientRecording", false},
        {"serverRecording", false},
    };
    Message response;
    if (!this->channel->Request(
            MakeMessage("client::register", std::move(body)), &response, this->config.signal.request_timeout_ms
        )) {
        TAOYAO_LOG_ERROR("终端注册超时：%s", this->config.client.client_id.c_str());
        return;
    }
    if (!response.IsSuccess()) {
        TAOYAO_LOG_ERROR("终端注册失败：%s - %s", response.code.c_str(), response.message.c_str());
        return;
    }
    this->registered.store(true);
    TAOYAO_LOG_INFO("终端注册成功：%s", this->config.client.client_id.c_str());
}

nlohmann::json TaoyaoClient::HeartbeatBody() const {
    return nlohmann::json {
        {"clientRecording", false},
        {"serverRecording", false},
    };
}

void TaoyaoClient::Send(const Message& message) {
    if (this->channel == nullptr) {
        return;
    }
    this->channel->Send(message);
}

bool TaoyaoClient::Request(const Message& message, Message* response) {
    if (this->channel == nullptr) {
        return false;
    }
    return this->channel->Request(message, response, this->config.signal.request_timeout_ms);
}

void TaoyaoClient::OnSignal(const Message& message) {
    // 所有信令在媒体线程串行处理，避免与 libwebrtc / libmediasoupclient 竞争
    Message copy = message;
    this->runner.Post([this, copy]() {
        this->HandleSignal(copy);
    });
}

void TaoyaoClient::HandleSignal(const Message& message) {
    const std::string& signal = message.header.signal;
    TAOYAO_LOG_DEBUG("收到信令：%s", signal.c_str());
    if (signal == "client::config") {
        this->HandleConfig(message);
    } else if (signal == "session::call") {
        this->HandleSessionCall(message);
    } else if (signal == "session::exchange") {
        this->HandleSessionExchange(message);
    } else if (signal == "session::close") {
        this->HandleSessionClose(message);
    } else if (signal == "session::pause") {
        this->HandleSessionPause(message, true);
    } else if (signal == "session::resume") {
        this->HandleSessionPause(message, false);
    } else if (signal == "media::consume") {
        this->HandleMediaConsume(message);
    } else if (signal == "media::consumer::close") {
        this->HandleMediaConsumerState(message, 0);
    } else if (signal == "media::consumer::pause") {
        this->HandleMediaConsumerState(message, 1);
    } else if (signal == "media::consumer::resume") {
        this->HandleMediaConsumerState(message, 2);
    } else if (signal == "media::producer::close") {
        this->HandleMediaProducerState(message, 0);
    } else if (signal == "media::producer::pause") {
        this->HandleMediaProducerState(message, 1);
    } else if (signal == "media::producer::resume") {
        this->HandleMediaProducerState(message, 2);
    } else if (signal == "media::transport::close") {
        const std::string room_id = message.body.value("roomId", std::string());
        const auto iterator = this->rooms.find(room_id);
        if (iterator != this->rooms.end()) {
            iterator->second->OnTransportClosed();
        }
    } else if (signal == "room::invite") {
        this->HandleRoomInvite(message);
    } else if (signal == "room::close" || signal == "room::expel") {
        this->HandleRoomClose(message.body.value("roomId", std::string()), signal);
    } else if (signal == "room::leave") {
        if (message.body.value("clientId", std::string()) == this->config.client.client_id) {
            this->HandleRoomClose(message.body.value("roomId", std::string()), signal);
        }
    } else {
        TAOYAO_LOG_DEBUG("未处理信令：%s", signal.c_str());
    }
}

void TaoyaoClient::HandleConfig(const Message& message) {
    if (message.body.contains("webrtc") && message.body["webrtc"].is_object()) {
        MediaEngine::Instance().SetWebrtcConfig(message.body["webrtc"]);
    }
    if (message.body.contains("media") && message.body["media"].is_object()) {
        TAOYAO_LOG_INFO("终端媒体配置：%s", message.body["media"].dump().c_str());
    }
}

void TaoyaoClient::HandleSessionCall(const Message& message) {
    const nlohmann::json body = message.body.is_object() ? message.body : nlohmann::json::object();
    const std::string session_id = body.value("sessionId", std::string());
    if (session_id.empty()) {
        TAOYAO_LOG_WARN("会话信令缺少会话ID：%s", body.dump().c_str());
        return;
    }
    if (this->sessions.find(session_id) != this->sessions.end()) {
        TAOYAO_LOG_DEBUG("会话已经存在：%s", session_id.c_str());
        return;
    }
    SessionClient::Options options;
    options.session_id = session_id;
    options.name = body.value("name", std::string());
    options.peer_client_id = body.value("clientId", std::string());
    options.audio = body.value("audio", this->config.media.audio);
    options.video = body.value("video", this->config.media.video);

    auto session = std::make_shared<SessionClient>(
        options,
        &MediaEngine::Instance(),
        &this->window,
        &this->runner,
        [this](const Message& exchange) {
            this->Send(exchange);
        }
    );
    // 发送本地媒体（对端媒体由 OnTrack 接收）
    session->SetLocalTracks(
        options.audio ? this->local_media.audio_track() : webrtc::scoped_refptr<webrtc::AudioTrackInterface>(),
        options.video ? this->local_media.video_track() : webrtc::scoped_refptr<webrtc::VideoTrackInterface>()
    );
    this->sessions[session_id] = session;
    session->Start();
    TAOYAO_LOG_INFO("接受监控会话：%s - %s", session_id.c_str(), options.name.c_str());
}

void TaoyaoClient::HandleSessionExchange(const Message& message) {
    const std::string session_id = message.body.value("sessionId", std::string());
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        TAOYAO_LOG_WARN("会话交换信令找不到会话：%s", session_id.c_str());
        return;
    }
    iterator->second->Exchange(message);
}

void TaoyaoClient::HandleSessionClose(const Message& message) {
    this->CloseSession(message.body.value("sessionId", std::string()));
}

void TaoyaoClient::HandleSessionPause(const Message& message, bool pause) {
    const std::string session_id = message.body.value("sessionId", std::string());
    const std::string type = message.body.value("type", std::string());
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        return;
    }
    if (type == "audio") {
        iterator->second->SetRemoteAudioEnabled(!pause);
    } else if (type == "video") {
        iterator->second->SetRemoteVideoEnabled(!pause);
    } else {
        iterator->second->SetRemoteAudioEnabled(!pause);
        iterator->second->SetRemoteVideoEnabled(!pause);
    }
}

void TaoyaoClient::HandleMediaConsume(const Message& message) {
    const std::string room_id = message.body.value("roomId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_WARN("消费媒体找不到房间：%s", room_id.c_str());
        this->Send(message);
        return;
    }
    iterator->second->Consume(message);
}

void TaoyaoClient::HandleMediaConsumerState(const Message& message, int action) {
    const std::string room_id = message.body.value("roomId", std::string());
    const std::string consumer_id = message.body.value("consumerId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        return;
    }
    if (action == 0) {
        iterator->second->CloseConsumer(consumer_id);
    } else {
        iterator->second->PauseConsumer(consumer_id, action == 1);
    }
}

void TaoyaoClient::HandleMediaProducerState(const Message& message, int action) {
    const std::string room_id = message.body.value("roomId", std::string());
    const std::string producer_id = message.body.value("producerId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_WARN("生产者状态信令找不到房间：%s - %s", room_id.c_str(), producer_id.c_str());
        return;
    }
    if (action == 0) {
        iterator->second->CloseProducer(producer_id);
    } else {
        iterator->second->PauseProducer(producer_id, action == 1);
    }
}

void TaoyaoClient::HandleRoomInvite(const Message& message) {
    const nlohmann::json body = message.body.is_object() ? message.body : nlohmann::json::object();
    const std::string room_id = body.value("roomId", std::string());
    if (room_id.empty()) {
        TAOYAO_LOG_WARN("邀请信令缺少房间ID：%s", body.dump().c_str());
        return;
    }
    if (this->rooms.find(room_id) != this->rooms.end()) {
        TAOYAO_LOG_DEBUG("房间已经进入：%s", room_id.c_str());
        return;
    }
    RoomClient::Options options;
    options.room_id = room_id;
    options.password = body.value("password", std::string());
    options.client_id = this->config.client.client_id;
    options.name = this->config.client.name;
    options.audio_send = this->config.media.audio;
    options.video_send = this->config.media.video;

    auto room = std::make_shared<RoomClient>(
        options,
        &MediaEngine::Instance(),
        &this->window,
        &this->runner,
        [this](const Message& out) {
            this->Send(out);
        },
        [this](const Message& request, Message* response) {
            return this->Request(request, response);
        }
    );
    room->SetLocalTracks(this->local_media.audio_track(), this->local_media.video_track());
    this->rooms[room_id] = room;
    room->Enter();
    if (!room->entered()) {
        TAOYAO_LOG_ERROR("进入房间失败：%s", room_id.c_str());
    }
}

void TaoyaoClient::HandleRoomClose(const std::string& room_id, const std::string& reason) {
    if (room_id.empty()) {
        return;
    }
    TAOYAO_LOG_INFO("关闭房间：%s - %s", room_id.c_str(), reason.c_str());
    this->CloseRoom(room_id);
}

void TaoyaoClient::CloseSession(const std::string& session_id) {
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        return;
    }
    iterator->second->Close();
    this->sessions.erase(iterator);
}

void TaoyaoClient::CloseRoom(const std::string& room_id) {
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        return;
    }
    iterator->second->Close();
    this->rooms.erase(iterator);
}

void TaoyaoClient::CloseAllMedia() {
    if (!this->sessions.empty()) {
        std::vector<std::string> keys;
        keys.reserve(this->sessions.size());
        for (const auto& item : this->sessions) {
            keys.push_back(item.first);
        }
        for (const auto& key : keys) {
            this->CloseSession(key);
        }
    }
    if (!this->rooms.empty()) {
        std::vector<std::string> keys;
        keys.reserve(this->rooms.size());
        for (const auto& item : this->rooms) {
            keys.push_back(item.first);
        }
        for (const auto& key : keys) {
            this->CloseRoom(key);
        }
    }
}

} // namespace taoyao