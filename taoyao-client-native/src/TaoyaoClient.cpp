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

namespace taoyao {

namespace {

// 服务端信令主体都是对象，这里做一次防御性处理，避免异常数据导致媒体线程退出
nlohmann::json Body(const Message& message) {
    return message.body.is_object() ? message.body : nlohmann::json::object();
}

} // namespace

TaoyaoClient::TaoyaoClient(AppConfig value) {
    this->config = std::move(value);
}

TaoyaoClient::~TaoyaoClient() {
    this->Stop();
}

bool TaoyaoClient::Run() {
    // WebRTC SSL 生命周期统一由 mediasoupclient 管理（只初始化、清理一次）
    mediasoupclient::Initialize();
    this->ms_initialized.store(true);
    if (!MediaEngine::Instance().Init(this->config.webrtc.ice_servers)) {
        TAOYAO_LOG_ERROR("WebRTC初始化失败");
        MediaEngine::Instance().Shutdown();
        mediasoupclient::Cleanup();
        this->ms_initialized.store(false);
        return false;
    }
    if (!this->window.Open(this->config.client.name, this->config.client.width, this->config.client.height)) {
        TAOYAO_LOG_ERROR("视频窗口打开失败");
        this->window.Close();
        MediaEngine::Instance().Shutdown();
        mediasoupclient::Cleanup();
        this->ms_initialized.store(false);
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
        TAOYAO_LOG_WARN("本地媒体未完全就绪，终端继续以信令方式运行");
    }
    this->runner.Start("taoyao-media");
    this->StartLocalPreview();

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
    if (!this->channel->Start()) {
        TAOYAO_LOG_ERROR("Socket信令启动失败");
        this->running.store(false);
        this->Stop();
        return false;
    }
    TAOYAO_LOG_INFO(
        "桃夭原生终端启动：%s - %s（只被动接收监控和会议）",
        this->config.client.client_id.c_str(),
        this->config.client.name.c_str()
    );

    while (this->running.load()) {
        if (this->window.opened() && !this->window.Render()) {
            TAOYAO_LOG_INFO("视频窗口关闭，退出");
            this->running.store(false);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    this->Stop();
    return true;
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
        std::promise<void> promise;
        auto future = promise.get_future();
        this->runner.Post([this, &promise]() {
            try {
                this->CloseAllMedia();
            } catch (const std::exception& e) {
                TAOYAO_LOG_ERROR("关闭媒体异常：%s", e.what());
            } catch (...) {
                TAOYAO_LOG_ERROR("关闭媒体异常：未知异常");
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
    if (this->ms_initialized.exchange(false)) {
        mediasoupclient::Cleanup();
    }
    TAOYAO_LOG_INFO("桃夭原生终端停止");
}

void TaoyaoClient::StartLocalPreview() {
    const auto track = this->local_media.video_track();
    if (track == nullptr || this->local_sink != nullptr) {
        return;
    }
    this->local_sink = std::make_unique<VideoSink>(&this->window, "local:" + this->config.client.client_id);
    track->AddOrUpdateSink(this->local_sink.get(), webrtc::VideoSinkWants {});
}

void TaoyaoClient::StopLocalPreview() {
    const auto track = this->local_media.video_track();
    if (track != nullptr && this->local_sink != nullptr) {
        track->RemoveSink(this->local_sink.get());
    }
    this->local_sink.reset();
}

void TaoyaoClient::OnChannelOpen() {
    this->Register();
}

void TaoyaoClient::OnChannelClose() {
    this->registered.store(false);
    if (this->runner.running()) {
        this->runner.Post([this]() {
            this->CloseAllMedia();
        });
    }
}

bool TaoyaoClient::Register() {
    if (this->channel == nullptr) {
        return false;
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
        return false;
    }
    if (!response.IsSuccess()) {
        TAOYAO_LOG_ERROR("终端注册失败：%s - %s", response.code.c_str(), response.message.c_str());
        return false;
    }
    if (response.body.is_object() && response.body.contains("index") && response.body["index"].is_number_integer()) {
        SetClientIndex(response.body["index"].get<int>());
        TAOYAO_LOG_INFO("终端索引：%d", ClientIndex());
    }
    this->registered.store(true);
    TAOYAO_LOG_INFO("终端注册成功：%s", this->config.client.client_id.c_str());
    return true;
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
    if (signal.empty()) {
        return;
    }
    if (signal == "client::config") {
        this->HandleConfig(message);
    } else if (signal == "platform::error") {
        this->HandleError(message);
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
        this->HandleTransportClose(message);
    } else if (signal == "room::invite") {
        this->HandleRoomInvite(message);
    } else if (signal == "room::enter") {
        this->HandleRoomEnter(message);
    } else if (signal == "room::leave") {
        this->HandleRoomLeave(message);
    } else if (signal == "room::expel") {
        this->HandleRoomExpel(message);
    } else if (signal == "room::close") {
        const auto body = Body(message);
        this->HandleRoomClose(body.value("roomId", std::string()), "room::close");
    } else if (signal == "room::client::list") {
        const auto body = Body(message);
        const size_t count = body.contains("clients") && body["clients"].is_array() ? body["clients"].size() : 0;
        TAOYAO_LOG_DEBUG("房间终端列表：%s - %zu", body.value("roomId", std::string()).c_str(), count);
    } else if (
        signal == "client::online" || signal == "client::offline" || signal == "client::broadcast" ||
        signal == "client::unicast"
    ) {
        TAOYAO_LOG_DEBUG("终端信令：%s", signal.c_str());
    } else if (
        signal == "client::reboot" || signal == "client::shutdown" || signal == "platform::reboot" ||
        signal == "platform::shutdown"
    ) {
        TAOYAO_LOG_WARN("暂不支持的系统控制信令：%s", signal.c_str());
    } else {
        TAOYAO_LOG_DEBUG("未处理信令：%s", signal.c_str());
    }
}

void TaoyaoClient::HandleConfig(const Message& message) {
    if (!message.body.is_object()) {
        return;
    }
    if (message.body.contains("webrtc") && message.body["webrtc"].is_object()) {
        MediaEngine::Instance().SetWebrtcConfig(message.body["webrtc"]);
    }
    if (message.body.contains("media") && message.body["media"].is_object()) {
        // 采集分辨率、帧率等在启动时已经确定，这里只记录服务端配置
        TAOYAO_LOG_INFO("终端媒体配置：%s", message.body["media"].dump().c_str());
    }
}

void TaoyaoClient::HandleError(const Message& message) {
    TAOYAO_LOG_WARN(
        "平台错误：%s - %s - %s",
        message.code.c_str(),
        message.message.c_str(),
        message.body.is_null() ? "" : message.body.dump().c_str()
    );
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
        options, &MediaEngine::Instance(), &this->window, &this->runner, [this](const Message& exchange) {
            this->Send(exchange);
        }
    );
    // 每个会话使用独立轨道：暂停一个监控不会影响其他监控
    session->SetLocalTracks(
        options.audio ? this->local_media.CreateAudioTrack() : webrtc::scoped_refptr<webrtc::AudioTrackInterface>(),
        options.video ? this->local_media.CreateVideoTrack() : webrtc::scoped_refptr<webrtc::VideoTrackInterface>()
    );
    this->sessions[session_id] = session;
    session->Start();
    TAOYAO_LOG_INFO("接受监控会话：%s - %s", session_id.c_str(), options.name.c_str());
}

void TaoyaoClient::HandleSessionExchange(const Message& message) {
    const auto body = Body(message);
    const std::string session_id = body.value("sessionId", std::string());
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        TAOYAO_LOG_DEBUG("会话交换信令找不到会话：%s", session_id.c_str());
        return;
    }
    iterator->second->Exchange(message);
}

void TaoyaoClient::HandleSessionClose(const Message& message) {
    this->CloseSession(Body(message).value("sessionId", std::string()));
}

void TaoyaoClient::HandleSessionPause(const Message& message, bool pause) {
    const auto body = Body(message);
    const std::string session_id = body.value("sessionId", std::string());
    const std::string type = body.value("type", std::string());
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        TAOYAO_LOG_DEBUG("会话暂停/恢复找不到会话：%s", session_id.c_str());
        return;
    }
    // 控制端暂停/恢复的是本端发送的媒体
    iterator->second->Pause(type, pause);
}

void TaoyaoClient::HandleMediaConsume(const Message& message) {
    const std::string room_id = Body(message).value("roomId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_WARN("消费媒体找不到房间：%s", room_id.c_str());
        return;
    }
    iterator->second->Consume(message);
}

void TaoyaoClient::HandleMediaConsumerState(const Message& message, int action) {
    const auto body = Body(message);
    const std::string room_id = body.value("roomId", std::string());
    const std::string consumer_id = body.value("consumerId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_DEBUG("消费者状态信令找不到房间：%s - %s", room_id.c_str(), consumer_id.c_str());
        return;
    }
    if (action == 0) {
        iterator->second->CloseConsumer(consumer_id);
    } else {
        iterator->second->PauseConsumer(consumer_id, action == 1);
    }
}

void TaoyaoClient::HandleMediaProducerState(const Message& message, int action) {
    const auto body = Body(message);
    const std::string room_id = body.value("roomId", std::string());
    const std::string producer_id = body.value("producerId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_DEBUG("生产者状态信令找不到房间：%s - %s", room_id.c_str(), producer_id.c_str());
        return;
    }
    if (action == 0) {
        iterator->second->CloseProducer(producer_id);
    } else {
        iterator->second->PauseProducer(producer_id, action == 1);
    }
}

void TaoyaoClient::HandleTransportClose(const Message& message) {
    const auto body = Body(message);
    const std::string room_id = body.value("roomId", std::string());
    const std::string transport_id = body.value("transportId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        TAOYAO_LOG_DEBUG("通道关闭信令找不到房间：%s - %s", room_id.c_str(), transport_id.c_str());
        return;
    }
    iterator->second->OnTransportClosed(transport_id);
}

void TaoyaoClient::HandleRoomInvite(const Message& message) {
    const nlohmann::json body = message.body.is_object() ? message.body : nlohmann::json::object();
    const std::string room_id = body.value("roomId", std::string());
    if (room_id.empty()) {
        TAOYAO_LOG_WARN("邀请信令缺少房间ID：%s", body.dump().c_str());
        return;
    }
    const auto existing = this->rooms.find(room_id);
    if (existing != this->rooms.end()) {
        if (existing->second->entered()) {
            TAOYAO_LOG_DEBUG("房间已经进入：%s", room_id.c_str());
            return;
        }
        // 清理上一次进入失败的房间
        existing->second->Close();
        this->rooms.erase(existing);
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
    // 每个房间使用独立轨道：暂停一个会议不会影响其他会议
    room->SetLocalTracks(
        this->config.media.audio ? this->local_media.CreateAudioTrack() : webrtc::scoped_refptr<webrtc::AudioTrackInterface>(),
        this->config.media.video ? this->local_media.CreateVideoTrack() : webrtc::scoped_refptr<webrtc::VideoTrackInterface>()
    );
    this->rooms[room_id] = room;
    if (!room->Enter()) {
        TAOYAO_LOG_ERROR("进入房间失败：%s", room_id.c_str());
        this->rooms.erase(room_id);
        room->Close();
        return;
    }
    TAOYAO_LOG_INFO("接受会议邀请：%s - %s", room_id.c_str(), options.name.c_str());
}

void TaoyaoClient::HandleRoomEnter(const Message& message) {
    const auto body = Body(message);
    const std::string room_id = body.value("roomId", std::string());
    const std::string client_id = body.value("clientId", std::string());
    if (client_id == this->config.client.client_id) {
        return;
    }
    // 远端终端进入房间：不维护终端列表，远端媒体通过 media::consume 创建
    TAOYAO_LOG_DEBUG("远端终端进入房间：%s - %s", room_id.c_str(), client_id.c_str());
}

void TaoyaoClient::HandleRoomLeave(const Message& message) {
    const auto body = Body(message);
    const std::string room_id = body.value("roomId", std::string());
    const std::string client_id = body.value("clientId", std::string());
    const auto iterator = this->rooms.find(room_id);
    if (iterator == this->rooms.end()) {
        return;
    }
    if (client_id.empty() || client_id == this->config.client.client_id) {
        TAOYAO_LOG_INFO("离开房间：%s", room_id.c_str());
        this->CloseRoom(room_id);
        return;
    }
    TAOYAO_LOG_INFO("远端终端离开房间：%s - %s", room_id.c_str(), client_id.c_str());
    iterator->second->CloseRemoteSource(client_id);
}

void TaoyaoClient::HandleRoomExpel(const Message& message) {
    const std::string room_id = Body(message).value("roomId", std::string());
    if (room_id.empty()) {
        return;
    }
    TAOYAO_LOG_INFO("被踢出房间：%s", room_id.c_str());
    // 与 Android 一致：被踢出后主动发送离开房间信令再释放资源
    this->Send(MakeMessage("room::leave", nlohmann::json {{"roomId", room_id}}));
    this->CloseRoom(room_id);
}

void TaoyaoClient::HandleRoomClose(const std::string& room_id, const std::string& reason) {
    if (room_id.empty()) {
        return;
    }
    TAOYAO_LOG_INFO("关闭房间：%s - %s", room_id.c_str(), reason.c_str());
    this->CloseRoom(room_id);
}

void TaoyaoClient::CloseSession(const std::string& session_id) {
    if (session_id.empty()) {
        return;
    }
    const auto iterator = this->sessions.find(session_id);
    if (iterator == this->sessions.end()) {
        return;
    }
    iterator->second->Close();
    this->sessions.erase(iterator);
}

void TaoyaoClient::CloseRoom(const std::string& room_id) {
    if (room_id.empty()) {
        return;
    }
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
