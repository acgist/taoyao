#include "taoyao/TaoyaoClient.h"

#include <chrono>
#include <exception>
#include <future>
#include <thread>
#include <utility>
#include <vector>

#include "mediasoupclient.hpp"

#include "taoyao/Log.h"
#include "taoyao/MediaEngine.h"
#include "taoyao/RoomClient.h"
#include "taoyao/SessionClient.h"

taoyao::TaoyaoClient::TaoyaoClient(AppConfig config) {
    this->config = std::move(config);
}

taoyao::TaoyaoClient::~TaoyaoClient() {
    this->Stop();
}

bool taoyao::TaoyaoClient::Run() {
    mediasoupclient::Initialize();
    this->initialized.store(true);
    if (!MediaEngine::Instance().Init()) {
        this->Stop();
        return false;
    }
    if (!this->window.Open(this->config.client.name, this->config.client.width, this->config.client.height)) {
        this->Stop();
        return false;
    }
    const bool media_started = this->local_media.Start(
        &MediaEngine::Instance(),
        this->config.media.audio,
        this->config.media.video,
        this->config.media.device,
        this->config.media.width,
        this->config.media.height,
        this->config.media.fps
    );
    if (!media_started) {
        TAOYAO_LOG_WARN("本地媒体没有就绪");
    }
    this->runner.Start("taoyao-media");
    this->StartLocalPreview();
    this->signal_channel = std::make_unique<SignalChannel>(this->config.signal, [this](const Message& message) {
        this->OnSignal(message);
    });
    this->signal_channel->SetOpenHandler([this]() {
        this->OnChannelOpen();
    });
    this->signal_channel->SetCloseHandler([this]() {
        this->OnChannelClose();
    });
    this->signal_channel->SetHeartbeatProvider([this]() {
        return this->HeartbeatBody();
    });
    this->running.store(true);
    if (!this->signal_channel->Start()) {
        this->Stop();
        return false;
    }
    TAOYAO_LOG_INFO("桃夭原生终端启动: %s - %s", this->config.client.client_id.c_str(), this->config.client.name.c_str());
    while (this->running.load()) {
        if (this->window.opened() && !this->window.Render()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    this->Stop();
    return true;
}

void taoyao::TaoyaoClient::Stop() {
    if (this->stopped.exchange(true)) {
        return;
    }
    this->running.store(false);
    if (this->signal_channel != nullptr) {
        this->signal_channel->Stop();
    }
    if (this->runner.running()) {
        std::promise<void> promise;
        auto future = promise.get_future();
        this->runner.Post([this, &promise]() {
            try {
                this->CloseAllMedia();
            } catch (const std::exception& e) {
                TAOYAO_LOG_ERROR("关闭媒体异常: %s", e.what());
            } catch (...) {
                TAOYAO_LOG_ERROR("关闭媒体异常: 未知异常");
            }
            promise.set_value();
        });
        this->runner.Stop();
        future.wait();
    } else {
        this->CloseAllMedia();
    }
    this->StopLocalPreview();
    this->local_media.Stop();
    this->window.Close();
    MediaEngine::Instance().Shutdown();
    if (this->initialized.exchange(false)) {
        mediasoupclient::Cleanup();
    }
    TAOYAO_LOG_INFO("桃夭原生终端停止");
}

void taoyao::TaoyaoClient::OnChannelOpen() {
    this->Register();
}

void taoyao::TaoyaoClient::OnChannelClose() {
    this->registered.store(false);
    if (this->runner.running()) {
        this->runner.Post([this]() {
            this->CloseAllMedia();
        });
    }
}

bool taoyao::TaoyaoClient::Register() {
    if (this->signal_channel == nullptr) {
        return false;
    }
    // clang-format off
    nlohmann::json body = {
        {"username",        this->config.client.username   },
        {"password",        this->config.client.password   },
        {"name",            this->config.client.name       },
        {"version",         this->config.client.version    },
        {"clientId",        this->config.client.client_id  },
        {"clientType",      this->config.client.client_type},
        {"clientRecording", false                          },
        {"serverRecording", false                          },
    };
    // clang-format on
    Message response;
    // clang-format off
    if (!this->signal_channel->Request(
        MakeMessage("client::register", std::move(body)), &response, this->config.signal.request_timeout_ms
    )) {
        TAOYAO_LOG_WARN("终端注册超时: %s", this->config.client.client_id.c_str());
        return false;
    }
    // clang-format on
    if (!response.IsSuccess()) {
        TAOYAO_LOG_WARN("终端注册失败: %s - %s", response.code.c_str(), response.message.c_str());
        return false;
    }
    const int index = response.body["index"].get<int>();
    Message::set_client_index(index);
    this->registered.store(true);
    TAOYAO_LOG_INFO("终端注册成功: %d = %s", index, this->config.client.client_id.c_str());
    return true;
}

nlohmann::json taoyao::TaoyaoClient::HeartbeatBody() const {
    return nlohmann::json {
        {"clientRecording", false},
        {"serverRecording", false},
    };
}

void taoyao::TaoyaoClient::Send(const Message& message) {
    if (this->signal_channel == nullptr) {
        return;
    }
    this->signal_channel->Send(message);
}

bool taoyao::TaoyaoClient::Request(const Message& message, Message* response) {
    if (this->signal_channel == nullptr) {
        return false;
    }
    return this->signal_channel->Request(message, response, this->config.signal.request_timeout_ms);
}

void taoyao::TaoyaoClient::StartLocalPreview() {
    if (this->local_video_sink != nullptr) {
        return;
    }
    const auto track = this->local_media.video_track();
    if (track == nullptr) {
        return;
    }
    this->local_video_sink = std::make_unique<VideoSink>(&this->window, "local:" + this->config.client.client_id);
    track->AddOrUpdateSink(this->local_video_sink.get(), webrtc::VideoSinkWants {});
}

void taoyao::TaoyaoClient::StopLocalPreview() {
    if (this->local_video_sink == nullptr) {
        return;
    }
    const auto track = this->local_media.video_track();
    if (track != nullptr) {
        track->RemoveSink(this->local_video_sink.get());
    }
    this->local_video_sink.reset();
}

void taoyao::TaoyaoClient::CloseAllMedia() {
    if (!this->rooms.empty()) {
        std::vector<std::string> keys;
        keys.reserve(this->rooms.size());
        for (const auto& value : this->rooms) {
            keys.push_back(value.first);
        }
        for (const auto& key : keys) {
            this->CloseRoom(key);
        }
    }
    if (!this->sessions.empty()) {
        std::vector<std::string> keys;
        keys.reserve(this->sessions.size());
        for (const auto& value : this->sessions) {
            keys.push_back(value.first);
        }
        for (const auto& key : keys) {
            this->CloseSession(key);
        }
    }
}

void taoyao::TaoyaoClient::CloseRoom(const std::string& room_id) {
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        return;
    }
    iterator->second->Close();
    this->rooms.erase(iterator);
    TAOYAO_LOG_INFO("当前监控数量: %zu", this->sessions.size());
}

void taoyao::TaoyaoClient::CloseSession(const std::string& session_id) {
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        return;
    }
    iterator->second->Close();
    this->sessions.erase(iterator);
    TAOYAO_LOG_INFO("当前监控数量: %zu", this->sessions.size());
}

