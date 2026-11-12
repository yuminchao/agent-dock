#pragma once
#include <Windows.h>
#include <json/json.h>
#include <string>
namespace agent_dock
{
    // 仅可信接收器构造；原生身份与宿主关联身份分开，权限不来自 JSON 字段。
    struct CapturedEvent
    {
        Json::Value historyEvent;
        std::string sourceProtocol, nativeEventName, nativeMessageId, nativeEventId, nativeSessionId, sourceEventId;
        DWORD peerPid{};
        int64_t capturedAtMs{};
        Json::Value sourceEvidence;
    };
}
