#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <string>

#include "taoyao/AppConfig.h"
#include "taoyao/LocalMedia.h"
#include "taoyao/Message.h"
#include "taoyao/SignalChannel.h"
#include "taoyao/TaskRunner.h"
#include "taoyao/VideoWindow.h"

namespace taoyao {

class RoomClient;
class SessionClient;

enum class Status {
    PAUSE,
    RESUME,
    CLOSE,
};

class TaoyaoClient {
public:
    TaoyaoClient(AppConfig config);
    ~TaoyaoClient();
private:
    AppConfig config;
    TaskRunner runner;
    VideoWindow window;
    LocalMedia local_media;
    std::unique_ptr<VideoSink> local_video_sink;
    std::unique_ptr<SignalChannel> signal_channel;
    std::map<std::string, std::shared_ptr<RoomClient>> rooms;
    std::map<std::string, std::shared_ptr<SessionClient>> sessions;
    std::atomic<bool> stopped {false};
    std::atomic<bool> running {false};
    std::atomic<bool> registered {false};
    std::atomic<bool> initialized {false};
public:
    bool Run();
    void Stop();
    void RequestStop() {
        this->running.store(false);
    }
private:
    void OnChannelOpen();
    void OnChannelClose();
    bool Register();
    nlohmann::json HeartbeatBody() const;
    void Send(const Message& message);
    bool Request(const Message& message, Message* response);
    void StartLocalPreview();
    void StopLocalPreview();
    void CloseAllMedia();
    void CloseRoom(const std::string& room_id);
    void CloseSession(const std::string& session_id);
    void OnSignal(const Message& message);
    void HandleSignal(const Message& message);
    void HandleConfig(const nlohmann::json& body);
    void HandleSessionCall(const nlohmann::json& body);
    void HandleSessionExchange(const nlohmann::json& body);
    void HandleSessionClose(const nlohmann::json& body);
    void HandleSessionPause(const nlohmann::json& body, Status status);
    void HandleMediaConsume(const nlohmann::json& body, const Message& message);
    void HandleMediaConsumerState(const nlohmann::json& body, Status status);
    void HandleMediaProducerState(const nlohmann::json& body, Status status);
    void HandleTransportClose(const nlohmann::json& body);
    void HandleRoomInvite(const nlohmann::json& body);
    void HandleRoomEnter(const nlohmann::json& body);
    void HandleRoomLeave(const nlohmann::json& body);
    void HandleRoomExpel(const nlohmann::json& body);
    void HandleRoomClose(const nlohmann::json& body);
};

} // namespace taoyao
