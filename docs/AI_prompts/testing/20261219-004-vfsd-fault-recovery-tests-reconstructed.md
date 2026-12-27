# vfsd 故障恢复测试

- **日期**：2026-12-19
- **作者**：suxinlan
- **工具**：Claude Code
- **模型**：DeepSeek-V4.1-Flash

## 任务说明

仅通过测试补充覆盖真实 vfsd 崩溃恢复：包括请求未处理完时的在途故障隔离，以及 pipe 写满后阻塞 writer 遇到 vfsd 故障的恢复；验证旧 FD 失效和新实例的 pipe、文件操作正常，不修改生产内核、IPC 或 vfsd 行为。本文件为执行记录还原稿，相关原始 Prompt 记录见 `testing/20261219-001-vfsd-inflight-recovery-test.md` 与 `testing/20261219-002-vfsd-blocked-pipe-writer-recovery-test.md`；对应提交 `6bdb931`、`172baf5`。

## Prompt

````text
我想测试一下vfsd突然崩溃的情况，尤其是还有请求没有处理完的时候。
````

````text
再考虑一下pipe写满的情况，如果有进程一直阻塞在写入操作上，vfsd重启之后会怎么样？
````

````text
这次主要是补测试，不要为了测试去修改内核、IPC或者vfsd本身的行为。
````

````text
最后确认一下旧FD失效之后，新实例能不能正常工作，pipe和普通文件操作也都要覆盖到。
````
