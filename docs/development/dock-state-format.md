# 工作台登记文件版本一

本文件规定 DockStore 登记 JSON，不保存聊天正文、模型上下文或凭据。长期记忆与 SQLite 聊天历史使用各自存储。

根对象为 `version: 1`、`workspaces`、`clients`、`sessions` 三个数组。所有文字使用 UTF-8；数组中的字段如下。

| 数组 | 字段 |
| --- | --- |
| workspaces | id、name、path：字符串；volume：无符号64位卷标识；fileId：32位小写十六进制的目录文件身份 |
| clients | id、workspaceId、executable、distribution：字符串；kind：整数 |
| sessions | id、workspaceId、clientId、name、nativeId：字符串；state：整数；archived：布尔 |

kind 固定为 Codex=0、ClaudeCode=1、OpenCode=2、Pi=3、Dsh=4；state 固定为 Starting=0、Running=1、Exited=2、Failed=3。不得因界面语言变化或枚举显示顺序改变磁盘语义。clientId 为空表示普通终端，distribution 为空表示 Windows 原生客户端。

保存时完整序列化快照，最多16 MiB；在目标同目录创建随机临时文件，写全并同步后，已有目标通过 ReplaceFileW 替换，首次保存通过 MoveFileExW 建立目标。失败不会主动删除原目标，临时文件自动清理；目标被其他程序拒绝共享删除时返回保存错误。父目录由宿主先行准备，Save 不隐式创建目录，也不修改内存。

目录文件身份与路径同时记录，构造时加载保持稳定 ID 和别名去重，不要求离线项目此刻存在。加载校验版本、字段类型、各类身份唯一性、目录身份唯一性与跨项目绑定；项目／客户端／会话的 ID 命名空间彼此独立。拒绝重复 JSON 键、尾部垃圾、非法 UTF-8、超限文件及归档活动状态，原文件保持不变。数字字段要求 JSON 整数类型，不将 `1.0` 等实数值当整数接受。

Starting／Running 在加载后转为 Exited，不将磁盘状态解释为原进程仍存活；此转换不自动写回文件。缺失状态文件或空路径构造为空内存模型，空路径 Save 仍拒绝。调用方负责在界面变更后调用 Save；此模块尚未接入实际应用启动，不能据此宣称完整应用重启恢复已验收。
