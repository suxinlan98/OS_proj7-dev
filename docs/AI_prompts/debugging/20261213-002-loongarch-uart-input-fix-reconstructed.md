# LoongArch UART 输入问题

- **日期**：2026-12-13
- **作者**：suxinlan
- **工具**：Claude Code
- **模型**：DeepSeek-V4.1-Flash

## 任务说明

排查 LoongArch 下 UART 输入停滞问题，定位到 RX/TX 中断配置后关闭不需要的 TX-empty 中断，只做必要修改，并使用原复现条件回归 RISC-V/LoongArch。本文件为执行记录还原稿，相关原始 Prompt 记录见 `debugging/20261213-001-uartd-rx-only-interrupt.md`；对应提交 `7dae73b`。

## Prompt

````text
LoongArch这边的UART输入好像会卡住，你帮我看看可能是什么原因。
````

````text
目前看起来和中断有关，重点检查一下RX和TX相关的中断设置。
````

````text
如果不需要TX-empty中断，是不是直接关掉就可以了？尽量只做必要的修改。
````

````text
改完之后再用之前的复现条件测一下，也确认一下RISC-V没有受到影响。
````
