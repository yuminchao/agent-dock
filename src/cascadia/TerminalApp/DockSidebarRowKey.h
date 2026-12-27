#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace agent_dock
{
    // 侧栏项目行的内容指纹，用于增量复用既有 XAML 控件。
    struct ProjectRowSignature
    {
        std::wstring workspaceId;
        std::wstring name;
        std::wstring path;
        bool pinned{};
        bool activeWorkspace{};

        bool operator==(const ProjectRowSignature&) const = default;
    };

    // 侧栏会话行的内容指纹（刻意不包含 busy，busy 变化仅原地切换旋转环可见性）。
    struct SessionRowSignature
    {
        std::wstring appSessionId;
        std::wstring agentId;
        std::wstring name;
        std::wstring workspacePath;
        int32_t agentKind{};
        bool pinned{};
        bool showCloseButton{};
        bool closeEnabled{};

        bool operator==(const SessionRowSignature&) const = default;
    };

    // 侧栏「展开更多 / 收起」按钮的内容指纹。
    struct ExpandButtonSignature
    {
        std::wstring workspaceId;
        bool expanded{};
        size_t hiddenCount{};

        bool operator==(const ExpandButtonSignature&) const = default;
    };
}
