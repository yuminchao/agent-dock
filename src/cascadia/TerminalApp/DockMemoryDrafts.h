#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>

namespace agent_dock::memory_ui
{
    struct DraftRecord
    {
        std::string content;
        const std::string baseline;
        const uint64_t version;
    };

    // 草稿内容可继续编辑，首次创建时的基础正文和 CAS 版本不可变。
    class DraftStore
    {
    public:
        // 保存用户编辑；已有草稿绝不借重新读取的磁盘版本提升权限。
        // Args: scope/name: 精确文件；content: 完整稿；baseline/version: 当前读入正文和版本。
        // Returns: 无。 Raises: 内存分配失败。
        void Stash(const std::string& scope, const std::string& name, std::string content, std::string baseline, uint64_t version)
        {
            const auto key = std::make_pair(scope,name);
            const auto existing = _drafts.find(key);
            if (existing != _drafts.end())
            {
                existing->second.content = std::move(content);
                return;
            }
            if (content != baseline) _drafts.emplace(key,DraftRecord{std::move(content),std::move(baseline),version});
        }
        // 按准确范围和文件读取草稿。 Args: scope/name: 文件。 Returns: 草稿或空。 Raises: 无。
        const DraftRecord* Find(const std::string& scope, const std::string& name) const
        {
            const auto it = _drafts.find({scope,name});
            return it == _drafts.end() ? nullptr : &it->second;
        }
        // 仅明确丢弃或成功提交后移除草稿。 Args: scope/name: 文件。 Returns: 无。 Raises: 无。
        void Forget(const std::string& scope, const std::string& name) { _drafts.erase({scope,name}); }
        // 检查关闭前仍需处理的草稿。 Args: 无。 Returns: 是否为空。 Raises: 无。
        bool Empty() const noexcept { return _drafts.empty(); }
    private:
        std::map<std::pair<std::string,std::string>,DraftRecord> _drafts;
    };
}
