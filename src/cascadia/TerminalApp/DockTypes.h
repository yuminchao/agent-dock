#pragma once
#include <string>
#include <cstdint>
namespace agent_dock
{
    enum class AgentKind { Codex, ClaudeCode, OpenCode, Pi, Dsh, Antigravity };
    enum class SessionState { Starting, Running, Exited, Failed };
    enum class SessionSurface { Terminal, CodexChat };
    struct Workspace { std::wstring id, name, path; bool pinned{}; };
    struct Client { std::wstring id, workspaceId, executable, distribution; AgentKind kind; };
    struct Session {
        std::wstring id, workspaceId, clientId, name, nativeId;
        SessionState state;
        bool archived;
        uint64_t createdAt{};
        bool catalogHidden{};
        uint64_t updatedAt{};
        SessionSurface surface{ SessionSurface::Terminal };
        std::string memoryReceipt;
    };
    inline bool IsChatMemoryReceipt(const std::string& value)
    {
        return value == "disabled" ||
               (value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string::npos);
    }
}
