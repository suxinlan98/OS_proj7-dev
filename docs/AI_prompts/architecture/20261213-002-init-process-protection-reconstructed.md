# init 进程保护

- **日期**：2026-12-13
- **作者**：suxinlan
- **工具**：Claude Code
- **模型**：DeepSeek-V4.1-Flash

## 任务说明

修复普通用户可通过 `kill(1)` 终止 init 导致系统 panic 的问题，在内核 kill 处理路径加入最小保护，并补充回归测试确认普通进程 kill 语义不受影响。本文件为执行记录还原稿，相关原始 Prompt 记录见 `architecture/20261213-001-init-process-kill-protection.md`；对应提交 `ecbb855`。

## Prompt

````text
我发现普通用户好像可以通过kill(1)把init杀掉，这样应该会导致系统出问题吧？
````

````text
这个限制是不是直接在内核处理kill的地方加就够了？尽量不要引入太多额外逻辑。
````

````text
改完之后补一下测试，确认普通用户不能杀init，但是其他进程还是可以正常kill。
````
