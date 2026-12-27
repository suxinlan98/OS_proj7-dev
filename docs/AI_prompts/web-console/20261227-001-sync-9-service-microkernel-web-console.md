# Web 控制台同步 9 服务纯机制微内核架构与全链路回归

- **日期**：2026-12-27
- **作者**：ffbecn
- **工具**：Antigravity CLI
- **模型**：Gemini Neon

## 任务说明

将 `dev/web-console` 分支与 `origin/main`（PR #96–#110 演进后的 9 服务纯机制微内核：`procd`、`timerd`、声明式 `svc_manifest`、用户态 `init` CPIO、64 位 `BLK_SLICE_BADGE`、逻辑 `(dev_id, region)` `dev_map`/`dev_ctl`、`consoled` 零反向能力、用户态 `ps` 取代 `procdump` 与 9/9 内核 ELF 门禁）完成同步并全面升级 Web 控制台，在提交前完成双架构全链路验证：

1. **同步合并 `origin/main` 并清理冲突**：
   - 采用 `origin/main` 最新的 `src/user/srv/init.c`、`src/user/tests/ipcdemo.c` 与 `src/Makefile`（消除自动合并产生的 `_ipcdemo` 重复项），并将 `web/server/qemu-session.ts` 与 `web/src/components/TerminalPane.tsx` 迁移至用户态 `ps`。
2. **服务端与共享目录升级适配 10 核心进程（`init` + 9 服务）与 9/9 ELF 门禁**：
   - `web/shared/protocol.ts` 与 `web/shared/catalog.ts` 新增 `procd`（Tier 105，防杀用户态 TCB）与 `timerd`（Tier 135，0-tick 瞬时自愈叶子定时器）完整元数据、最小权限契约与源码锚点；全面对齐 `dev_map`/`dev_ctl`、`BLK_SLICE_BADGE`、`consoled` 零反向能力、统一事务恢复及 `proc_fork_cfg` 4 能力 `sh` 装配。
   - `web/server/kernel-metrics.ts` 与 `.github/scripts/check_repo.py` 1:1 对齐升级至 9/9 内核 ELF 禁用符号门禁（新增 `procd/initramfs/ipc_kcall` 规则并移除 `procdump` 白名单）。
   - `web/server/qemu-session.ts` 与 `web/server/telemetry-parser.ts` 完善 `procd` 防杀验证、`timerd` 0-tick 自愈、8 可重启服务全员雪崩自愈（`init` + `procd` 幸存）、基于 `ps` 的 `$ ` 提示符同步探测、`vfsd` 静默终端面熔断识别以及 `ps` / `sleep` / `console` 分层逐跳路径推断。
3. **前端 12 节点拓扑、诊断面板、IPC 实验与 8 步导览升级**：
   - 重构 `TopologyGraph.tsx` 为无重叠 12 节点多级 DAG（新增 `procd` T105、`timerd` T135 与 `SYS_timer_ctl` 特权边界通道，移除已废弃的 `consoled → vfsd` 反向链路）。
   - 同步更新 `NodeDeck.tsx`、`BenchmarkView.tsx`、`IpcLabView.tsx`、`TerminalPane.tsx`（31 条分类快捷指令）、`GuideDiagram.tsx`、`guide.ts` 及 `docs/web-console.md`。
4. **提交前全量测试验证**：
   - 通过 `check_repo.py`（9/9 ELF 门禁 0 违规）、`tsc` 双端类型检查、`RUN_LIVE_QEMU=1 npm --prefix web test`（20/20 单元与双架构实机 QEMU 集成测试）、生产 HTTP + WebSocket 端到端实机验证与 `make verify-all`（28/28 双架构 OS 回归全绿）。

## Prompt

### 1. 同步远程仓库并继续优化、提交前充分测试

```text
同步远程仓库，继续优化，在提交之前做足各种测试
```

### 2. 原子提交、推送并检查 PR 冲突

```text
原子提交噢，完成之后Push，再看看PR有没有冲突
```
