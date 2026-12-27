#ifndef _KERNEL_IPC_H_
#define _KERNEL_IPC_H_

#include "param.h"

// IPC message wire format limits
#define IPC_MSG_WORDS   4           // Inline payload words (32 bytes)
#define NIPC_GRANTS     4           // Max call-scoped memory grants per RPC

// IPC error codes
#define EIPC_OK          0
#define EIPC_INVAL      (-1)        // Invalid argument, cap index, or pointer
#define EIPC_DEAD       (-2)        // Peer exited or endpoint closed
#define EIPC_INTR       (-3)        // Interrupted by kill()
#define EIPC_PERM       (-4)        // Insufficient capability rights
#define EIPC_NOSPACE    (-5)        // Out of endpoints or capability slots
#define EIPC_BUSY       (-6)        // Resource already bound or state busy
#define EIPC_TOPO       (-7)        // Blocked by process dependency topology tier order
#define EIPC_NOENT      (-8)        // Named capability not found in process table

// Conventional process-local label for a daemon's own CAP_R slot
#define CAP_NAME_SELF   "self"

// Incoming IPC message envelope types (stamped in ipc_msg.type by ipc_recv* / ipc_reply_recv*)
#define IPC_MSG_REQUEST 1U
#define IPC_MSG_NOTIFY  2U
#define IPC_MSG_ASYNC   3U

// Receive filter flags for ipc_recv_flags() / ipc_reply_recv_flags()
#define IPC_RECV_EVENTS_ONLY (1U << 0)  // Deliver only IPC_MSG_ASYNC / IPC_MSG_NOTIFY (keep sendq queued)

// Capability access rights
#define CAP_R           (1U << 0)   // Exclusive receive right (at most 1 per endpoint; non-inheritable)
#define CAP_W           (1U << 1)   // Can perform synchronous send / call / call_grant
#define CAP_GRANT_R     (1U << 2)   // Control-plane: mint/grant CAP_R / CAP_GRANT_R (non-inheritable)
#define CAP_GRANT_W     (1U << 3)   // Control-plane: mint/grant CAP_W / CAP_N / CAP_GRANT_W (keeps port open)
#define CAP_N           (1U << 4)   // Can send non-blocking async ipc_notify only
#define CAP_ALL         (CAP_R | CAP_W | CAP_N | CAP_GRANT_R | CAP_GRANT_W)

// Call-scoped memory grant access flags
#define IPC_GRANT_NONE  0U
#define IPC_GRANT_R     (1U << 0)   // Callee may read caller's granted window
#define IPC_GRANT_W     (1U << 1)   // Callee may write caller's granted window
#define IPC_GRANT_ALL   (IPC_GRANT_R | IPC_GRANT_W)

// Cross-address-space copy directions for ipc_grant_copy()
#define IPC_GRANT_TO_CALLER   0     // Server buffer -> caller grant[slot] + offset
#define IPC_GRANT_FROM_CALLER 1     // Caller grant[slot] + offset -> server buffer

// Caller-supplied memory grant descriptor for ipc_call_grant()
struct ipc_grant {
  uint64 va;                        // Caller virtual address (never exposed to server)
  uint32 len;                       // Byte length of granted window
  uint16 flags;                     // Bitmask of IPC_GRANT_R | IPC_GRANT_W
};

// Standard fixed-size IPC request message (ipc_send / ipc_call / ipc_call_grant / ipc_acall)
struct ipc_request_msg {
  uint64 tag;                       // Unreserved 64-bit user opcode / message type
  uint64 badge;                     // Kernel-stamped sender badge
  uint64 rcvid;                     // Kernel-stamped reply ID (>0 on ipc_call*/ipc_acall, 0 on send)
  uint64 data[IPC_MSG_WORDS];       // Inline message words
  uint32 grant_len[NIPC_GRANTS];    // Kernel-stamped byte lengths of granted windows
  uint16 grant_flags[NIPC_GRANTS];  // Kernel-stamped rights (IPC_GRANT_R | IPC_GRANT_W) per slot
  int    sender_pid;                // Kernel-stamped sender PID
};

// Standard fixed-size IPC reply message (ipc_reply / ipc_call resp)
struct ipc_reply_msg {
  int    status;                    // Service reply status (0 on success, <0 on error)
  uint64 data[IPC_MSG_WORDS];       // Inline reply words
};

// Fixed-size AsyncCall completion record (delivered in ipc_msg.async and reaped via ipc_areap())
struct ipc_async_done {
  uint64               cookie;      // Caller-supplied correlation identifier
  int                  ipc_ret;     // EIPC_OK (0) or EIPC_DEAD (-2)
  int                  more;        // Remaining completed items queued on reply_ep after this item (>= 0)
  struct ipc_reply_msg reply;       // Service reply (valid when ipc_ret == EIPC_OK)
};

// Typed incoming IPC message envelope returned by ipc_recv* / ipc_reply_recv*
struct ipc_msg {
  uint32 type;                      // Kernel-stamped: IPC_MSG_REQUEST | IPC_MSG_NOTIFY | IPC_MSG_ASYNC
  uint32 reserved;                  // Zero padding
  union {
    struct ipc_request_msg req;     // Valid when type == IPC_MSG_REQUEST
    uint64                 notify;  // Valid when type == IPC_MSG_NOTIFY
    struct ipc_async_done  async;   // Valid when type == IPC_MSG_ASYNC
  };
};

_Static_assert(sizeof(struct ipc_grant) == 16, "ipc_grant must be 16 bytes");
_Static_assert(sizeof(struct ipc_request_msg) == 88, "ipc_request_msg must be 88 bytes");
_Static_assert(sizeof(struct ipc_reply_msg) == 40, "ipc_reply_msg must be 40 bytes");
_Static_assert(sizeof(struct ipc_async_done) == 56, "ipc_async_done must be 56 bytes");
_Static_assert(sizeof(struct ipc_msg) == 96, "ipc_msg must be 96 bytes");

struct ipc_endpoint;

// Per-process capability table entry
struct ipc_cap {
  int used;
  uint32 rights;                    // Bitmask of CAP_R | CAP_W | CAP_N | CAP_GRANT_R | CAP_GRANT_W
  uint64 badge;                     // Unforgeable token stamped on outgoing msgs
  struct ipc_endpoint *ep;
  char name[NCAPNAME];              // Process-local NUL-terminated label ("" if unnamed)
};

#endif // _KERNEL_IPC_H_
