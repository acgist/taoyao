#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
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

class TaoyaoClient {
private:
    AppConfig config;
    TaskRunner runner;
    VideoWindow window;
    LocalMedia local_media;
    std::unique_ptr<SignalChannel> channel;
    std::map<std::string, std::shared_ptr<RoomClient>> rooms;
    std::map<std::string, std::shared_ptr<SessionClient>> sessions;
    std::atomic<bool> stopped {false};
    std::atomic<bool> running {false};
    std::atomic<bool> registered {false};
public:
    explicit TaoyaoClient(AppConfig config);
    ~TaoyaoClient();
public:
    bool Run();
    void Stop();
    void RequestStop() {
        this->running.store(false);
    }
private:
    void OnChannelOpen();
    void OnChannelClose();
    void OnSignal(const Message& message);
    void HandleSignal(const Message& message);
    void HandleConfig(const Message& message);
    void HandleSessionCall(const Message& message);
    void HandleSessionExchange(const Message& message);
    void HandleSessionClose(const Message& message);
    void HandleSessionPause(const Message& message, bool pause);
    void HandleMediaConsume(const Message& message);
    void HandleMediaConsumerState(const Message& message, int action);
    void HandleMediaProducerState(const Message& message, int action);
    void HandleRoomInvite(const Message& message);
    void HandleRoomClose(const std::string& room_id, const std::string& reason);
    void Register();
    nlohmann::json HeartbeatBody() const;
    void Send(const Message& message);
    bool Request(const Message& message, Message* response);
    void CloseAllMedia();
    void CloseSession(const std::string& session_id);
    void CloseRoom(const std::string& room_id);
};

} // namespace taoyao