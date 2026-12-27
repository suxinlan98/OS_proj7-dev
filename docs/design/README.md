# AI 辅助的 xv6 微内核化重构——系统设计方案

本目录包含系统设计方案的 Markdown 正文、Word 文档、10 张系统机制图及 5 张双架构性能与体量对比图表与数据文件。

## 文件结构

- `design-proposal.md`：完整可编辑 Markdown 正文，包含目录链接和全部图表引用。
- `design-proposal.docx`：对应的 Word 可编辑版，已嵌入全部图表。
- `figures/fig01` 至 `figures/fig10`：10 张系统机制示意图（已同步至 9 服务微内核与 `CREATED`/`FROZEN` 预启动装配、动态 `kpool`、Console 异步解耦及分级恢复边界）。
- `figures/chart01` 至 `figures/chart05`：5 张双架构性能与内核静态规模对比图（提供 PNG 与 SVG，对比宏内核基线 `c4efc2f` 与微内核 `d1df3cb`）。
- `figures/historical_benchmark_data.csv`：性能与体量图表的数据、单位和出处索引。

## 10 张机制图

1. 系统总体架构
2. 用户态 9 服务拓扑与 Tier 关系
3. 服务冷装配与预启动最小权限注入
4. 同步 IPC 请求与回复生命周期
5. Capability 权限模型与能力引用
6. Memory Grant 与 `mm_lock`
7. `AsyncCall` 请求提交、完成回收与取消
8. 用户态文件服务与内部异步 I/O 流水线
9. Console 异步解耦：分层通知与低水位背压
10. 服务生命周期与分级故障恢复边界

## 5 张数据图

1. `vfsbench` 双架构文件读写总耗时对比
2. `usertests -q` 双架构综合回归耗时对比
3. 冷启动至 Shell 耗时对比
4. 内核 C/ASM 源码规模对比
5. 内核 `.text` 代码段大小对比

数据图源自仓库 [`docs/benchmark.md`](../benchmark.md)（2026-12-27 实测提交 `d1df3cb` 对照宏内核基线 `c4efc2f`），具体测试环境与复现命令见该基准报告。
