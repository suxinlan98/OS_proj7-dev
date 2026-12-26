# 文档中心

本文件是 `docs/` 下唯一的完整文档总索引，维护文档分类、用途、状态、版本锚点和竞赛提交材料映射。项目首页和精选入口见根目录 [README.md](../README.md)。

文档状态使用以下五类，未完成的验证或材料不作提前标记：

- **当前版本**：当前有效的说明；
- **阶段性记录**：仅在指定提交或环境下完成验证；
- **历史材料**：对应某个历史提交或审计快照；
- **待代码冻结**：需要结合最终版本更新；
- **补充材料**：用于解释项目，不直接替代核心交付材料。

## 1. 竞赛核心材料

| 文档 | 路径 | 用途与读者 | 状态与版本锚点 |
| :--- | :--- | :--- | :--- |
| 系统设计方案（Markdown） | [`design/design-proposal.md`](design/design-proposal.md) | 面向评委和开发者：项目背景、系统框架、核心机制设计、测试与展望 | **待代码冻结**；当前为 V0.3 初稿，正文记录实现基线 `26e1b913` |
| 系统设计方案（Word） | [`design/design-proposal-v0.3.docx`](design/design-proposal-v0.3.docx) | 面向需要 Word 版本的使用者：设计方案的可编辑版本，图片已嵌入 | **待代码冻结**；与 Markdown 同源，后续需同步版本和正文更新 |
| 设计目录与图表说明 | [`design/README.md`](design/README.md) | 面向设计文档读者和编辑者：说明正文、DOCX、机制图与历史数据图 | **当前版本**；明确标注图表数据为历史时点 |
| 项目开发日志 | [`development-log.md`](development-log.md) | 面向评委和团队：开发阶段、重要进展、主要问题与解决方法、阶段性测试、团队协作和比赛收获 | **阶段性记录**；引用主线 `6a8cea4`、原开发基线 `26e1b91`，阶段性测试对应提交 `0346778` |
| AI 辅助开发说明 | [`ai-assisted-development.md`](ai-assisted-development.md) | 面向评委和开发者：AI 工具使用方式、参与环节、人工审查和典型案例 | **当前版本**；说明性材料，归档记录以 `AI_prompts/` 实际内容为准 |
| AI Prompt 归档索引 | [`AI_prompts/README.md`](AI_prompts/README.md) | 面向评委和开发者：归档范围、分类、命名规范、记录格式和记录原则 | **当前版本**；各 Prompt 记录按日期归档，详见第 4 节 |
| 答辩 PPT | [`presentation/汇报PPT.pptx`](presentation/汇报PPT.pptx) | 面向评委：项目答辩和演示材料 | **待代码冻结**；页面目标提交为 `0346778`，最终答辩前需同步最终版本 |
| 官方赛题 | [`official/赛题.md`](official/赛题.md) | 面向评委和团队：赛题背景、任务、特征和评审要点 | **当前版本**（官方原件）；保留原始内容 |
| 官方技术方案 | [`official/2026年操作系统设计赛技术方案-中西部与华南区域赛-20261010.pdf`](official/2026年操作系统设计赛技术方案-中西部与华南区域赛-20261010.pdf) | 面向团队：评分细则、文档要求、AI 工具说明、演示视频和合规要求 | **当前版本**（官方原件） |
| 官方章程 | [`official/2026年操作系统设计赛章程-中西部与华南区域赛-20261010.pdf`](official/2026年操作系统设计赛章程-中西部与华南区域赛-20261010.pdf) | 面向团队：比赛章程和规则原件 | **当前版本**（官方原件） |

> 开发日志的六个阶段是事后回溯归纳，不是项目启动时制定的正式开发计划。正式开发计划尚未形成独立材料。

## 2. 竞赛辅助材料

