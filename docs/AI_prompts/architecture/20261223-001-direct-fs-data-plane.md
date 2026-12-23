# 单端点 Badge 域隔离的常规文件数据面直连与后端统一 OFD 偏移托管

- **日期**：2026-12-23
- **作者**：z0z0r4
- **工具**：Antigravity CLI
- **模型**：Gemini Carbon

## 任务说明

分析 `vfsd` 中 `read`/`write` 对内部状态的修改与 `vfsbench` 读写链路开销后，在不改动内核 IPC 原语、不增加第二个监听端点的前提下，为三大用户态文件系统后端（`xv6fsd`、`ext2d`、`fat32d` 共享 `fs_server` 框架）落地常规文件（`T_FILE`）数据面直连快路径：
1. 将常规文件打开文件描述（OFD）的读写权限与唯一权威偏移 `off` 统一托管于 `fs_server` 的 `ofds[NFILE]`，并维护由 `vfsd` 控制面同步的 `(pid, fd) -> ofd_slot` 映射表（覆盖 `open`、`dup`、`close` 及有打开常规文件时的 `fork`/`exit` 批量位图清理），快路径与 `vfsd` 回退慢路径共享同一份 `off` 真相源；
2. 利用内核 `check_cap_derive` 的非零 `badge` 不可改戳单调性，由 `init` 向 `vfsd` 注入预盖章 `CAP_GRANT_W(FS_BADGE_DATA | vfs_epoch)`，`vfsd` 按需为读写对应文件系统的进程派生单文件系统一个 `CAP_W(FS_BADGE_DATA | vfs_epoch)`（跨 `fork/exec` 复用能力槽位、跨 `vfsd` 重启自动回收旧代次槽位）；
3. `fs_server` 在同一 `recv_cap` 入口强制拦截带 `FS_BADGE_DATA` 高位的请求，严格只允许执行 `FS_OP_DATA_READ` / `FS_OP_DATA_WRITE`，拒绝一切控制面与原始 `inum` 操作码，省去 `T_FILE` 读写的 `vfsd` IPC 中转跳与 `vfs_stage` 弹跳拷贝。

## Prompt

````text
分析 vfsd 里面 read/write 操作里面，有修改 vfsd 里面的数据吗？还是说只有转发到下一级的文件系统

---

这么来看，如果希望直接由 ulib read/write 文件系统，只需要思考如何处理 off 就行了？那么 off 有哪些地方引用了

---

权限问题显然应该在 open 之后传递具有权限的 CAP 给用户程序，多个 fd 共享 off 显然应该将 off 置于文件系统侧即可解决，所有打开该文件的 fd 都会访问这个位置。剩下你继续思考

---

显然这个 data_cap 不需要每个文件创建一个，我觉得文件系统侧可以直接记住一些由 vfsd 交给它的映射关系，你思考一下

---

那么你去开自代理去确认吧

---

那么你去按照刚刚的规划实现这个，还不确定的应该问我

---

我的意思是你要两个 CAP R 分别干嘛？
````
