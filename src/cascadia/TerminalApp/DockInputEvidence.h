#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <string>
#include <string_view>
#include <vector>
#include <mutex>
#include <stdexcept>
#include <cstdint>
#include <limits>

namespace agent_dock
{
    struct InputEvidenceScope
    {
        bool managed{};
        std::string protocol, workspaceId, clientId, appSessionId;
        uint64_t contentId{};
        std::string nativeSessionId;
        uint64_t rootPid{}, rootCreatedAt{}, generation{};
        std::string launchNonce;
        bool operator==(const InputEvidenceScope&) const = default;
    };
    enum class InputEvidenceOrigin { DirectKeyboard, Paste, Programmatic, Broadcast, Edit, Ime, Unknown };
    enum class InputEvidenceResult { Unknown, VerifiedDirectOrigin };

    // 只保留密钥化短时凭据；本类型不观测终端、不授权事实或个人偏好。
    class DockInputEvidence final
    {
        using Digest = std::array<unsigned char, 32>;
        struct Receipt { Digest text{}; uint64_t expires{}, submitSequence{}; bool active{}, used{}; };
        struct MessageBinding { Digest identity{}; uint64_t expires{}; bool active{}; };
        InputEvidenceScope _scope;
        bool _pendingNative{};
        Digest _identityKey{};
        std::array<uint64_t, 256> _operations{};
        uint64_t _lastOperation{}, _submitSequence{};
        std::recursive_mutex _gate;
        BCRYPT_ALG_HANDLE _algorithm{};
        BCRYPT_HASH_HANDLE _draft{};
        std::vector<unsigned char> _hashObject;
        Digest _key{};
        std::array<Receipt, 4> _receipts{};
        std::array<MessageBinding, 1024> _acceptedMessages{};
        bool _enabled{}, _alive{true}, _keyReady{}, _tainted{};
        uint64_t _last{}, _started{};
        size_t _bytes{};
        char16_t _pending{};

