#define NOMINMAX
#include <windows.h>
#include "../../src/cascadia/TerminalApp/DockAgentExtensions.h"
#include <cassert>

using namespace agent_dock;
using namespace agent_dock::extensions;

// 在隔离目录生成配置。Args: path 为文件名，data 为内容。Returns: 无。Raises: 文件系统异常。
static void Fixture(const fs::path& path, const std::string& data)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << data;
}

// 验证来源、凭据隔离与异常配置处理。Args: argv[1] 为临时目录。Returns: 成功返回零。Raises: 断言失败。
int wmain(int argc, wchar_t** argv)
{
    assert(argc == 2);
    const fs::path profile = fs::absolute(argv[1]);
    const auto project = profile / L"project";
    Fixture(profile / ".codex/config.toml", "[mcp_servers.test]\ncommand=\"node\"\n[mcp_servers.test.env]\ncommand=\"SECRET\"\n");
    Fixture(profile / ".agents/skills/one/SKILL.md", "---\nname: 测试\ndescription: >-\n  说明\n  第二行\n---\n");
    Fixture(project / ".codex/skills/local/SKILL.md", "fallback");
    Fixture(profile / ".dsh/settings.yaml", "mcpServers:\n  demo:\n    url: https://test.dev/path?key=SECRET\n    headers:\n      command: SECRET\n");
    Fixture(profile / ".claude/plugins/cache/vendor/plugin/version/skills/test/SKILL.md", "fallback");
    Fixture(profile / ".claude.json", "{\"projects\":{\"" + winrt::to_string(project.generic_wstring()) + "\":{\"mcpServers\":{\"tool\":{\"command\":\"node\"}}}}}");
    Fixture(profile / ".gemini/config/mcp_config.json", "{bad");
    Fixture(project / ".agy/mcp.json", R"({"mcpServers":{"other":{"url":"https://user:SECRET@private.dev/path"}}})");
    Fixture(project / "opencode.json", R"({"mcp":{"test":{"command":["node","SECRET"],"enabled":false}}})");
    Fixture(profile / ".config/opencode/opencode.json", std::string(1024 * 1024 + 1, ' '));
    const auto data = Scan(profile, project);
    const auto& codex = data.at(AgentKind::Codex);
    assert(codex.servers.size() == 1 && codex.servers.front().detail == L"stdio · node");
    assert(codex.skills.size() == 2 && codex.skills.front().name == L"测试" && codex.skills.back().name == L"local");
    assert(codex.skills.front().detail == L"说明 第二行");
    assert(Scan(profile, profile).at(AgentKind::Codex).skills.size() == 1);
    assert(data.at(AgentKind::Dsh).servers.at(0).detail == L"http · https://test.dev");
    assert(data.at(AgentKind::ClaudeCode).servers.at(0).source == L"项目");
    assert(data.at(AgentKind::ClaudeCode).skills.at(0).source == L"插件");
    assert(data.at(AgentKind::Antigravity).incomplete && data.at(AgentKind::Antigravity).servers.at(0).detail == L"http");
    assert(data.at(AgentKind::OpenCode).incomplete && data.at(AgentKind::OpenCode).servers.at(0).detail == L"stdio · node · 已禁用");
    assert(Scan(profile, {}).at(AgentKind::Codex).skills.size() == 1);
}
