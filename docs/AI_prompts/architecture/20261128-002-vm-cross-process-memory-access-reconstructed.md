# 跨进程内存访问

- **日期**：2026-11-28
- **作者**：suxinlan
- **工具**：Claude Code
- **模型**：DeepSeek-V4.1-Flash

## 任务说明

针对 IPC 跨进程数据传递所需的 VM 能力，分析并补充 owner-scoped copy/fault 与 no-fault 用户访问接口，同时检查映射失败清理、权限控制以及 RISC-V/LoongArch 行为。本文件为执行记录还原稿，相关原始 Prompt 记录见 `architecture/20261128-001-vm-owner-scoped-copy-and-fault-apis.md`；对应提交 `055bd33`。

## Prompt

````text
IPC要在不同进程之间传数据，但现在VM这边好像还缺少一些基础能力，你看看目前的接口够不够用。
````

````text
是不是应该补充专门用于跨进程访问内存的接口？你先分析一下怎么设计比较合适。
````

````text
那就按这个方向补上吧，尽量控制修改范围，不要顺手改其他不相关的地方。
````

````text
改完之后再检查一下，尤其是映射失败时的清理、权限和不同架构下的处理有没有问题。
````
