#ifndef _ABI_CONSOLE_ABI_H_
#define _ABI_CONSOLE_ABI_H_

// Process-local capability name for consoled endpoint
#define CAP_NAME_CONSOLED           "consoled"

// Line-disciplined console IPC protocol (vfsd -> consoled via AsyncCall)
#define CONSOLE_OP_PING             1
#define CONSOLE_OP_WRITE            2   // grant[0] (R): console output bytes
#define CONSOLE_OP_READ             3   // grant[0] (W): committed line bytes (0 = Ctrl-D EOF)

// Data-plane readiness notification bits (uartd -> consoled via CAP_N)
#define CONSOLE_NOTIFY_UART_RX      (1ULL << 0)
#define CONSOLE_NOTIFY_UART_TX      (1ULL << 1)

// Service lifecycle notification bits (init -> consoled via CAP_N)
#define CONSOLE_NOTIFY_UART_DOWN    (1ULL << 2)
#define CONSOLE_NOTIFY_UART_RESTART (1ULL << 3)

#endif // _ABI_CONSOLE_ABI_H_
