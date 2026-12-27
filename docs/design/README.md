# AI 辅助的 xv6 微内核化重构——系统设计方案

本目录包含系统设计方案的 Markdown 正文、Word 文档、系统机制图及双架构性能与体量对比图表与数据文件（已随终版 9 服务微内核提交 `d1df3cb` 与 2026-12-27 实测基准完成同步收口）。

## 文件结构

- `design-proposal.md`：完整可编辑 Markdown 正文，包含目录链接和全部图表引用。
- `design-proposal-v0.3.docx`：对应的 Word 可编辑版，已嵌入全部图表。
- `figures/fig01` 至 `figures/fig10`：10 张系统机制示意图。
- `figures/chart01` 至 `figures/chart05`：5 张双架构性能与内核静态规模演进图（提供 PNG 与 SVG，覆盖宏内核基线 `c4efc2f`、7 服务同步阶段 `7f7be24` 与 9 服务异步终版 `d1df3cb`）。
- `figures/historical_benchmark_data.csv`：性能与体量图表的数据、单位和出处索引。

## 10 张机制图

1. 系统总体架构
2. 用户态服务拓扑与 Tier 关系
3. 服务启动与初始 Capability 注入
4. 同步 IPC 请求与回复生命周期
5. Capability 权限模型与能力引用
6. Memory Grant 与 `mm_lock`
7. `AsyncCall` 请求、完成回收与取消
8. 用户态文件服务与内部异步 I/O 流水线
9. Console TX 低水位背压
10. 服务生命周期与故障恢复边界

## 5 张数据图

1. `vfsbench` 双架构文件读写总耗时对比
2. `usertests -q` 双架构综合回归耗时对比
3. 冷启动至 Shell 耗时对比
4. 内核 C/ASM 源码规模演进
5. 内核 `.text` 代码段大小演进

数据图源自仓库 [`docs/benchmark.md`](../benchmark.md)（2026-12-27 终版实测提交 `d1df3cb` 对照宏内核基线 `c4efc2f` 与阶段快照 `7f7be24`），具体测试环境与复现命令见该基准报告。
