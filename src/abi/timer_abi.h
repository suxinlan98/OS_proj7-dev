#ifndef _ABI_TIMER_ABI_H_
#define _ABI_TIMER_ABI_H_

// Process-local capability name inherited by user processes for timerd
#define CAP_NAME_TIMERD       "timerd"

// Kernel notification bit bound via SYS_timer_ctl signalling deadline expiry
#define TIMER_NOTIFY_TICK     (1ULL << 0)

// Disarmed deadline sentinel for SYS_timer_ctl
#define TIMER_DEADLINE_NONE   (~0ULL)

// Timer service IPC opcodes (client -> timerd via CAP_NAME_TIMERD)
#define TIMER_OP_PING         1
#define TIMER_OP_SLEEP        2

#endif // _ABI_TIMER_ABI_H_
