# Web 控制台全方位排障加固与全服务雪崩自愈（含 init 崩溃计数修复）

- **日期**：2026-12-26
- **作者**：ffbecn
- **工具**：Antigravity CLI
- **模型**：Gemini Neon

## 任务说明

对既有 Web 控制台进行静态审查、HTTP/WS 协议边界测试、双架构实机 QEMU 压测与 Headless Chrome 多视口视觉走查，并在持续开发分支 `dev/web-console` 上按原子提交完成加固与“全服务雪崩自愈”新特性：

1. **后端会话与协议加固**：串行化 `QemuSession` 启停互斥链防止孤儿 QEMU/临时镜像泄漏；改用 `StringDecoder('utf8')` 消除中文分片乱码；修正 `writeFileViaCat()` 单次 `Ctrl-D` EOF（避免误杀 `sh`）、拦截终端控制字节与 `Ctrl-A` 逃逸、补全 `preserveTrailingNewline` 与 `hasDirtyUserStdin` 清理；新增 HTTP `400`/`413` 严格校验、音频 `206 Partial Content`/`416`/`HEAD` 支持与 WS `terminal_history` 防重播叠加；支持 `vfsd`/`consoled`/`uartd` 静默熔断探测。
2. **前端状态与窄屏适配**：修复 `SH_SOURCES` / `xv6fs_log.c` 源码锚点、保留 View 02 浏览/编辑态、修正节点恢复步骤自动收口与音频异常释放、补全 `1024×768` 窄屏响应式布局，并在 `.github/workflows/ci.yml` 增加 `web-checks` CI 门禁。
3. **7 服务雪崩自愈前置压测与 `init.c` 根因修复**：连发 5 轮 7 服务同时强杀时发现 `init.c` 的 `recover_one_service()` 在 `sleep_and_reap()` 与 `service_deps_ready()` 复检前提前累加 `svc_crash_streak[id]`，导致底层依赖并发死亡时单次崩溃被重复记账而误熔断；修复 `init.c` 仅在依赖就绪后提交 `crash_streak`（5/5 轮双架构 70/70 次拉起零误熔断），并实现 `POST /api/service/avalanche` 与 `NodeDeck`「全服务雪崩自愈」按钮及双架构实机回归测试。

## Prompt

```text
深入探索一下现在的web控制台有什么问题，并做多方位的测试
```

```text
开个新分支修复这些问题，原子提交
```

```text
这分支命名换一个好了，打算一直用这个分支搞web后续开发优化了，你这修复的就灵活处理吧，现在要给 Web 控制台加一个全服务雪崩自愈按钮：一条命令把 7 个用户态服务全杀掉（只留内核和 PID 1 init），让 init 自动全员拉起来。   注意先测试一下现在的自愈有没有异常
```
