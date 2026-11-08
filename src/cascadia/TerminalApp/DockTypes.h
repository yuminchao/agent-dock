#pragma once
#include <string>
namespace agent_dock
{
    enum class AgentKind { Codex, ClaudeCode, OpenCode, Pi, Dsh };
    enum class SessionState { Starting, Running, Exited, Failed };
    struct Workspace { std::wstring id, name, path; };
    struct Client { std::wstring id, workspaceId, executable, distribution; AgentKind kind; };
    struct Session { std::wstring id, workspaceId, clientId, name, nativeId; SessionState state; bool archived; };
}