| 文档/目录 | 路径 | 用途与读者 | 状态与版本锚点 |
| :--- | :--- | :--- | :--- |
| 优势与创新点分析 | [`innovation-analysis.md`](innovation-analysis.md) | 面向评委：成熟技术与本项目差异、设计特点、工程贡献、实现证据与验证边界 | **待代码冻结**；当前快照 `80efa3c`（main），文档自身声明未执行构建、静态检查或 QEMU 验证；保留独立文档，之后按最终版本更新证据 |
| 双架构量化性能基准 | [`benchmark.md`](benchmark.md) | 面向评委和开发者：静态规模、端到端耗时、专项测试耗时与复现方式 | **历史材料**；对比宏内核基线 `c4efc2f` 与微内核报告版本 `7f7be24`（2026-12-22），不代表最新 `origin/main` 的重新实测 |
| Web 控制台方案 | [`web-console.md`](web-console.md) | 面向评委和开发者：宿主机侧 Web/QEMU PTY 演示工具的设计方案 | **当前版本**；属于宿主机侧演示工具，不是 Guest 内核或常驻服务；实现位于 `../web/` |
| 开源合规说明 | [`compliance.md`](compliance.md) | 面向评委和使用者：开源许可证体系、上游来源和逐目录/文件来源 | **当前版本**；新增或移除第三方文件后需核对 |
| 图示与演示素材 | [`assets/`](assets/) | 面向 README、架构、优势和 Web 文档读者：共享 SVG/PNG 图示 | **补充材料**；各文档通过相对路径引用 |
| 离线语音素材说明 | [`../web/public/audio/README.md`](../web/public/audio/README.md) | 面向 Web 演示维护者：7 段离线中文语音、`narration.json` 和生成/降级说明 | **补充材料**；属于宿主机侧演示资产，不是 Guest 服务 |

## 3. 系统架构与工程技术资料

| 文档/目录 | 路径 | 用途与读者 | 状态与版本锚点 |
| :--- | :--- | :--- | :--- |
| 系统架构说明 | [`architecture/README.md`](architecture/README.md) | 面向开发者和评委：微内核分层、服务拓扑、IPC/Capability、DMA 和服务恢复机制 | **当前版本**；工程架构说明 |
| 异步 IPC 与文件系统方案记录 | [`architecture/async-ipc-and-fs-plan.md`](architecture/async-ipc-and-fs-plan.md) | 面向开发者：AsyncCall 设计、bcache/fsd/vfsd 异步化和落地验证清单 | **阶段性记录**；方案与 `feat/async-ipc-and-fs` 实现记录相关 |
| 基线材料目录说明 | [`baseline/README.md`](baseline/README.md) | 面向开发者和评委：基线缺陷、陷阱和历史快照的入口 | **历史材料**；对应历史基线阶段 |
| 基线缺陷清单 | [`baseline/bugs.md`](baseline/bugs.md) | 面向开发者：历史基线缺陷诊断、修复记录和修复顺序 | **历史材料**；不是当前 HEAD 的缺陷状态 |
| 双架构工程陷阱 | [`baseline/traps.md`](baseline/traps.md) | 面向开发者：双架构和微内核重构工程陷阱及检查清单 | **历史材料**；保留历史工程经验 |
| 二次深度审计报告 | [`baseline/新一轮bug清单.md`](baseline/新一轮bug清单.md) | 面向开发者：历史二次审计统计、分流和 AUD 记录 | **历史材料**；文件名保留原始归档名称 |
| 问题审计报告 | [`audit/2e9222b_audit.md`](audit/2e9222b_audit.md) | 面向开发者：历史提交 `2e9222b` 对应的问题审计 | **历史材料** |
| 深度审计与改造方案 | [`audit/c9ecda5_audit_and_refactor_plan.md`](audit/c9ecda5_audit_and_refactor_plan.md) | 面向开发者：历史提交 `c9ecda5` 对应的审计、分阶段方案和验证门禁 | **历史材料** |
| 测试与验证指南 | [`../tests/README.md`](../tests/README.md) | 面向开发者和评委：测试入口、套件矩阵、并发运行和单套件调试（实际位于仓库根目录 `tests/`） | **当前版本**；具体测试命令和套件范围以该文件为准 |
| 开发与协作规范 | [`../AGENTS.md`](../AGENTS.md) | 面向开发者：验证层级、仓库不变量、Git/Prompt 维护规则和安全边界 | **当前版本** |
| 上游 xv6 原始说明 | [`../src/README`](../src/README) | 面向开发者：MIT xv6 原始构建和运行说明 | **历史材料**；不代表本项目微内核架构 |

## 4. AI 辅助开发与 Prompt

- [AI 辅助开发说明](ai-assisted-development.md)：说明 AI 工具、参与环节、人工审查、典型开发案例和证据边界。
- [AI Prompt 归档索引](AI_prompts/README.md)：说明归档范围、命名规范（`YYYYMMDD-NNN-brief-description.md`）、记录格式和记录原则。
- 分类目录：
  - [`AI_prompts/architecture/`](AI_prompts/architecture/)：架构与机制设计、迁移和落地记录；
  - [`AI_prompts/debugging/`](AI_prompts/debugging/)：缺陷定位、审计整改和排障记录；
  - [`AI_prompts/documentation/`](AI_prompts/documentation/)：文档、README 和许可证整理记录；
  - [`AI_prompts/web-console/`](AI_prompts/web-console/)：Web 控制台设计、实现和交互记录；
  - [`AI_prompts/build/`](AI_prompts/build/)：双架构构建和 CI 环境记录；
  - [`AI_prompts/agent-setup/`](AI_prompts/agent-setup/)：Agent 配置和仓库规则记录。

