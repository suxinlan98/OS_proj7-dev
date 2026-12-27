#ifndef _ABI_SRV_ABI_H_
#define _ABI_SRV_ABI_H_

// Process-local capability name inherited by user processes for init's
// read-only microkernel service directory endpoint
#define CAP_NAME_SRVD         "srvd"

// Unforgeable badge stamped on CAP_W query handles to init's master endpoint
#define SRV_BADGE_QUERY       (1ULL << 61)

// Read-only service directory IPC opcodes (client -> init via CAP_NAME_SRVD)
//   SRV_OP_FINDPID : grant[0] (R) = NUL-terminated service name (<= PM_PROC_NAME_MAX)
//                    resp.status = live PID (> 0) of "init" or SVC_READY service, or -1
//   SRV_OP_LIST    : req.data[0] = max_n (>= 0)
//                    grant[0] (W) = struct pm_proc_info[max_n] (when max_n > 0)
//                    resp.status = entries copied (or total count when max_n == 0)
//                    resp.data[0] = total active entries ("init" + SVC_READY services)
#define SRV_OP_FINDPID        1
#define SRV_OP_LIST           2

#endif // _ABI_SRV_ABI_H_
