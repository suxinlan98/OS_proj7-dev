# Web 控制台 IPC 机制可视化增强（零内核修改实机实验、分层逐跳接力与节点最小权限契约）

- **日期**：2026-12-26
- **作者**：ffbecn
- **工具**：Antigravity CLI
- **模型**：Gemini Neon

## 任务说明

在严格不修改任何内核源码、不新增任何内核 syscall 的前提下（`src/kernel/**` 与 `src/abi/**` 零改动，双架构 `kernel/kernel` 与 `initramfs.cpio` 字节级不变），围绕 IPC 机制透明化与可实机验真完成三项增强：

1. **轻量用户态 IPC 攻防/对比实验（`ipcdemo` + 视图 `04 IPC 机制实验`）**：新增用户态程序 `src/user/tests/ipcdemo.c`（仅编译进 `fs.img`），调用现有 IPC syscall 实机验证 5 项核心机制——能力与防伪造 Badge 攻防、`EIPC_TOPO` 分层死锁截断与上行 `CAP_N`、零拷贝 `ipc_call_grant` 内存授权边界与回复自动撤销、`AsyncCall` 并发管线（`peak=6`、乱序 Cookie、崩溃 1:1 `EIPC_DEAD`）vs 同步串行对比、内核直连 `ipc_call + ipc_reply_recv` vs 用户态 POSIX `pipe`（2000 轮往返）对比；服务端结合 UART 流式阶段打点记录真实宿主机 `wallMs` 与客机 `uptime()` ticks，前端展示 5 张实机卡片、交互式 SVG 泳道图与实测耗时对比条。
2. **拓扑图分层逐跳接力 IPC 动画**：改造 `inferCommandPulses()` 与 `TopologyGraph.tsx`，将整条链路同步闪烁升级为按微内核分层（`Tier 0 → 110 → 120 → 130 → TCB → 回传 / CAP_N 异步通知`）沿精确折线逐跳推进与回传的动效，在顶部独立示意条实时标注当前跳所经协议层与隔离属性，并明确标注“架构路径示意 · 非抓包”（支持本地重放，绝不虚构假微秒延迟或假抓包）。
3. **节点最小权限契约面板**：在 `NodeDeck` 为全部 10 个拓扑节点补全逐行核对自 `src/user/srv/init.c` 的静态最小权限契约（注入能力表、权限位、分区/代次 Badge、MMIO/IRQ/DMA 授权与显式拒绝项），实时叠加当前真实 `PID` 与重启代次 `Gen N`（含 `vfsd` 对应 `vfs_client_epoch` 与 `shRestartCount`）并支持一键跳转 `init.c` 对应 `launch_*()` 源码。

## Prompt

```text
/plan 目前 Web 控制台能体现微内核的故障隔离和自愈，但 IPC 通信流程和机制还不够直观。我想在不修改内核、不新增内核 syscall 的前提下，

1. 增加 IPC 机制的实机攻防/对比实验：写一个轻量用户态测试程序，调用现有 syscall 实机演示几项核心机制，前端把真实返回结果和耗时做成可视化卡片和泳道图。
2. 优化拓扑图的 IPC 动画：把现在命令触发时整条链路同时闪烁的效果，改成按微内核分层逐跳接力推进和回传，并标注对应的协议层和隔离属性（作为架构调用路径示意，不虚构假延迟或假抓包数据）。
3. 补充节点能力权限面板：点击拓扑图节点时，展示 init.c 中为该服务分配的静态最小权限契约，同时结合当前真实的 PID 和重启代次。
```