Prompt 归档用于保留工程上有价值的交互脉络，不是完整对话记录或工具调用统计；具体记录逐份保存在各分类目录。

## 5. 测试与性能资料

- [测试与验证指南](../tests/README.md)：测试命令、28 项目标矩阵、并发调度和单架构运行入口。`tests/` 目录包含 13 个测试套件目录，`crash` 套件由 `src/test-xv6.py` 驱动；具体命令和套件说明以该指南为准，本文不重复维护矩阵。
- [双架构量化性能基准](benchmark.md)：性能测量环境、静态体量、运行时数据与复现命令；当前数据为历史时点 `c4efc2f` vs `7f7be24`（2026-12-22）。
- [设计目录与图表说明](design/README.md)：设计图的组织方式。
- [历史性能数据 CSV](design/figures/historical_benchmark_data.csv)：历史图表的数据、单位和出处索引。
- 历史性能图表位于 `design/figures/chart01_*` 至 `chart05_*`，包括 PNG/SVG；这些图表是历史数据的可视化，不应解释为最新主线性能复测。
- 当前仓库尚未形成最终的完整系统测试报告；`docs/development-log.md` 和 `presentation/汇报PPT.pptx` 中的测试记录为阶段性记录，详见 `tests/README.md` 和开发日志。

## 6. 官方材料与历史档案

- `official/`：保存官方赛题、技术方案和章程原件，文件保持原始名称：
  - [`official/赛题.md`](official/赛题.md)
  - [`official/2026年操作系统设计赛技术方案-中西部与华南区域赛-20261010.pdf`](official/2026年操作系统设计赛技术方案-中西部与华南区域赛-20261010.pdf)
  - [`official/2026年操作系统设计赛章程-中西部与华南区域赛-20261010.pdf`](official/2026年操作系统设计赛章程-中西部与华南区域赛-20261010.pdf)
- `baseline/`：保存基线缺陷清单、工程陷阱和历史二次审计报告，属于**历史材料**；其中缺陷状态和修复结论对应各自历史基线，不代表当前最新代码状态。
- `audit/`：保存历史源码审计和改造方案，属于**历史材料**；用于追溯问题发现、分流和解决过程。
- 最终测试报告、演示视频和最终提交清单尚未在仓库中形成；相关状态见第 7 节。

## 7. 竞赛提交材料检查清单

### 7.1 建议的十项内容

| 建议项 | 当前承载材料 | 状态与说明 |
| :--- | :--- | :--- |
| 1. 目标描述 | 根 [`README.md`](../README.md)、[设计方案](design/design-proposal.md) 第 1 章、[开发日志](development-log.md) 第一章、[答辩 PPT](presentation/汇报PPT.pptx) 第 3 页 | 已存在；最终目标范围、功能数量和性能结论待代码冻结同步 |
| 2. 题目分析与相关资料调研 | [设计方案](design/design-proposal.md) 第 1.1–1.3 节、[官方赛题](official/赛题.md)、官方技术方案 PDF、[优势与创新点分析](innovation-analysis.md) 第 4 节 | 已存在初稿；独立调研综述和同类项目比较待进一步补充和核对来源 |
| 3. 系统框架设计 | [设计方案](design/design-proposal.md)、[设计方案 DOCX](design/design-proposal-v0.3.docx)、`design/figures/`、[系统架构说明](architecture/README.md)、[答辩 PPT](presentation/汇报PPT.pptx) 第 4–9 页、[优势与创新点分析](innovation-analysis.md) | 已存在；待代码冻结后同步最终基线、源码路径、模块职责和测试覆盖 |
| 4. 开发计划 | [开发日志](development-log.md) 第一章阶段表、[Web 控制台方案](web-console.md) 中的分阶段实施计划 | 开发日志六个阶段是**事后回溯归纳，不是正式开发计划**；面向全项目的正式开发计划待补充；Web 控制台计划只覆盖宿主机演示工具 |
| 5. 比赛重要进展 | [开发日志](development-log.md) 第一章、[答辩 PPT](presentation/汇报PPT.pptx) 第 12–13 页、根 README 核心亮点 | 已存在阶段性记录；最终提交、PR/CI 记录和最终进展待代码冻结后更新 |
| 6. 系统测试情况 | [测试与验证指南](../tests/README.md)、[开发日志](development-log.md) 第三章、[答辩 PPT](presentation/汇报PPT.pptx) 第 11、13 页、[性能基准](benchmark.md)、[设计方案](design/design-proposal.md) 第 3 章 | 已存在阶段性/历史材料；最终完整测试报告**尚未完成**，待代码冻结后补充；不得把测试目标数量写成当前 HEAD 已全部通过 |
| 7. 主要问题与解决方法 | [开发日志](development-log.md) 第二章、[基线缺陷与陷阱](baseline/README.md)、[审计报告](audit/2e9222b_audit.md)、[深度审计方案](audit/c9ecda5_audit_and_refactor_plan.md)、AI Prompt 的 `debugging/` 记录、[优势与创新点分析](innovation-analysis.md) 第 3 节 | 已存在多份材料；面向评委的精简案例汇总待补充；baseline/audit 为历史快照，不能直接当作当前代码状态 |
| 8. 分工与协作 | [开发日志](development-log.md) 第四章、[AI 辅助开发说明](ai-assisted-development.md)、[AGENTS.md](../AGENTS.md)、[答辩 PPT](presentation/汇报PPT.pptx) 团队页 | 已存在基础记录；完整协作说明待补充；团队**没有预先约定固定职能分工**，不得虚构负责人 |
| 9. 仓库目录与文件描述 | 根 [README.md](../README.md) 仓库结构、本文档、[测试指南](../tests/README.md)、`AGENTS.md`、[设计方案](design/design-proposal.md) 附录 | 已存在当前索引；待代码冻结后同步最终文件、目录和脚本入口 |
| 10. 比赛收获 | [开发日志](development-log.md) 第五章、[答辩 PPT](presentation/汇报PPT.pptx) 总结页、[优势与创新点分析](innovation-analysis.md) 总结 | 已存在初稿；最终结果、团队反思和演示效果待代码冻结或补充 |

