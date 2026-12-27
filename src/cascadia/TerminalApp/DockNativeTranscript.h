#pragma once
#include <Windows.h>
#include <wil/resource.h>
#include <json/json.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include <memory>
#include <stdexcept>
#include <iterator>
#include <functional>
namespace agent_dock
{
    // 只读取官方 hook 明确公开的单个文件，不枚举任何客户端目录。
    class DockNativeTranscript
    {
        std::filesystem::path _path, _checkpoint;
        std::string _native, _identity;
        uint64_t _offset{};
        bool _skipPartial{};
        struct Opened { std::vector<wil::unique_handle> ancestors; wil::unique_handle file; uint64_t size{}; std::string identity; };
        // 持有不共享删除的目录句柄，阻止检查与最终打开之间的目录替换；逐层拒绝重解析点。
        // Args: path: 绝对文件；absent: 是否允许首次文件尚未创建。 Returns: 文件与目录句柄。 Raises: 非普通文件或链接。
        static Opened Open(const std::filesystem::path& path, bool absent)
        {
            const auto drive = path.root_name().wstring();
            if (drive.size() != 2 || drive[1] != L':') throw std::runtime_error{"TranscriptLocalPathRequired"};
            Opened result;
            auto parent = path.root_path();
            const auto relative = path.relative_path();
            for (auto part = relative.begin(); part != relative.end(); ++part)
            {
                if (std::next(part) == relative.end()) break;
                parent /= *part;
                wil::unique_handle handle{CreateFileW(parent.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
                const auto openError=GetLastError();
                if ((!handle || handle.get()==INVALID_HANDLE_VALUE) && absent && (openError==ERROR_FILE_NOT_FOUND || openError==ERROR_PATH_NOT_FOUND)) return result;
                FILE_ATTRIBUTE_TAG_INFO attributes{};
                if (!handle || handle.get() == INVALID_HANDLE_VALUE || !GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
                    !(attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) throw std::runtime_error{"TranscriptDirectoryUnavailable"};
                result.ancestors.push_back(std::move(handle));
            }
            result.file.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!result.file || result.file.get() == INVALID_HANDLE_VALUE)
            {
                if (absent && (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)) { result.file.reset(); return result; }
                throw std::runtime_error{"TranscriptUnavailable"};
            }
            FILE_ATTRIBUTE_TAG_INFO attributes{}; FILE_ID_INFO id{}; LARGE_INTEGER size{};
            if (!GetFileInformationByHandleEx(result.file.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
                (attributes.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
                !GetFileInformationByHandleEx(result.file.get(), FileIdInfo, &id, sizeof(id)) || !GetFileSizeEx(result.file.get(), &size) || size.QuadPart < 0)
                throw std::runtime_error{"TranscriptIdentityUnavailable"};
            result.size = static_cast<uint64_t>(size.QuadPart);
            static constexpr char hex[]{"0123456789abcdef"};
            const auto* bytes = reinterpret_cast<const unsigned char*>(&id);
            for (size_t i = 0; i < sizeof(id); ++i) { result.identity += hex[bytes[i] >> 4]; result.identity += hex[bytes[i] & 15]; }
            return result;
        }
        // 原子保存不含正文的来源身份与字节 cursor，禁止覆盖重解析点。
        // Args: 无。 Returns: 无。 Raises: 文件系统或写入错误。
        void Save()
        {
            if (_checkpoint.empty()) throw std::runtime_error{"CursorUnavailable"};
            std::filesystem::create_directories(_checkpoint.parent_path());
            if (const auto attributes = GetFileAttributesW(_checkpoint.c_str()); attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
                throw std::runtime_error{"CursorLinkRejected"};
            Json::Value value; value["native_session_id"] = _native; value["source_path"] = winrt::to_string(_path.wstring());
            value["file_identity"] = _identity; value["offset"] = Json::UInt64{_offset}; value["skip_partial"] = _skipPartial;
            Json::StreamWriterBuilder writer; writer["indentation"] = "";
            const auto pending = std::filesystem::path{_checkpoint.wstring() + L".pending"};
            const auto pendingAttributes = GetFileAttributesW(pending.c_str());
            if (pendingAttributes != INVALID_FILE_ATTRIBUTES)
            {
                if (pendingAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) throw std::runtime_error{"CursorLinkRejected"};
                if (!DeleteFileW(pending.c_str())) throw std::runtime_error{"CursorUnavailable"};
            }
            wil::unique_handle file{CreateFileW(pending.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
            if (!file || file.get() == INVALID_HANDLE_VALUE) throw std::runtime_error{"CursorUnavailable"};
            const auto remove = wil::scope_exit([&] { file.reset(); DeleteFileW(pending.c_str()); });
            const auto bytes = Json::writeString(writer, value); DWORD written{};
            if (!WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || written != bytes.size() || !FlushFileBuffers(file.get()))
                throw std::runtime_error{"CursorUnavailable"};
            file.reset();
            if (!MoveFileExW(pending.c_str(), _checkpoint.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) throw std::runtime_error{"CursorUnavailable"};
        }
    public:
        // Args: checkpoint 为宿主检查点，native 为原生 ID，root 为当前客户端记录根目录。
        // Returns: 仅当已验证目录内的绑定文件明确缺失时返回真。
        static bool CheckpointFileMissing(const std::filesystem::path& checkpoint, const std::string& native,
                                          const std::filesystem::path& root) noexcept
        {
            try
            {
                const auto path = ReadKnownSource(checkpoint, native).path;
                const auto relative = path.lexically_relative(root);
                if (native.empty() || !root.is_absolute() || relative.empty() || *relative.begin() == L".." ||
                    path.lexically_normal() != path || path.extension() != L".jsonl" ||
                    path.native().find(L'\0') != std::wstring::npos ||
                    !path.stem().wstring().ends_with(winrt::to_hstring(native))) return false;
                const auto probe = Open(path, true);
                if (probe.file || probe.ancestors.empty()) return false;
                return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND;
            }
            catch (...) { return false; }
        }

    private:
        // Args: checkpoint 为宿主检查点。Returns: 经格式校验的检查点。Raises: 路径或格式错误。
        static Json::Value ReadCheckpoint(const std::filesystem::path& checkpoint)
        {
            const auto opened=Open(checkpoint,false);
            if(opened.size==0||opened.size>65536)throw std::runtime_error{"ResumeSourceUnavailable"};
            std::string bytes(static_cast<size_t>(opened.size),'\0');DWORD count{};
            if(!ReadFile(opened.file.get(),bytes.data(),static_cast<DWORD>(bytes.size()),&count,nullptr)||count!=bytes.size()||!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes.data(),static_cast<int>(bytes.size()),nullptr,0))throw std::runtime_error{"ResumeSourceUnavailable"};
            Json::CharReaderBuilder builder;builder["rejectDupKeys"]=true;builder["failIfExtra"]=true;builder["allowComments"]=false;
            std::unique_ptr<Json::CharReader> reader{builder.newCharReader()};Json::Value value;std::string errors;
            if(!reader->parse(bytes.data(),bytes.data()+bytes.size(),&value,&errors)||!value.isObject()||value.size()!=5||!value["native_session_id"].isString()||
                !value["source_path"].isString()||!value["file_identity"].isString()||value["file_identity"].asString().empty()||!value["offset"].isUInt64()||!value["skip_partial"].isBool())throw std::runtime_error{"ResumeSourceUnavailable"};
            return value;
        }
    public:
        // Args: base 为助手的旧版检查点，native 为原生 ID。Returns: 独立检查点或同一 ID 的旧版文件。Raises: 非法 ID 或检查点不可读。
        static std::filesystem::path BotCheckpoint(const std::filesystem::path& base, const std::string& native)
        {
            if (base.empty() || native.empty() || native.size() > 128 ||
                native.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
                throw std::runtime_error{"InvalidBotCheckpoint"};
            auto scoped = base;
            scoped += "." + native + ".cursor";
            if (!std::filesystem::exists(scoped) && std::filesystem::exists(base) && ReadCheckpoint(base)["native_session_id"] == native)
                return base;
            return scoped;
        }
        struct KnownSource { std::filesystem::path path; std::string identity; };
        // 仅从宿主既有 checkpoint 取得精确来源；不恢复旧 offset、不枚举客户端目录。
        // Args: checkpoint: 宿主会话文件；native: 显式恢复身份。Returns: 既有路径和文件身份。Raises: 非链接/范围/格式错误。
        static KnownSource ReadKnownSource(const std::filesystem::path& checkpoint,const std::string& native)
        {
            const auto value = ReadCheckpoint(checkpoint);
            if (value["native_session_id"] != native) throw std::runtime_error{"ResumeSourceUnavailable"};
            return {std::filesystem::path{winrt::to_hstring(value["source_path"].asString()).c_str()},value["file_identity"].asString()};
        }
        // 只探测已公开单文件的首条元数据，仍使用相同的非链接打开规则。
        // Args: path: 正式绝对路径。Returns: 严格 JSON 首记录。Raises: 路径/格式错误。
        static Json::Value FirstRecord(const std::filesystem::path& path,const std::function<void(const Json::Value&)>& validated={})
        {
            if(!path.is_absolute()||path.native().find(L'\0')!=std::wstring::npos||path.extension()!=L".jsonl"||path.lexically_normal()!=path)throw std::runtime_error{"TranscriptBindingMismatch"};
            const auto opened=Open(path,false);std::string bytes;
            while(bytes.size()<1048576){char byte{};DWORD count{};if(!ReadFile(opened.file.get(),&byte,1,&count,nullptr)||count!=1)throw std::runtime_error{"SourceMetadataUnavailable"};if(byte=='\n')break;bytes.push_back(byte);}
            const auto newline=bytes.size();if(newline==1048576||!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes.data(),static_cast<int>(newline),nullptr,0))throw std::runtime_error{"SourceMetadataUnavailable"};
            Json::CharReaderBuilder builder;builder["rejectDupKeys"]=true;builder["failIfExtra"]=true;builder["allowComments"]=false;
            std::unique_ptr<Json::CharReader> reader{builder.newCharReader()};Json::Value value;std::string errors;
            if(!reader->parse(bytes.data(),bytes.data()+newline,&value,&errors)||!value.isObject())throw std::runtime_error{"SourceMetadataUnavailable"};
            if(validated)validated(value);return value;
        }
        struct Record { Json::Value value; uint64_t begin{}, end{}, byteLength{}; bool valid{}; std::string invalidReason; };
        explicit DockNativeTranscript(std::filesystem::path checkpoint) : _checkpoint(std::move(checkpoint)) {}
        // 对接入时明确公开的文件建立 EOF 基线；恢复同样不导入接入前内容。
        // Args: path: 官方 transcript_path；native: 已绑定原生会话。 Returns: 无。 Raises: 身份、链接或 cursor 错误。
        void Attach(const std::filesystem::path& path, const std::string& native,bool freshVerified=false,const std::string& expectedIdentity={})
        {
            if (!path.is_absolute() || path.native().find(L'\0')!=std::wstring::npos || path.extension() != L".jsonl" || native.empty() ||
                !path.stem().wstring().ends_with(winrt::to_hstring(native).c_str()) || path.lexically_normal() != path)
                throw std::runtime_error{"TranscriptBindingMismatch"};
            if (!_path.empty()) { if (_path != path || _native != native) throw std::runtime_error{"TranscriptBindingMismatch"}; return; }
            const auto opened = Open(path, true);
            if(!expectedIdentity.empty()&&opened.identity!=expectedIdentity)throw std::runtime_error{"ResumeSourceIdentityMismatch"};
            _path = path; _native = native; _identity = opened.identity; _offset = freshVerified?0:opened.size;
            _skipPartial = false;
            if (opened.file && _offset)
            {
                LARGE_INTEGER last{}; last.QuadPart = static_cast<LONGLONG>(_offset - 1); char byte{}; DWORD count{};
                if (!SetFilePointerEx(opened.file.get(), last, nullptr, FILE_BEGIN) || !ReadFile(opened.file.get(), &byte, 1, &count, nullptr) || count != 1) throw std::runtime_error{"TranscriptUnavailable"};
                _skipPartial = byte != '\n';
            }
            Save();
        }
        // 恢复同一可信接入的已提交 cursor；新建或普通 resume 必须使用 Attach 的 EOF 基线。
        // Args: path/native: 已经重新验证的同一正式来源。 Returns: 无。 Raises: cursor 或文件身份变化。
        void ResumeAttached(const std::filesystem::path& path, const std::string& native)
        {
            const auto cursor = Open(_checkpoint, false);
            if (cursor.size > 65536) throw std::runtime_error{"CursorUnavailable"};
            std::string bytes(static_cast<size_t>(cursor.size),'\0'); DWORD count{};
            if (!ReadFile(cursor.file.get(),bytes.data(),static_cast<DWORD>(bytes.size()),&count,nullptr) || count != bytes.size()) throw std::runtime_error{"CursorUnavailable"};
            Json::CharReaderBuilder builder; builder["rejectDupKeys"]=true; builder["failIfExtra"]=true; builder["allowComments"]=false;
            std::unique_ptr<Json::CharReader> reader{builder.newCharReader()}; Json::Value value; std::string errors;
            if (!reader->parse(bytes.data(),bytes.data()+bytes.size(),&value,&errors) || !value.isObject() ||
                value["native_session_id"]!=native || value["source_path"]!=winrt::to_string(path.wstring()) ||
                !value["file_identity"].isString() || !value["offset"].isUInt64() || !value["skip_partial"].isBool()) throw std::runtime_error{"CursorBindingMismatch"};
            const auto opened=Open(path,false);
            if (value["file_identity"]!=opened.identity || value["offset"].asUInt64()>opened.size) throw std::runtime_error{"TranscriptReplaced"};
            _path=path; _native=native; _identity=opened.identity; _offset=value["offset"].asUInt64(); _skipPartial=value["skip_partial"].asBool();
        }
        // 从 cursor 后读取完整 JSONL 行；不提交尾部未完成行，不跟随被替换的文件。
        // Args: path: 本次正式 hook 公开的同一路径。 Returns: 结构化记录和精确字节边界。 Raises: 文件变化或超限。
        std::vector<Record> Read(const std::filesystem::path& path)
        {
            if (_path.empty() || path != _path) throw std::runtime_error{"TranscriptBindingMismatch"};
            auto opened = Open(path, false);
            if ((!_identity.empty() && opened.identity != _identity) || opened.size < _offset) throw std::runtime_error{"TranscriptReplaced"};
            if (_identity.empty()) { _identity = opened.identity; Save(); }
            const auto remaining = opened.size - _offset;
            if (remaining > 16 * 1024 * 1024) throw std::runtime_error{"TranscriptGapTooLarge"};
            std::string bytes(static_cast<size_t>(remaining), '\0'); LARGE_INTEGER start{}; start.QuadPart = static_cast<LONGLONG>(_offset); DWORD count{};
            if (!SetFilePointerEx(opened.file.get(), start, nullptr, FILE_BEGIN) || (remaining && (!ReadFile(opened.file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) || count != remaining))) throw std::runtime_error{"TranscriptUnavailable"};
            std::vector<Record> result;
            size_t begin{};
            for (auto end = bytes.find('\n'); end != std::string::npos; end = bytes.find('\n', begin))
            {
                if(result.size()>=256 || (!result.empty() && end+1>768*1024))break;
                Record record; record.begin = _offset + begin; record.end = _offset + end + 1; record.byteLength = end - begin;
                if (_skipPartial && begin == 0)
                {
                    record.invalidReason = "skip_partial";
                }
                else if (end == begin)
                {
                    record.invalidReason = "empty_line";
                }
                else if (end - begin > 1024 * 1024)
                {
                    record.invalidReason = "oversized_line";
                }
                else if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + begin, static_cast<int>(end - begin), nullptr, 0) <= 0)
                {
                    record.invalidReason = "invalid_utf8";
                }
                else
                {
                    Json::CharReaderBuilder builder; builder["rejectDupKeys"] = true; builder["failIfExtra"] = true; builder["allowComments"] = false;
                    std::unique_ptr<Json::CharReader> reader{builder.newCharReader()}; std::string errors;
                    if (!reader->parse(bytes.data() + begin, bytes.data() + end, &record.value, &errors))
                    {
                        record.invalidReason = "invalid_json";
                    }
                    else if (!record.value.isObject())
                    {
                        record.invalidReason = "non_object_json";
                    }
                    else
                    {
                        record.valid = true;
                    }
                }
                result.push_back(std::move(record)); begin = end + 1;
            }
            return result;
        }
        // 只检查已绑定文件的大小；空 poll 不分配服务票据，也不读取正文。
        // Args: 无。Returns: 是否存在 cursor 后字节。Raises: 文件身份变化。
        bool HasUnread() const
        {
            const auto opened=Open(_path,true);
            if((!_identity.empty()&&_identity!=opened.identity)||opened.size<_offset)throw std::runtime_error{"TranscriptReplaced"};
            return opened.size>_offset;
        }
        // 关闭录制时只推进元数据基线，禁止开启后补录关闭区间。
        // Args: 无。Returns: 无。Raises: 来源身份变化或持久化错误。
        void DiscardToEnd()
        {
            const auto opened=Open(_path,false);
            if((!_identity.empty()&&_identity!=opened.identity)||opened.size<_offset)throw std::runtime_error{"TranscriptReplaced"};
            _identity=opened.identity;_offset=opened.size;_skipPartial=false;
            if(_offset){LARGE_INTEGER last{};last.QuadPart=static_cast<LONGLONG>(_offset-1);char byte{};DWORD count{};
                if(!SetFilePointerEx(opened.file.get(),last,nullptr,FILE_BEGIN)||!ReadFile(opened.file.get(),&byte,1,&count,nullptr)||count!=1)throw std::runtime_error{"TranscriptUnavailable"};
                _skipPartial=byte!='\n';}
            Save();
        }
        // 返回不含正文的精确来源证据，区分原生记录身份与宿主分配的字节位置。
        // Args: record: 已验证记录。 Returns: 文件身份及边界。 Raises: 内存分配失败。
        Json::Value Evidence(const Record& record) const
        {
            Json::Value value;value["file_identity"]=_identity;value["byte_offset"]=Json::UInt64{record.begin};value["end_offset"]=Json::UInt64{record.end};
            value["explicit_source_path"]=winrt::to_string(_path.wstring());return value;
        }
        // Args: path/native 为重新验证的助手来源，expectedIdentity 为文件身份。Raises: 身份不一致或检查点不可用。
        void AttachBot(const std::filesystem::path& path, const std::string& native, const std::string& expectedIdentity)
        {
            if (!_path.empty())
            {
                if (!expectedIdentity.empty() && expectedIdentity != _identity) throw std::runtime_error{"Bot source changed"};
                return Attach(path, native, true, expectedIdentity);
            }
            DockNativeTranscript candidate{BotCheckpoint(_checkpoint, native)};
            if (std::filesystem::exists(candidate._checkpoint))
            {
                candidate.ResumeAttached(path, native);
                if (!expectedIdentity.empty() && expectedIdentity != candidate._identity) throw std::runtime_error{"Bot source changed"};
            }
            else candidate.Attach(path, native, true, expectedIdentity);
            *this = std::move(candidate);
        }

        // 处理完来源记录后持久提交 cursor；正文只进入独立 History/Memory 流程。
        // Args: record: 最近读取的下一条记录。 Returns: 无。 Raises: 非顺序提交或持久化错误。
        void Commit(const Record& record, bool durable = true)
        {
            if (record.begin != _offset || record.end <= record.begin) throw std::runtime_error{"CursorOrderMismatch"};
            const auto previousOffset=_offset;const auto previousPartial=_skipPartial;
            _offset = record.end; _skipPartial = false;
            try{if (durable) Save();}catch(...){_offset=previousOffset;_skipPartial=previousPartial;throw;}
        }
    };
}
