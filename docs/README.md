# 文档中心

本索引汇总项目文档、架构说明、AI 辅助开发记录、测试与性能资料、历史归档和官方材料。项目首页见根目录 [README.md](../README.md)。

## 1. 项目文档

| 文档 | 路径 | 说明 |
| :--- | :--- | :--- |
| 系统设计方案（Markdown） | [`design/design-proposal.md`](design/design-proposal.md) | 项目背景、系统架构、IPC 与 Capability、用户态服务、故障恢复、设备资源管理和测试；V0.3 |
| 系统设计方案（Word） | [`design/design-proposal-v0.3.docx`](design/design-proposal-v0.3.docx) | 设计方案 V0.3 的 Word 版本，图片已嵌入 |
| 设计目录与图表说明 | [`design/README.md`](design/README.md) | 设计正文、DOCX、10 张机制图、5 张历史数据图及数据文件说明 |
| 项目开发日志 | [`development-log.md`](development-log.md) | 开发阶段、重要进展、主要问题与解决方法、阶段性测试、团队协作与比赛收获 |
| 优势与创新点分析 | [`innovation-analysis.md`](innovation-analysis.md) | 项目设计特点、工程贡献、与常规实现的差异及证据限制 |
| 答辩 PPT | [`presentation/汇报PPT.pptx`](presentation/汇报PPT.pptx) | 项目答辩与演示文稿 |

## 2. 架构与工程文档

| 文档 | 路径 | 说明 |
| :--- | :--- | :--- |
| 系统架构说明 | [`architecture/README.md`](architecture/README.md) | 微内核分层、服务拓扑、IPC 与 Capability、用户态 VFS 与文件系统、DMA 与中断、服务恢复和后续演进方向 |
| 异步 IPC 与文件系统方案 | [`architecture/async-ipc-and-fs-plan.md`](architecture/async-ipc-and-fs-plan.md) | `AsyncCall` 设计、`bcache`/文件系统服务/`vfsd` 异步化方案与落地记录 |
| Web 控制台方案 | [`web-console.md`](web-console.md) | 宿主机侧 Web/QEMU PTY 演示控制台的设计方案，实现位于 `web/` |
| 开源合规说明 | [`compliance.md`](compliance.md) | 开源许可证体系、上游基线锚点与逐文件第三方来源 |
| 开发与协作规范 | [`../AGENTS.md`](../AGENTS.md) | 验证层级、仓库不变量、Git/Prompt 维护规则与安全边界 |
| 上游 xv6 原始说明 | [`../src/README`](../src/README) | MIT xv6 的原始构建与运行说明 |

## 3. AI 辅助开发

- [AI 辅助开发说明](ai-assisted-development.md)：AI 工具与使用方式、参与环节、人工审查流程和典型开发案例。
- [AI Prompt 归档索引](AI_prompts/README.md)：关键 Prompt 的归档范围、命名规范、记录格式与记录原则。

Prompt 按主题分类存放在 `AI_prompts/` 下：

- [`AI_prompts/architecture/`](AI_prompts/architecture/)：架构与机制设计、迁移和落地记录；
- [`AI_prompts/debugging/`](AI_prompts/debugging/)：缺陷定位、审计整改和排障记录；
- [`AI_prompts/documentation/`](AI_prompts/documentation/)：文档、README 和许可证整理记录；
- [`AI_prompts/web-console/`](AI_prompts/web-console/)：Web 控制台设计、实现与交互记录；
- [`AI_prompts/build/`](AI_prompts/build/)：双架构构建和 CI 环境记录；
- [`AI_prompts/agent-setup/`](AI_prompts/agent-setup/)：Agent 配置和仓库规则记录。

## 4. 测试与性能

- [测试与验证指南](../tests/README.md)：环境自检、静态门禁、双架构测试目标矩阵、并发运行和单套件调试。
- [双架构量化性能基准](benchmark.md)：测试环境、内核静态体量、双架构端到端耗时、专项测试耗时和复现命令；数据为历史性能报告记录。
- [历史性能数据 CSV](design/figures/historical_benchmark_data.csv)：历史性能图的数据、单位和出处索引。对应图表位于 `design/figures/chart01_*` 至 `chart05_*`，每张提供 PNG 和 SVG。

## 5. 历史归档

以下文档对应各自的历史基线或审计快照，用于追溯当时的分析、修复与改造过程。

- [基线审计与重构约束](baseline/README.md)：基线材料目录说明。
- [基线缺陷清单](baseline/bugs.md)：原始基线 57 项缺陷的诊断与修复记录。
- [双架构工程陷阱](baseline/traps.md)：21 项双架构与微内核重构工程陷阱。
- [二次深度审计报告](baseline/新一轮bug清单.md)：提交 `07d59f3` 的二次审计与问题分流记录。
- [问题审计报告](audit/2e9222b_audit.md)：提交 `2e9222b` 的问题审计与整改记录。
- [深度审计与改造方案](audit/c9ecda5_audit_and_refactor_plan.md)：提交 `c9ecda5` 的深度审计与分阶段改造方案。

## 6. 官方材料

`official/` 保存官方赛题、技术方案和章程原件，保持原始文件名：

- [`official/赛题.md`](official/赛题.md)
- [`official/2026年操作系统设计赛技术方案-中西部与华南区域赛-20261010.pdf`](official/2026年操作系统设计赛技术方案-中西部与华南区域赛-20261010.pdf)
- [`official/2026年操作系统设计赛章程-中西部与华南区域赛-20261010.pdf`](official/2026年操作系统设计赛章程-中西部与华南区域赛-20261010.pdf)

## 7. 图示与素材

- [`assets/`](assets/)：README、架构、优势分析和 Web 文档共用的 SVG/PNG 图示。
- [`../web/public/audio/README.md`](../web/public/audio/README.md)：宿主机侧 Web 控制台的 7 段离线中文讲解音频、`narration.json` 及音频规格说明。
