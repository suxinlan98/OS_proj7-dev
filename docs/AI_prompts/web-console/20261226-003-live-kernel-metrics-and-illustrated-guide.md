# Web 控制台动态实读内核 ELF/LOC 与去音频交互式图文导览

- **日期**：2026-12-26
- **作者**：ffbecn
- **工具**：Antigravity CLI
- **模型**：Gemini Neon

## 任务说明

围绕 Web 控制台的“数据绝对真实”与“面向评委/初学者的友好引导体验”完成两项核心演进（全程 `src/kernel/**` 与 `src/abi/**` 零改动）：

1. **动态实读内核 ELF `.text`/`.symtab` 与 `src/kernel` LOC，彻底消灭过时硬编码假数据**：
   - 新增纯 TypeScript 零依赖 ELF64 解析与源码扫描模块 `web/server/kernel-metrics.ts`，直接读取磁盘上的 `build/{riscv,loongarch}/kernel/kernel`（`.text`/`.rodata`/`.data`/`.bss` 与 `.symtab`/`.strtab` 8 类禁用符号门禁，规则与 `.github/scripts/check_repo.py` 1:1 对齐）并实时扫描 `src/kernel/**/*.{c,S}` 行数（与历史 `c4efc2f` / `7f7be24` `splitlines` 口径逐行一致）。
   - 新增 `GET /api/metrics` 并通过 `GET /api/state` 与 WebSocket `{ type: 'metrics' }` 实时推送；清除 `catalog.ts` 中的过时静态字段（`44.0/68.0 KiB`、`-15.4%/-15.0%`、`8,311 LOC` 及启动前假冷启动耗时），让顶栏、拓扑图、内核诊断栏与视图 `03` 全部按实读数据动态渲染与 Honest 着色。
2. **移除 TTS 离线语音放映，重构为 8 步自控节奏交互式图文配图导览**：
   - 彻底删除 `web/public/audio/cue_01..07.mp3`、`narration.json`、`README.md`、`gen_narration_audio.sh`、`/api/narration`、`AudioNarrationBar.tsx` 及 `theater.ts`，消除 TTS 朗读专业术语违和与音频自动强推节奏的问题。
   - 新增贴靠左栏底部的交互式图文引导框与底部 8 步步进栏（`GuidedTour.tsx`、`GuideDiagram.tsx`、`guide.ts`），绝不遮挡右侧真实 QEMU 终端，为每步提供通俗中文结构化讲解、量身绘制的博朗风内联 SVG 原理配图、`</>` 源码直达（不打断导览）、`←`/`→`/`Esc` 键盘导航、按架构隔离的按需实机一键演示与实时结果回填。

## Prompt

### 1. 动态实读内核 ELF `.text` 与源码 LOC

```text
动态实读内核 ELF .text 与源码 LOC，彻底消灭过时假数据
```

### 2. 移除音频放映并重构为友好交互式图文配图导览

```text
还有就是我觉得咱们现在这个的朗读引导模式感觉还不是很友好，因为这个是要一定的理解成本的，音频带着走的话节奏可能过快，所以我觉得可以换一种方式，比如利用引导框啊，文本讲解以及适当的svg配图说明啊之类的，还有就是tts面对专业术语读出来感觉效果还是很差，所以说呢直接去掉音频好了，注意你的引导要做的友好一点
```
