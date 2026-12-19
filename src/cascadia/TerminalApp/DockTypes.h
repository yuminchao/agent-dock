#pragma once
#include <string>
#include <cstdint>
namespace agent_dock
{
    enum class AgentKind { Codex, ClaudeCode, OpenCode, Pi, Dsh, Antigravity };
    enum class SessionState { Starting, Running, Exited, Failed };
    struct Workspace { std::wstring id, name, path; bool pinned{}; uint64_t pinOrder{}; };
    struct Client { std::wstring id, workspaceId, executable, distribution; AgentKind kind; };
    struct Session {
        std::wstring id, workspaceId, clientId, name, nativeId;
        SessionState state;
        bool archived;
        uint64_t createdAt{};
        bool catalogHidden{};
        uint64_t updatedAt{};
        uint64_t pinOrder{};
    };
}