void taoyao::TaoyaoClient::OnSignal(const Message& message) {
    this->runner.Post([this, message]() {
        this->HandleSignal(std::move(message));
    });
}

void taoyao::TaoyaoClient::HandleSignal(const Message& message) {
    const std::string& signal = message.header.signal;
    if (signal.empty()) {
        return;
    }
    if (!message.body.is_object()) {
        return;
    }
    const auto& body = message.body;
    if (signal == "platform::error") {
        TAOYAO_LOG_WARN("平台错误：%s - %s", message.code.c_str(), message.message.c_str());
    } else if (signal == "client::config") {
        this->HandleConfig(body);
    } else if (signal == "session::call") {
        this->HandleSessionCall(body);
    } else if (signal == "session::exchange") {
        this->HandleSessionExchange(body);
    } else if (signal == "session::close") {
        this->HandleSessionClose(body);
    } else if (signal == "session::pause") {
        this->HandleSessionPause(body, Status::PAUSE);
    } else if (signal == "session::resume") {
        this->HandleSessionPause(body, Status::RESUME);
    } else if (signal == "media::consume") {
        this->HandleMediaConsume(body, message);
    } else if (signal == "media::consumer::close") {
        this->HandleMediaConsumerState(body, Status::CLOSE);
    } else if (signal == "media::consumer::pause") {
        this->HandleMediaConsumerState(body, Status::PAUSE);
    } else if (signal == "media::consumer::resume") {
        this->HandleMediaConsumerState(body, Status::RESUME);
    } else if (signal == "media::producer::close") {
        this->HandleMediaProducerState(body, Status::CLOSE);
    } else if (signal == "media::producer::pause") {
        this->HandleMediaProducerState(body, Status::PAUSE);
    } else if (signal == "media::producer::resume") {
        this->HandleMediaProducerState(body, Status::RESUME);
    } else if (signal == "media::transport::close") {
        this->HandleTransportClose(body);
    } else if (signal == "room::invite") {
        this->HandleRoomInvite(body);
    } else if (signal == "room::enter") {
        this->HandleRoomEnter(body);
    } else if (signal == "room::leave") {
        this->HandleRoomLeave(body);
    } else if (signal == "room::expel") {
        this->HandleRoomExpel(body);
    } else if (signal == "room::close") {
        this->HandleRoomClose(body);
    } else {
        TAOYAO_LOG_DEBUG("未处理信令：%s", signal.c_str());
    }
}

