// Copyright (c) Microsoft Corporation. Licensed under the MIT License.
#include "../../src/inc/AgentDockLog.h"
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
#include <stdexcept>

using namespace agent_dock::diagnostics;
namespace fs = std::filesystem;
static void Check(bool ok) { if (!ok) throw std::runtime_error("logging assertion failed"); }
static std::string Read(const fs::path& file) { std::ifstream in{file, std::ios::binary}; return {std::istreambuf_iterator<char>{in}, {}}; }
static std::string Logs(const fs::path& root) {
    std::string result;
    for (const auto& file : fs::directory_iterator{root / L"logs"}) result += Read(file.path());
    return result;
}
static void Config(const fs::path& root, const std::string& text) { fs::create_directories(root); std::ofstream{root / L"config.ini", std::ios::binary} << text; }
int wmain(int argc, wchar_t** argv) try {
    Check(argc == 2);
    const fs::path root{argv[1]};
    fs::create_directories(root / L"default");
    Logger first{root / L"default"};
    first.Write(Level::Debug, "test", "debug-event");
    first.Write(Level::Warn, "test", "warn-event");
    first.Write(Level::Error, "test", "error-event");
    Check(fs::is_regular_file(root / L"default" / L"logs" / L"agent-dock.log"));
    auto text = Logs(root / L"default");
    Check(text.find("[debug]") != text.npos && text.find("[warn]") != text.npos && text.find("[error]") != text.npos);
    Check(Read(root / L"default" / L"config.ini").find("level=debug") != text.npos);
    for (const auto level : {std::string{"info"}, std::string{"warn"}, std::string{"error"}}) {
        const auto dir = root / level;
        const auto ini = "[unrelated]\nlevel=debug\n[logging]\nlevel=" + level + "\n";
        Config(dir, ini);
        Logger logger{dir};
        logger.Write(Level::Debug, "test", "debug-event");
        logger.Write(Level::Info, "test", "info-event");
        logger.Write(Level::Warn, "test", "warn-event");
        logger.Write(Level::Error, "test", "error-event");
        const auto data = Logs(dir);
        Check((data.find("[info]") != data.npos) == (level == "info"));
        Check(data.find("debug-event") == data.npos);
        Check((data.find("warn-event") != data.npos) == (level != "error"));
        Check(data.find("error-event") != data.npos && Read(dir / L"config.ini") == ini);
    }
    Config(root / L"bom", "\xef\xbb\xbf[LOGGING]\r\n LEVEL = WaRn \r\n");
    Logger bom{root / L"bom"};
    Check(!bom.Enabled(Level::Debug) && bom.Enabled(Level::Warn));
    Config(root / L"invalid", "[logging]\nlevel=invalid\n");
    Logger invalid{root / L"invalid"};
    invalid.Write(Level::Debug, "test", "fallback-debug");
    Check(Logs(root / L"invalid").find("invalid-level") != text.npos && Logs(root / L"invalid").find("fallback-debug") != text.npos);
    fs::create_directories(root / L"threads");
    Logger parallel{root / L"threads"};
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) workers.emplace_back([&] { for (int j = 0; j < 100; ++j) parallel.Write(Level::Debug, "test", "concurrent", "中文\nforged-line\r\t"); });
    for (auto& worker : workers) worker.join();
    text = Logs(root / L"threads");
    Check(std::count(text.begin(), text.end(), '\n') == 800);
    Check(text.find("中文\\nforged-line\\r\\t") != text.npos);
    parallel.Write(Level::Debug, "test", "bounded", std::string(20000, 'x'));
    const auto escapedUnicode = SingleLine(std::string(3798, '\n') + "界", 7600);
    Check(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, escapedUnicode.data(), static_cast<int>(escapedUnicode.size()), nullptr, 0) > 0);
    std::istringstream lines{Logs(root / L"threads")};
    for (std::string line; std::getline(lines, line);) Check(line.size() <= 8192);
    Config(root / L"blocked", "[logging]\nlevel=debug\n");
    std::ofstream{root / L"blocked" / L"logs"} << "not a directory";
    Logger blocked{root / L"blocked"};
    blocked.Write(Level::Error, "test", "write-failure-must-not-throw");
    const auto old = fs::current_path();
    const auto executableRoot = ExecutableRoot();
    fs::current_path(root);
    Check(ExecutableRoot() == executableRoot && ExecutableRoot() != fs::current_path());
    Log(Level::Debug, "test", "executable-root-independent-of-cwd");
    fs::current_path(old);
    std::cout << "Default/Filter/INI/UTF8/Concurrent800/SingleLine/Bounded/WriteFailure/ExeRoot=PASS\n";
    return 0;
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