        // 核验系统加密调用。Args: status状态。Returns: 无。Raises: 加密失败。
        static void Check(NTSTATUS status) { if (status < 0) throw std::runtime_error{"InputEvidence crypto unavailable"}; }
        // 检查不可变宿主范围。Args: 无。Returns: 是否完整。Raises: 无。
        bool Valid() const noexcept
        {
            return _scope.managed && _scope.protocol.size() <= 64 && _scope.workspaceId.size() <= 512 &&
                _scope.clientId.size() <= 512 && _scope.appSessionId.size() <= 512 && _scope.nativeSessionId.size() <= 512 &&
                !_scope.protocol.empty() && !_scope.workspaceId.empty() && !_scope.clientId.empty() &&
                !_scope.appSessionId.empty() && _scope.contentId && (!_scope.nativeSessionId.empty() || (_pendingNative && !_scope.launchNonce.empty())) && _scope.rootPid && _scope.rootCreatedAt;
        }
        // 销毁未完成的摘要并擦除临时状态。Args: 无。Returns: 无。Raises: 无。
        void DropDraft() noexcept
        {
            if (_draft) BCryptDestroyHash(_draft);
            _draft = nullptr;
            if (!_hashObject.empty()) SecureZeroMemory(_hashObject.data(), _hashObject.size());
            _bytes = 0; _pending = 0; _started = 0;
        }
        // 清除全部秘密和凭据。Args: 无。Returns: 无。Raises: 无。
        void Wipe() noexcept
        {
            DropDraft(); SecureZeroMemory(_key.data(), _key.size());
            SecureZeroMemory(_receipts.data(), sizeof(_receipts));
            _operations.fill(0);
            _keyReady = false; _tainted = false;
        }
        // 检查单调时钟并过期清理。Args: now毫秒。Returns: 时钟是否有效。Raises: 无。
        bool Tick(uint64_t now) noexcept
        {
            if (now < _last || now > (std::numeric_limits<uint64_t>::max)() - 30000) { Wipe(); _tainted = true; return false; }
            _last = now;
            for (auto& receipt : _receipts)
                if (receipt.active && now >= receipt.expires) SecureZeroMemory(&receipt, sizeof(receipt));

            if (_draft && now - _started >= 30000) { DropDraft(); _tainted = true; }
            bool active = _draft != nullptr;
            for (const auto& receipt : _receipts) active = active || receipt.active;

            if (!active) { SecureZeroMemory(_key.data(), _key.size()); _keyReady = false; }
            return true;
        }
        // 生成本实例内存密钥。Args: 无。Returns: 无。Raises: 系统加密错误。
        void EnsureKey()
        {
            if (!_keyReady) { Check(BCryptGenRandom(nullptr, _key.data(), static_cast<ULONG>(_key.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG)); _keyReady = true; }
        }
        // 初始化带域分隔的HMAC。Args: handle/object摘要状态；domain协议用途。Returns: 无。Raises: 加密错误。
        void Begin(BCRYPT_HASH_HANDLE& handle, std::vector<unsigned char>& object, unsigned char domain)
        {
            EnsureKey(); ULONG length{}, result{};
            Check(BCryptGetProperty(_algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&length), sizeof(length), &result, 0));
            object.resize(length);
            Check(BCryptCreateHash(_algorithm, &handle, object.data(), length, _key.data(), static_cast<ULONG>(_key.size()), 0));
            Check(BCryptHashData(handle, &domain, 1, 0));
        }
        // 编码UTF16标量到UTF8并加入摘要，不保存正文。Args: hash；text暂借span；pending跨chunk代理项；bytes累计。Returns: 编码有效。Raises: 加密错误。
        static bool Feed(BCRYPT_HASH_HANDLE hash, std::u16string_view text, char16_t& pending, size_t& bytes)
        {
            for (const auto unit : text)
            {
                uint32_t scalar = unit;
                if (pending)
                {
                    if (unit < 0xdc00 || unit > 0xdfff) return false;
                    scalar = 0x10000 + ((pending - 0xd800) << 10) + (unit - 0xdc00); pending = 0;
                }
                else if (unit >= 0xd800 && unit <= 0xdbff) { pending = unit; continue; }
                else if ((unit >= 0xdc00 && unit <= 0xdfff) || unit < 0x20 || unit == 0x7f) return false;
                unsigned char encoded[4]{};
                struct EncodedWiper
                {
                    unsigned char (&buffer)[4];
                    // 退出本标量作用域时清零临时数组。Args: 无。Returns: 无。Raises: 无。
                    ~EncodedWiper() noexcept { SecureZeroMemory(buffer, sizeof(buffer)); }
                } wipeEncoded{encoded};
                ULONG size{};
                if (scalar < 0x80) { encoded[0] = static_cast<unsigned char>(scalar); size = 1; }
                else if (scalar < 0x800) { encoded[0] = static_cast<unsigned char>(0xc0 | (scalar >> 6)); encoded[1] = static_cast<unsigned char>(0x80 | (scalar & 63)); size = 2; }
                else if (scalar < 0x10000) { encoded[0] = static_cast<unsigned char>(0xe0 | (scalar >> 12)); encoded[1] = static_cast<unsigned char>(0x80 | ((scalar >> 6) & 63)); encoded[2] = static_cast<unsigned char>(0x80 | (scalar & 63)); size = 3; }
                else { encoded[0] = static_cast<unsigned char>(0xf0 | (scalar >> 18)); encoded[1] = static_cast<unsigned char>(0x80 | ((scalar >> 12) & 63)); encoded[2] = static_cast<unsigned char>(0x80 | ((scalar >> 6) & 63)); encoded[3] = static_cast<unsigned char>(0x80 | (scalar & 63)); size = 4; }
                bytes += size;
                if (bytes > 4096) return false;
                Check(BCryptHashData(hash, encoded, size, 0));
            }
            return true;
        }
        // 常量时间比较固定摘要。Args: 两摘要。Returns: 是否相等。Raises: 无。
        static bool Equal(const Digest& left, const Digest& right) noexcept
        {
            unsigned char diff{}; for (size_t i = 0; i < left.size(); ++i) diff |= left[i] ^ right[i]; return diff == 0;
        }
    public:
        // 固定实例作用域，不允许原地重绑。Args: scope宿主提供的完整身份。Returns: 新对象。Raises: BCrypt不可用。
        explicit DockInputEvidence(InputEvidenceScope scope, bool pendingNative = false) : _scope{std::move(scope)}, _pendingNative{pendingNative && _scope.nativeSessionId.empty()}
        { Check(BCryptGenRandom(nullptr, _identityKey.data(), static_cast<ULONG>(_identityKey.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG)); Check(BCryptOpenAlgorithmProvider(&_algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG)); }
        // 销毁并清零，不写盘或日志。Args: 无。Returns: 无。Raises: 无。
        ~DockInputEvidence() { SecureZeroMemory(_identityKey.data(), sizeof(_identityKey)); SecureZeroMemory(_acceptedMessages.data(), sizeof(_acceptedMessages)); Wipe(); if (_algorithm) BCryptCloseAlgorithmProvider(_algorithm, 0); }
        DockInputEvidence(const DockInputEvidence&) = delete;
        DockInputEvidence& operator=(const DockInputEvidence&) = delete;
        // 切换记忆代际；关闭后不处理输入。Args: enabled；now单调毫秒。Returns: 无。Raises: 无。
        void SetMemoryEnabled(bool enabled, uint64_t now)
        { std::lock_guard lock{_gate}; Wipe(); _last = now; _enabled = enabled && _alive && Valid(); }
        // 清除本范围临时证据并轮换后续密钥。Args: now毫秒。Returns: 无。Raises: 无。
        void Reset(uint64_t now) { std::lock_guard lock{_gate}; Wipe(); _last = now; }
        // 供宿主短时定时调度清理空闲过期状态；纯状态模块本身不启动线程。
        // Args: now单调毫秒。Returns: 无。Raises: 无。
        void Expire(uint64_t now) { std::lock_guard lock{_gate}; Tick(now); }
        // 根进程退出永久关闭此实例。Args: 无。Returns: 无。Raises: 无。
        void RootExited() { std::lock_guard lock{_gate}; _alive = false; _enabled = false; Wipe(); SecureZeroMemory(_identityKey.data(),sizeof(_identityKey)); SecureZeroMemory(_acceptedMessages.data(),sizeof(_acceptedMessages)); }
        // 永久关闭实例并清理敏感状态。Args: 无。Returns: 无。Raises: 无。
        void Dispose() { RootExited(); }
        // 仅宿主验证的首次正式metadata可补全native身份；不重设代次、截止时间或原票据。
        // Args: bound完整身份；hostVerified宿主验证结果；now单调时间。Returns: 是否首次绑定。Raises: 无。
        bool BindNativeOnce(const InputEvidenceScope& bound, bool hostVerified, uint64_t now)
        {
            std::lock_guard lock{_gate};
            if (!_enabled || !_alive || !Tick(now) || !_pendingNative || !hostVerified) return false;
            auto expected = _scope; expected.nativeSessionId = bound.nativeSessionId;
            if (bound.nativeSessionId.empty() || bound.nativeSessionId.size()>512 || expected != bound)
            { _alive=false; _enabled=false; Wipe(); return false; }
            _scope.nativeSessionId=bound.nativeSessionId; _pendingNative=false; return true;
        }
        // 生产接线必须使用本接口暂定摘要，后由实际连接完成确认；不保存字符span。
        // Args: origin/text输入；sequence严格递增操作；submit提交；now时间。Returns: 无。Raises: 无。
        void Provisional(InputEvidenceOrigin origin, std::u16string_view text, uint64_t sequence, bool submit, uint64_t now)
        {
            std::lock_guard lock{_gate}; if (!_enabled || !_alive || !Tick(now)) return;
            uint64_t* slot{}; for(auto& operation:_operations) if(!operation){slot=&operation;break;}
            if(!sequence || sequence<=_lastOperation || !slot){Wipe();_tainted=true;return;}
            _lastOperation=sequence; *slot=sequence;
            Append(origin,text,now); if(submit){_submitSequence=sequence;Submit(now);_submitSequence=0;}
        }
        // 只有完整成功写入才能确认；Core无异常返回不能作为此参数的依据。
        // Args: sequence原操作；now时间。Returns: 无。Raises: 无。
        void Confirm(uint64_t sequence, uint64_t now)
        { std::lock_guard lock{_gate}; if(!_enabled||!_alive||!Tick(now))return; for(auto& operation:_operations)if(operation==sequence)operation=0; }
        // 写失败、部分写或取消撤销全部候选；迟到confirm不能恢复。
        // Args: sequence原操作；now时间。Returns: 无。Raises: 无。
        void Abort(uint64_t sequence, uint64_t now)
        { std::lock_guard lock{_gate}; if(!Tick(now))return; for(const auto operation:_operations)if(operation&&operation==sequence){Wipe();_tainted=true;break;} }

        // 已完成输入兼容/测试辅助API；未来生产必须调用Provisional与实际完成确认，正文只暂借。Args: origin；text；now。Returns: 无。Raises: 无，错误使证据失效。
        void Append(InputEvidenceOrigin origin, std::u16string_view text, uint64_t now)
        {
            std::lock_guard lock{_gate}; if (!_enabled || !_alive || !Tick(now)) return;
            if (origin != InputEvidenceOrigin::DirectKeyboard) { DropDraft(); _tainted = true; return; }
            if (_tainted || text.empty()) return;
            try
            {
                if (!_draft) { Begin(_draft, _hashObject, 1); _started = now; }
                if (!Feed(_draft, text, _pending, _bytes)) { DropDraft(); _tainted = true; }
            }
            catch (...) { Wipe(); _tainted = true; }
        }
        // Enter只形成候选，不代表CLI已接受聊天。Args: now毫秒。Returns: 无。Raises: 无。
        void Submit(uint64_t now)
        {
            std::lock_guard lock{_gate}; if (!_enabled || !_alive || !Tick(now)) return;
            if (_tainted || !_draft || !_bytes || _pending) { DropDraft(); _tainted = false; return; }
            try
            {
                for (auto& receipt : _receipts) if (!receipt.active)
                {
                    Check(BCryptFinishHash(_draft, receipt.text.data(), static_cast<ULONG>(receipt.text.size()), 0));
                    receipt.active = true; receipt.submitSequence=_submitSequence; receipt.expires = now + 10000; DropDraft(); return;
                }
                // 文本槽过载不能删除仍在有效期内的已接受消息防重放账本。
                DropDraft(); SecureZeroMemory(_receipts.data(), sizeof(_receipts)); _tainted = true;
            }
            catch (...) { Wipe(); _tainted = true; }
        }
        // 生产入口要求宿主证明提交先于正式接受；不由正文或本地抵达时间猜顺序。
        // Args: scope/message身份；final/qualified来源验证；text正文；now时间；frontier提交序号。
        // Returns: 已完成直接输入来源或Unknown。Raises: 无。
        InputEvidenceResult MatchConfirmed(const InputEvidenceScope& scope, std::string_view messageId, uint64_t revision,
            bool final, bool qualified, std::u16string_view text, uint64_t now, uint64_t frontier)
        { if(!frontier)return InputEvidenceResult::Unknown; return Match(scope,messageId,revision,final,qualified,text,now,frontier); }
        // 已完成输入兼容匹配；生产必须使用MatchConfirmed，不认定事实/个人属性。
        // Args: scope全身份；messageId/revision原生身份；final/qualified宿主来源验证；text正式正文；now。
        // Returns: 一次性直接输入来源或Unknown。Raises: 无。
        InputEvidenceResult Match(const InputEvidenceScope& scope, std::string_view messageId, uint64_t revision,
            bool final, bool readOnlyUserSourceQualified, std::u16string_view text, uint64_t now, uint64_t acceptedAfterOperation = 0)
        {
            std::lock_guard lock{_gate};
            if (!_enabled || !_alive || !Tick(now) || _pendingNative || scope != _scope || !final || !readOnlyUserSourceQualified ||
                messageId.empty() || messageId.size() > 512 || !revision || !_keyReady) return InputEvidenceResult::Unknown;
            for(const auto operation:_operations) if(operation)return InputEvidenceResult::Unknown;
            Digest digest{}, identity{}; BCRYPT_HASH_HANDLE hash{}; std::vector<unsigned char> object;
            const auto cleanup = [&] { if (hash) BCryptDestroyHash(hash); hash = nullptr; if (!object.empty()) SecureZeroMemory(object.data(), object.size()); };
            try
            {
                Begin(hash, object, 1); char16_t pending{}; size_t bytes{};
                const bool valid = Feed(hash, text, pending, bytes) && !pending && bytes;
                if (!valid) { cleanup(); return InputEvidenceResult::Unknown; }
                Check(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0)); cleanup();
                ULONG identityLength{}, identityResult{};
                Check(BCryptGetProperty(_algorithm,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&identityLength),sizeof(identityLength),&identityResult,0));
                object.resize(identityLength);
                Check(BCryptCreateHash(_algorithm,&hash,object.data(),identityLength,_identityKey.data(),static_cast<ULONG>(_identityKey.size()),0));
                unsigned char identityDomain=2;Check(BCryptHashData(hash,&identityDomain,1,0));
                Check(BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(messageId.data())), static_cast<ULONG>(messageId.size()), 0));
                Check(BCryptFinishHash(hash, identity.data(), static_cast<ULONG>(identity.size()), 0)); cleanup();
                size_t matches{}; Receipt* candidate{}; bool replay{};
                MessageBinding* vacant{};
                for (auto& binding : _acceptedMessages)
                {
                    if (binding.active && Equal(binding.identity, identity)) replay = true;
                    if (!binding.active && !vacant) vacant = &binding;
                }
                for (auto& receipt : _receipts) if (receipt.active)
                {
                    if (Equal(receipt.text, digest) && (!acceptedAfterOperation || (receipt.submitSequence && receipt.submitSequence<=acceptedAfterOperation))) { ++matches; candidate = &receipt; }
                }
                const bool accepted = !replay && vacant && matches == 1 && candidate && !candidate->used;
                // 拒绝或歧义只耗用文本候选，绝不迁移已接受消息的身份账本。
                for (auto& receipt : _receipts) if (receipt.active && Equal(receipt.text, digest))
                    receipt.used = true;
                if (accepted)
                {
                    vacant->identity = identity; vacant->expires = now + 10000; vacant->active = true;
                }
                SecureZeroMemory(digest.data(), digest.size()); SecureZeroMemory(identity.data(), identity.size());
                return accepted ? InputEvidenceResult::VerifiedDirectOrigin : InputEvidenceResult::Unknown;
            }
            catch (...) { cleanup(); SecureZeroMemory(digest.data(), digest.size()); SecureZeroMemory(identity.data(), identity.size()); Wipe(); return InputEvidenceResult::Unknown; }
        }
    };
}
