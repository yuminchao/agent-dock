#pragma once
#include "DockTypes.h"
#include "DockNativeTranscript.h"
#include "DockProcessRunner.h"
#include <algorithm>
#include <functional>
#include <map>

namespace agent_dock
{
    // 原生目录的只读快照；失败或取消时调用方不得清空既有目录。
    class DockSessionCatalog
    {
    public:
        struct Entry { std::wstring nativeId, title; };
        struct Result { std::vector<Entry> entries; std::wstring error; bool cancelled{}; };
        struct Roots { std::filesystem::path codex, claude, openCode, dsh, dshHelper; };
        // 读取当前进程的标准存储根，遵守官方环境变量覆盖。
        // Args: 无。 Returns: 客户端存储根。 Raises: 内存分配失败。
        static Roots DefaultRoots()
        {
            const auto home = Env(L"USERPROFILE");
            auto codex = Env(L"CODEX_HOME"), claude = Env(L"CLAUDE_CONFIG_DIR"), data = Env(L"XDG_DATA_HOME");
            wchar_t executable[32768]{}; const auto length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
            const auto dsh = Env(L"DSH_HOME");
            return {codex.empty() ? home / L".codex" : codex, claude.empty() ? home / L".claude" : claude,
                (data.empty() ? home / L".local/share" : data) / L"opencode", dsh.empty() ? home / L".dsh" : dsh,
                length && length < ARRAYSIZE(executable) ? std::filesystem::path{executable}.parent_path() / L"adapters/dsh/session-catalog.mjs" : std::filesystem::path{}};
        }
        // 后台验证助手绑定已丢失。跨项目排查同一 ID，不使用普通目录列表的项目或来源过滤条件。
        // Args: base 为助手检查点基准路径，native 为原生 ID，root 为当前配置的会话目录。
        // Returns: 旧文件明确缺失且完整目录中没有同一 ID 时返回真。
        static bool ProvenMissing(const std::filesystem::path& base, const std::string& native,
                                  const std::filesystem::path& root) noexcept
        {
            try
            {
                const bool codex = root.filename() == L"sessions";
                const auto checkpoint = DockNativeTranscript::BotCheckpoint(base, native);
                if ((!codex && root.filename() != L"projects") || !DockNativeTranscript::CheckpointFileMissing(checkpoint, native, root))
                    return false;
                const auto id = Wide(native);
                if (!ExcludesNativeId(root, id, codex)) return false;
                if (codex)
                {
                    const auto archive = root.parent_path() / L"archived_sessions";
                    if (GetFileAttributesW(archive.c_str()) == INVALID_FILE_ATTRIBUTES)
                    {
                        if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
                    }
                    else if (!ExcludesNativeId(archive, id, true)) return false;
                }
                return DockNativeTranscript::CheckpointFileMissing(checkpoint, native, root);
            }
            catch (...) { return false; }
        }
        // 后台枚举精确项目下的原生会话，不读取认证配置或执行 CLI。
        // Args: kind: 客户端；project: 项目绝对路径；cancel: 取消检查；roots: 可注入存储根。
        // Returns: 原生身份和标题；error 非空表示快照不完整。 Raises: 内存分配失败。
        static Result Scan(AgentKind kind, const std::wstring& project, const std::function<bool()>& cancel = {}, const Roots& roots = DefaultRoots())
        {
            Result result;
            try
            {
                const auto target = Canonical(project);
                std::map<std::wstring, std::wstring> found;
                const auto check = [&] { if (cancel && cancel()) throw Cancelled{}; };
                if (kind == AgentKind::OpenCode) OpenCode(roots.openCode, target, found, check);
                else if (kind == AgentKind::Dsh)
                {
                    check();
                    if (roots.dsh.empty() || roots.dshHelper.empty() || !std::filesystem::exists(roots.dshHelper)) throw std::runtime_error{"DshMetadataHelperUnavailable"};
                    wchar_t node[32768]{}; const auto length = SearchPathW(nullptr, L"node.exe", nullptr, ARRAYSIZE(node), node, nullptr);
                    if (!length || length >= ARRAYSIZE(node)) throw std::runtime_error{"DshDiscoveryRequiresNode24"};
                    const auto command = Quote(node) + L" " + Quote(roots.dshHelper.wstring()) + L" " + Quote(roots.dsh.wstring()) + L" " + Quote(target.wstring());
                    const auto output = DockProcessRunner{}.Run(node, command, 10000);
                    check();
                    if (!output.started || output.timedOut || output.truncated || output.exitCode) throw std::runtime_error{"DshNativeMetadataUnavailable: Node24 and readable native headers required"};
                    Json::CharReaderBuilder builder; builder["rejectDupKeys"] = true; builder["failIfExtra"] = true;
                    const std::unique_ptr<Json::CharReader> reader{builder.newCharReader()}; Json::Value value; std::string errors;
                    if (!reader->parse(output.output.data(), output.output.data() + output.output.size(), &value, &errors) || !value["entries"].isArray()) throw std::runtime_error{"DshNativeMetadataInvalid"};
                    if (value["error"].isString()) result.error = Wide(value["error"].asString());
                    for (const auto& entry : value["entries"])
                        if (entry["nativeId"].isString() && entry["title"].isString()) found[Wide(entry["nativeId"].asString())] = Wide(entry["title"].asString());
                }
                else if (kind == AgentKind::Codex || kind == AgentKind::ClaudeCode)
                {
                    const auto root = kind == AgentKind::Codex ? roots.codex / L"sessions" : roots.claude / L"projects";
                    if (std::filesystem::exists(root))
                    {
                        for (std::filesystem::recursive_directory_iterator it{root}, end; it != end; ++it)
                        {
                            check();
                            if (GetFileAttributesW(it->path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) { it.disable_recursion_pending(); continue; }
                            if (!it->is_regular_file() || it->path().extension() != L".jsonl") continue;
                            if (kind == AgentKind::ClaudeCode && it->path().parent_path().parent_path() != root) continue; // 排除子代理。
                            try
                            {
                            if (kind == AgentKind::Codex)
                            {
                                const auto row = DockNativeTranscript::FirstRecord(it->path());
                                const auto& meta = row["payload"];
                                if (row["type"] == "session_meta" && (meta["source"] == "cli" || meta["source"] == "exec") &&
                                    meta["id"].isString() && meta["cwd"].isString() && Same(meta["cwd"].asString(), target))
                                {
                                    const auto id = Wide(meta["id"].asString());
                                    if (Uuid(id)) found[id] = id;
                                }
                            }
                            else
                            {
                                std::wstring id, title; bool matches{};
                                Lines(it->path(), [&](const Json::Value& row) {
                                    if (row["sessionId"].isString() && row["cwd"].isString() && Same(row["cwd"].asString(), target))
                                    { id = Wide(row["sessionId"].asString()); matches = true; }
                                    if (row["type"] == "custom-title" && row["customTitle"].isString()) title = Wide(row["customTitle"].asString());
                                    else if (title.empty() && row["type"] == "summary" && row["summary"].isString()) title = Wide(row["summary"].asString());
                                }, check);
                                if (matches && Uuid(id) && it->path().stem() == id) found[id] = title.empty() ? id : title;
                            }
                            }
                            catch (const Cancelled&) { throw; }
                            catch (const std::exception&) { result.error = L"部分原生会话元数据暂不可读；保留已有会话并稍后重试"; }
                        }
                    }
                    if (kind == AgentKind::Codex && std::filesystem::exists(roots.codex / L"session_index.jsonl"))
                        Lines(roots.codex / L"session_index.jsonl", [&](const Json::Value& row) {
                            if (!row["id"].isString() || !row["thread_name"].isString()) return;
                            const auto id = Wide(row["id"].asString());
                            if (found.contains(id)) found[id] = Wide(row["thread_name"].asString());
                        }, check);
                }
                else throw std::runtime_error{"NativeSessionDiscoveryUnavailable"};
                check();
                for (auto& [id, title] : found) result.entries.push_back({id, title.empty() ? id : title});
            }
            catch (const Cancelled&) { result.cancelled = true; }
            catch (const std::exception& e) { result.error = Wide(e.what()); }
            return result;
        }
    private:
        struct Cancelled {};
        // Claude 按文件名恢复，Codex 还需检查改名后的首条会话元数据。遇到链接或不完整记录时保留绑定。
        // Args: root 为活动或归档目录，id 为原生 ID，codex 表示 Codex 目录。
        // Returns: 是否能排除同一 ID。Raises: 目录不可访问或元数据无法读取。
        static bool ExcludesNativeId(const std::filesystem::path& root, const std::wstring& id, bool codex)
        {
            const auto guard = Guard(root);
            for (const auto& entry : std::filesystem::recursive_directory_iterator{root})
            {
                const auto& path = entry.path();
                const auto attributes = GetFileAttributesW(path.c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
                if ((attributes & FILE_ATTRIBUTE_DIRECTORY) || _wcsicmp(path.extension().c_str(), L".jsonl") != 0) continue;
                const auto stem = path.stem().wstring();
                if (stem.size() >= id.size() && _wcsicmp(stem.c_str() + stem.size() - id.size(), id.c_str()) == 0) return false;
                if (!codex) continue;
                const auto row = DockNativeTranscript::FirstRecord(path);
                const auto& candidate = row["payload"]["id"];
                if (row["type"] != "session_meta" || !candidate.isString() || candidate.asString().empty() ||
                    _wcsicmp(Wide(candidate.asString()).c_str(), id.c_str()) == 0) return false;
            }
            return true;
        }
        // 生成 CreateProcess 的独立参数，不经过 shell。
        // Args: value: 参数。 Returns: Windows argv 引用。 Raises: 分配失败。
        static std::wstring Quote(const std::wstring& value)
        {
            std::wstring result{L"\""}; size_t slashes{};
            for (const auto ch : value)
            {
                if (ch == L'\\') { ++slashes; continue; }
                result.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\'); slashes = 0; result += ch;
            }
            result.append(slashes * 2, L'\\'); return result + L'"';
        }
        // 读取单个环境变量。Args: name: 变量名。 Returns: 路径或空。 Raises: 分配失败。
        static std::filesystem::path Env(const wchar_t* name)
        {
            const auto size = GetEnvironmentVariableW(name, nullptr, 0);
            if (!size) return {};
            std::wstring value(size, L'\0');
            const auto count = GetEnvironmentVariableW(name, value.data(), size);
            if (!count || count >= size) throw std::runtime_error{"EnvironmentChanged"};
            value.resize(count); return value;
        }
        // 严格转换 UTF-8。Args: value: UTF-8。 Returns: UTF-16。 Raises: 转码错误。
        static std::wstring Wide(const std::string& value) { return std::wstring{winrt::to_hstring(value)}; }
        // 规范化存在的绝对目录。Args: path: 目录。 Returns: 最终路径。 Raises: 路径错误。
        static std::filesystem::path Canonical(const std::filesystem::path& path)
        {
            if (!path.is_absolute() || path.native().find(L'\0') != std::wstring::npos) throw std::runtime_error{"InvalidProjectPath"};
            auto normalized = std::filesystem::canonical(path).wstring();
            if (normalized.starts_with(LR"(\\?\UNC\)")) normalized = LR"(\\)" + normalized.substr(8);
            else if (normalized.starts_with(LR"(\\?\)")) normalized.erase(0, 4);
            return normalized;
        }
        // Windows 项目身份比较。Args: source: 原生目录；target: 最终路径。 Returns: 是否同目录。 Raises: 无。
        static bool Same(const std::string& source, const std::filesystem::path& target)
        {
            try { const auto path = Canonical(Wide(source)); return CompareStringOrdinal(path.c_str(), -1, target.c_str(), -1, TRUE) == CSTR_EQUAL; }
            catch (...) { return false; }
        }
        // 校验精确 UUID。Args: id: 原生身份。 Returns: 是否有效。 Raises: 无。
        static bool Uuid(const std::wstring& id)
        {
            if (id.size() != 36) return false;
            for (size_t i{}; i < id.size(); ++i)
                if (i == 8 || i == 13 || i == 18 || i == 23) { if (id[i] != L'-') return false; }
                else if (!((id[i] >= L'0' && id[i] <= L'9') || (id[i] >= L'a' && id[i] <= L'f') || (id[i] >= L'A' && id[i] <= L'F'))) return false;
            return true;
        }
        // 在固定大小边界内逐行读取元数据，拒绝链接祖先；不保存正文。
        // Args: path: 来源；consume: 元数据消费者；check: 取消边界。 Returns: 无。 Raises: 文件与格式错误。
        static void Lines(const std::filesystem::path& path, const std::function<void(const Json::Value&)>& consume, const std::function<void()>& check)
        {
            const auto ancestors = Guard(path);
            std::ifstream input{path};
            if (!input) throw std::runtime_error{"NativeMetadataUnavailable"};
            std::string line; size_t total{};
            while (std::getline(input, line))
            {
                check(); total += line.size();
                if (line.size() > 8 * 1024 * 1024 || total > 128 * 1024 * 1024) throw std::runtime_error{"NativeMetadataScanLimit"};
                Json::CharReaderBuilder builder; builder["rejectDupKeys"] = true; builder["allowComments"] = false; builder["failIfExtra"] = true;
                const std::unique_ptr<Json::CharReader> reader{builder.newCharReader()}; Json::Value row; std::string errors;
                if (reader->parse(line.data(), line.data() + line.size(), &row, &errors) && row.isObject()) consume(row);
            }
            if (input.bad()) throw std::runtime_error{"NativeMetadataReadFailed"};
        }
        // 持有目录和文件句柄，读取期间拒绝链接和删除替换。
        // Args: path: 绝对来源。 Returns: 固定身份句柄。 Raises: 路径或链接错误。
        static std::vector<wil::unique_handle> Guard(const std::filesystem::path& path)
        {
            if (!path.is_absolute()) throw std::runtime_error{"NativeMetadataAbsolutePathRequired"};
            std::vector<wil::unique_handle> ancestors;
            auto parent = path.root_path();
            for (const auto& part : path.relative_path())
            {
                parent /= part;
                wil::unique_handle handle{CreateFileW(parent.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
                FILE_ATTRIBUTE_TAG_INFO tag{};
                if (!handle || handle.get() == INVALID_HANDLE_VALUE || !GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &tag, sizeof(tag)) || (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) throw std::runtime_error{"NativeMetadataLinkOrUnavailable"};
                ancestors.emplace_back(std::move(handle));
            }
            return ancestors;
        }
        // 用系统 SQLite 只读打开原生数据库，只选择会话元数据列。
        // Args: root: 数据根；target: 项目；found: 输出；check: 取消边界。 Returns: 无。 Raises: 数据库不可用。
        static void OpenCode(const std::filesystem::path& root, const std::filesystem::path& target, std::map<std::wstring, std::wstring>& found, const std::function<void()>& check)
        {
            const auto configured = Env(L"OPENCODE_DB");
            if (configured == L":memory:") throw std::runtime_error{"OpenCodeInMemoryDatabaseUnavailable"};
            const auto path = configured.empty() ? root / L"opencode.db" : configured.is_absolute() ? configured : root / configured;
            if (!std::filesystem::exists(path)) return;
            const auto ancestors = Guard(path);
            const auto library = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!library) throw std::runtime_error{"OpenCodeSqliteUnavailable"};
            const auto release = wil::scope_exit([&] { FreeLibrary(library); });
            const auto open = reinterpret_cast<int(__cdecl*)(const char*, void**, int, const char*)>(GetProcAddress(library, "sqlite3_open_v2"));
            const auto close = reinterpret_cast<int(__cdecl*)(void*)>(GetProcAddress(library, "sqlite3_close"));
            const auto prepare = reinterpret_cast<int(__cdecl*)(void*, const char*, int, void**, const char**)>(GetProcAddress(library, "sqlite3_prepare_v2"));
            const auto step = reinterpret_cast<int(__cdecl*)(void*)>(GetProcAddress(library, "sqlite3_step"));
            const auto column = reinterpret_cast<const unsigned char*(__cdecl*)(void*, int)>(GetProcAddress(library, "sqlite3_column_text"));
            const auto finalize = reinterpret_cast<int(__cdecl*)(void*)>(GetProcAddress(library, "sqlite3_finalize"));
            if (!open || !close || !prepare || !step || !column || !finalize) throw std::runtime_error{"OpenCodeSqliteUnavailable"};
            void* db{};
            const auto opened = open(winrt::to_string(path.wstring()).c_str(), &db, 1, nullptr); // SQLITE_OPEN_READONLY
            const auto cleanup = wil::scope_exit([&] { if (db) close(db); });
            if (opened != 0) throw std::runtime_error{"OpenCodeDatabaseUnavailable"};
            void* statement{};
            if (prepare(db, "SELECT id,title,directory FROM session WHERE parent_id IS NULL AND time_archived IS NULL", -1, &statement, nullptr) != 0) throw std::runtime_error{"OpenCodeMetadataSchemaUnavailable"};
            const auto done = wil::scope_exit([&] { finalize(statement); });
            int status{};
            while ((status = step(statement)) == 100)
            {
                check(); const auto id = column(statement, 0), title = column(statement, 1), cwd = column(statement, 2);
                if (!id || !title || !cwd || !Same(reinterpret_cast<const char*>(cwd), target)) continue;
                const auto native = Wide(reinterpret_cast<const char*>(id));
                if (native.starts_with(L"ses_") && native.size() <= 128 && native.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::wstring::npos)
                    found[native] = Wide(reinterpret_cast<const char*>(title));
            }
            if (status != 101) throw std::runtime_error{"OpenCodeMetadataReadFailed"};
        }
    };
}
