#pragma once
#include <string>
namespace agent_dock
{
    // 正式来源的无正文状态，不携带正文授权或历史消息。
    struct DockSourceMetadata
    {
        enum class Kind { Title, Busy, Idle };
        Kind kind;
        std::string nativeId;
        std::string title;
    };
}