void taoyao::TaoyaoClient::HandleConfig(const nlohmann::json& body) {
    if (body.contains("webrtc") && body["webrtc"].is_object()) {
        MediaEngine::Instance().SetWebrtcConfig(body["webrtc"]);
    }
}

void taoyao::TaoyaoClient::HandleSessionCall(const nlohmann::json& body) {
    const std::string session_id = body.value("sessionId", std::string());
    if (session_id.empty()) {
        TAOYAO_LOG_WARN("会话信令缺少会话ID");
        return;
    }
    if (this->sessions.find(session_id) != this->sessions.end()) {
        TAOYAO_LOG_DEBUG("会话已经存在: %s", session_id.c_str());
        return;
    }
    SessionClient::Options options;
    // clang-format off
    options.session_id       = session_id;
    options.remote_client_id = body.value("clientId", std::string());
    options.name             = body.value("name",     std::string());
    options.audio            = body.value("audio",    this->config.media.audio);
    options.video            = body.value("video",    this->config.media.video);
    // clang-format on
    auto session = std::make_shared<SessionClient>(
        options,
        &MediaEngine::Instance(),
        &this->window,
        &this->runner,
        [this](const Message& exchange) {
            this->Send(exchange);
        },
        [this](const Message& request, Message* response) {
            return this->Request(request, response);
        }
    );
    session->SetLocalTracks(
        options.audio ? this->local_media.CreateAudioTrack() : webrtc::scoped_refptr<webrtc::AudioTrackInterface>(),
        options.video ? this->local_media.CreateVideoTrack() : webrtc::scoped_refptr<webrtc::VideoTrackInterface>()
    );
    this->sessions[session_id] = session;
    session->Start();
    TAOYAO_LOG_INFO("接受监控会话: %s - %s = %zu", session_id.c_str(), options.name.c_str(), this->sessions.size());
}

void taoyao::TaoyaoClient::HandleSessionExchange(const nlohmann::json& body) {
    const std::string session_id = body.value("sessionId", std::string());
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        TAOYAO_LOG_DEBUG("会话无效: %s", session_id.c_str());
        return;
    }
    iterator->second->Exchange(body);
}

void taoyao::TaoyaoClient::HandleSessionClose(const nlohmann::json& body) {
    const std::string session_id = body.value("sessionId", std::string());
    this->CloseSession(session_id);
}

void taoyao::TaoyaoClient::HandleSessionPause(const nlohmann::json& body, Status status) {
    const std::string session_id = body.value("sessionId", std::string());
    const std::string type = body.value("type", std::string());
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        TAOYAO_LOG_DEBUG("会话无效: %s", session_id.c_str());
        return;
    }
    iterator->second->Pause(type, status == Status::PAUSE);
}

void taoyao::TaoyaoClient::HandleMediaConsume(const nlohmann::json& body, const Message& message) {
    const std::string room_id = body.value("roomId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_WARN("房间无效: %s", room_id.c_str());
        return;
    }
    iterator->second->Consume(message);
}

void taoyao::TaoyaoClient::HandleMediaConsumerState(const nlohmann::json& body, Status status) {
    const std::string room_id = body.value("roomId", std::string());
    const std::string consumer_id = body.value("consumerId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_DEBUG("房间无效: %s - %s", room_id.c_str(), consumer_id.c_str());
        return;
    }
    if (status == Status::CLOSE) {
        iterator->second->CloseConsumer(consumer_id);
    } else {
        iterator->second->PauseConsumer(consumer_id, status == Status::PAUSE);
    }
}

