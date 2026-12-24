# 具名三分支接收信封 `ipc_msg` 与一等 `IPC_MSG_ASYNC_REPLY` 重构

- **日期**：2026-12-24
- **作者**：z0z0r4
- **工具**：Antigravity
- **模型**：Gemini Carbon (Medium)

## 任务说明

对 `AsyncCall` 内核原语与 IPC 消息头 ABI 进行从头复审与正交化重构，消除 `IPC_NOTIFY_ASYNC` + `ipc_areap` 的二段式收割缝合与 `tag` 字段的传输/业务双重语义重载：
1. 移除 `SYS_ipc_areap`、`IPC_NOTIFY_ASYNC` 与 `IPC_TAG_NOTIFY` 高位保留魔数，将异步调用完成提升为与 `NOTIFY`、`REQUEST` 平级的一等接收消息 `IPC_MSG_ASYNC_REPLY`，同时保持 `NOTIFY` 的 O(1) 位图合并纯信号语义；
2. 解耦发送入参与接收信封：发送/回复端继续使用各自纯粹结构（88 B `struct ipc_request_msg`，`tag` 回归 100% 无保留位的 64 位业务码；40 B `struct ipc_reply_msg`；`ipc_notify` 位图），仅在内核投递给 `ipc_recv` / `ipc_reply_recv` 时封装为 96 B 具名三分支 `struct ipc_msg`（内核独占盖章 `type = IPC_MSG_REQUEST | IPC_MSG_NOTIFY | IPC_MSG_ASYNC_REPLY`，对应 `msg.req` / `msg.notify` / `msg.areply`），在接收方阻塞于 `BLOCKED_RECV` 时直投 `IPC_MSG_ASYNC_REPLY` 并即刻释放异步槽位，同时将 `async_pool` 槽位分配/释放升级为 O(1) 侵入式空闲链表 `async_free_head`；
3. 将 `bcache`、`fs_server`、`vfs_async`、`vfsd`、`consoled`、`uartd`、`virtio_diskd`、`init` 及测试套件统一迁移至 `struct ipc_msg` 契约并通过双架构全量回归。

## Prompt

```text
这么来看，本质上是首先 daemon 需要作为服务端，所以需要一个循环去读取请求。然后又因为需要读取自己作为客户端的异步结果，所以也需要读取通知，所以现在将通知缝合在循环里面，然后再单独写读取异步结果所需的代码？又因为异步需要缓存，所以又增加了一堆缓存槽位，而 call/reply 的结果则是被单独放了起来，它们本质上是一致的吧，我看你好像给异步done信息封装了什么？而且现在还得给所有的acall循环中，添加其对应的回调函数？
```

```text
我觉得你不需要复用 IPC_TAG_NOTIFY 怎么样？将 ASYNC_REPLY 提升为和 NOTIFY 一等，甚至思考一下 NOTIFY 是不是也可以附带返回值，和 ASYNC_REPLY 的区别只在于有没有调用者
```

```text
那么你先完成第一步，然后从 feat/proc-mm-lock 的基础上，开一个分支去写入关于 ASYNC 做的更改，注意你不需要附带其他的具体应用部分的改动，尽可能减少干扰信息，我要从头 review
```

```text
你的 tag 是不是语义太多了
```

```text
为什么 struct { ... }; 匿名？
```

```text
而且 send call acall 的时候都应该用自己独有的，在内核才封装 ipc_msg
```

```text
内核可以自己推导 tag 吧，直接用你写的结构体啊
```

```text
去提交 PR
```

```text
ipc_acall 提交：空闲槽扫描 O(NIPC_ASYNC)（128 次以内线性扫静态数组，可随时加空闲链表降为 O(1)），入队/直切唤醒为 O(1)。 去实现
```