### 7.2 官方技术方案的额外要求

| 额外要求 | 当前承载材料 | 状态与说明 |
| :--- | :--- | :--- |
| AI 工具说明和关键 Prompt | [AI 辅助开发说明](ai-assisted-development.md)、[AI Prompt 归档索引](AI_prompts/README.md) 及六个分类目录 | 已存在；关键 Prompt 按归档规范保存；统计口径和最终归档数量待后续核对 |
| 演示视频及分享链接 | 当前未发现演示视频文件，根 README 尚未提供分享链接 | **待补充**；按官方技术方案要求上传视频并将分享链接放到仓库 README |
| 功能、性能和创新性分析 | [设计方案](design/design-proposal.md)、[性能基准](benchmark.md)、[优势与创新点分析](innovation-analysis.md) | 已存在；性能数据和设计图表目前属于历史时点，待代码冻结后复测和更新 |
| 同类项目比较 | [优势与创新点分析](innovation-analysis.md) 第 4 节、[设计方案](design/design-proposal.md) 第 1.3 节 | 已存在初稿；来源、比较维度和最终结论待后续补充核对 |
| 第三方来源和许可证说明 | [开源合规说明](compliance.md)、根 `NOTICE`、`LICENSES/` | 已存在；冻结后核对新增或移动文件 |

**必须保持的口径边界：**

- 开发日志的六个阶段是事后回溯归纳，不是正式开发计划。
- 团队没有预先约定固定职能分工，不得虚构负责人。
- 最终测试报告尚未完成，不得写成已有文件。
- 演示视频目前未发现，不得虚构链接。
- 设计方案和性能报告中的历史数据不得写成最新主线验证结果。

## 8. 文档状态和版本约定

- **当前版本**：当前有效的说明；仍应在相关代码或测试变化后及时复核。
- **阶段性记录**：仅在指定提交或环境下完成验证；必须注明提交、环境或日期。
- **历史材料**：对应某个历史提交或审计快照；用于追溯，不代表当前实现状态。
- **待代码冻结**：需要结合最终版本更新；在冻结前不改写为最终结论。
- **补充材料**：用于解释项目，不直接替代核心交付材料。

**当前关键版本锚点（以相关文档正文为准）：**

- 设计方案：V0.3 初稿，实现基线 `26e1b913`；
- 开发日志：参考主线 `6a8cea4`、原开发基线 `26e1b91`、阶段性测试提交 `0346778`；
- 性能基准与设计历史图表：宏内核基线 `c4efc2f`，微内核报告版本 `7f7be24`（2026-12-22）；
- 优势与创新点分析：快照 `80efa3c`（main），未执行构建和运行验证；
- 答辩 PPT：页面目标提交 `0346778`。

不要给没有实际依据的文档标注“已验证”“全部通过”或“正式提交”。