void taoyao::TaoyaoClient::HandleMediaProducerState(const nlohmann::json& body, Status status) {
    const std::string room_id = body.value("roomId", std::string());
    const std::string producer_id = body.value("producerId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_DEBUG("房间无效: %s - %s", room_id.c_str(), producer_id.c_str());
        return;
    }
    if (status == Status::CLOSE) {
        iterator->second->CloseProducer(producer_id);
    } else {
        iterator->second->PauseProducer(producer_id, status == Status::PAUSE);
    }
}

void taoyao::TaoyaoClient::HandleTransportClose(const nlohmann::json& body) {
    const std::string room_id = body.value("roomId", std::string());
    const std::string transport_id = body.value("transportId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_DEBUG("房间无效: %s - %s", room_id.c_str(), transport_id.c_str());
        return;
    }
    iterator->second->OnTransportClosed(transport_id);
}

void taoyao::TaoyaoClient::HandleRoomInvite(const nlohmann::json& body) {
    const std::string room_id = body.value("roomId", std::string());
    if (room_id.empty()) {
        TAOYAO_LOG_WARN("邀请信令缺少房间ID");
        return;
    }
    const auto iterator = this->rooms.find(room_id);
    if (iterator != this->rooms.end()) {
        if (iterator->second->entered()) {
            TAOYAO_LOG_DEBUG("房间已经进入: %s", room_id.c_str());
            return;
        }
        iterator->second->Close();
        this->rooms.erase(iterator);
    }
    RoomClient::Options options;
    // clang-format off
    options.room_id    = room_id;
    options.client_id  = this->config.client.client_id;
    options.name       = this->config.client.name;
    options.password   = body.value("password", std::string());
    options.audio_send = this->config.media.audio;
    options.video_send = this->config.media.video;
    // clang-format on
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
    room->SetLocalTracks(
        this->config.media.audio ? this->local_media.CreateAudioTrack() : webrtc::scoped_refptr<webrtc::AudioTrackInterface>(),
        this->config.media.video ? this->local_media.CreateVideoTrack() : webrtc::scoped_refptr<webrtc::VideoTrackInterface>()
    );
    this->rooms[room_id] = room;
    if (!room->Enter()) {
        TAOYAO_LOG_WARN("进入房间失败: %s", room_id.c_str());
        room->Close();
        this->rooms.erase(room_id);
        return;
    }
    TAOYAO_LOG_INFO("接受会议邀请: %s - %s = %zu", room_id.c_str(), options.name.c_str(), this->rooms.size());
}

void taoyao::TaoyaoClient::HandleRoomEnter(const nlohmann::json& body) {
    const std::string room_id = body.value("roomId", std::string());
    const std::string client_id = body.value("clientId", std::string());
    if (client_id == this->config.client.client_id) {
        return;
    }
    TAOYAO_LOG_DEBUG("远端终端进入房间: %s - %s", room_id.c_str(), client_id.c_str());
}

void taoyao::TaoyaoClient::HandleRoomLeave(const nlohmann::json& body) {
    const std::string room_id = body.value("roomId", std::string());
    const std::string client_id = body.value("clientId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        return;
    }
    if (client_id.empty() || client_id == this->config.client.client_id) {
        TAOYAO_LOG_INFO("离开房间: %s", room_id.c_str());
        this->CloseRoom(room_id);
        return;
    }
    TAOYAO_LOG_INFO("远端终端离开房间: %s - %s", room_id.c_str(), client_id.c_str());
    iterator->second->CloseRemoteSource(client_id);
}

void taoyao::TaoyaoClient::HandleRoomExpel(const nlohmann::json& body) {
    const std::string room_id = body.value("roomId", std::string());
    TAOYAO_LOG_INFO("踢出房间: %s", room_id.c_str());
    this->Send(MakeMessage("room::leave", nlohmann::json {{"roomId", room_id}}));
    this->CloseRoom(room_id);
}

void taoyao::TaoyaoClient::HandleRoomClose(const nlohmann::json& body) {
    const std::string room_id = body.value("roomId", std::string());
    TAOYAO_LOG_INFO("关闭房间: %s", room_id.c_str());
    this->CloseRoom(room_id);
}
