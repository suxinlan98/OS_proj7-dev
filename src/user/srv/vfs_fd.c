// SPDX-License-Identifier: BSD-2-Clause
//
// VFS per-process FD tables, pipes, non-blocking console/pipe pumps, and
// kernel process lifecycle hooks.
//

#include "user/srv/vfs_internal.h"

_Static_assert(PIPESIZE > 0 && (PIPESIZE & (PIPESIZE - 1)) == 0,
               "PIPESIZE must be a power of two");
_Static_assert(PIPESIZE == UPAGE_SIZE,
               "PIPESIZE must match 4 KiB UPAGE_SIZE");
_Static_assert(sizeof(struct vfs_file) <= 64,
               "64 vfs_file objects must fit in one 4 KiB upool chunk");
_Static_assert(sizeof(struct vfs_pipe) <= 64,
               "64 vfs_pipe descriptors must fit in one 4 KiB upool chunk");
_Static_assert(NFILE_MAX <= 32767,
               "NFILE_MAX must fit in signed short ofile[]");
_Static_assert(NPIPE_MAX <= 32767,
               "NPIPE_MAX must fit in signed short pipe_id");

#define VFILE_MAX_CHUNKS UPOOL_MAX_CHUNKS(NFILE_MAX, NFILE_STATIC, sizeof(struct vfs_file))
#define PIPE_MAX_CHUNKS  UPOOL_MAX_CHUNKS(NPIPE_MAX, NPIPE_STATIC, sizeof(struct vfs_pipe))

struct vfs_proc  procs[NPROC];
struct upool     vfile_pool;
struct upool     pipe_pool;
struct io_waiter waiters[NPROC];

static struct vfs_file vfiles_static[NFILE_STATIC];
static void           *vfile_chunks[VFILE_MAX_CHUNKS];
static uint64          vfile_used_mask[VFILE_MAX_CHUNKS];

static struct vfs_pipe pipes_static[NPIPE_STATIC];
static char            pipe_static_bufs[NPIPE_STATIC][PIPESIZE];
static void           *pipe_chunks[PIPE_MAX_CHUNKS];
static uint64          pipe_used_mask[PIPE_MAX_CHUNKS];
static int             vfs_pools_ready;

static uint64 wait_seq_gen;

static void
vfile_init_slot(void *obj, int id)
{
  (void)id;
  struct vfs_file *vf = (struct vfs_file *)obj;
  vf->pipe_id = -1;
}

void
vfs_pools_init(void)
{
  if(vfs_pools_ready)
    return;
  upool_init(&vfile_pool, sizeof(struct vfs_file),
             vfiles_static, NFILE_STATIC, NFILE_MAX,
             vfile_chunks, vfile_used_mask, VFILE_MAX_CHUNKS,
             vfile_init_slot);
  upool_init(&pipe_pool, sizeof(struct vfs_pipe),
             pipes_static, NPIPE_STATIC, NPIPE_MAX,
             pipe_chunks, pipe_used_mask, PIPE_MAX_CHUNKS,
             0);
  vfs_pools_ready = 1;
}

void
vfs_reply_status2(uint64 rcvid, int status, uint64 d0, uint64 d1)
{
  if(rcvid == 0)
    return;
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));
  rep.status = status;
  rep.data[0] = d0;
  rep.data[1] = d1;
  ipc_loop_reply(&vfs_srv_loop, rcvid, &rep);
}

void
vfs_reply_status(uint64 rcvid, int status, uint64 d0)
{
  vfs_reply_status2(rcvid, status, d0, 0);
}

// ---- Process / FD / Pipe / Waiter management ----

struct vfs_proc *
find_proc(int pid)
{
  if(pid <= 0)
    return 0;
  for(int i = 0; i < NPROC; i++){
    if(procs[i].used && procs[i].pid == pid)
      return &procs[i];
  }
  return 0;
}

struct vfs_proc *
find_or_alloc_proc(int pid)
{
  struct vfs_proc *vp = find_proc(pid);
  if(vp != 0){
    if(vp->cwd == 0)
      vp->cwd = vfs_proc_root_dentry();
    return vp;
  }
  if(pid <= 0)
    return 0;
  for(int i = 0; i < NPROC; i++){
    if(!procs[i].used){
      procs[i].used = 1;
      procs[i].pid = pid;
      for(int fd = 0; fd < NOFILE; fd++)
        procs[i].ofile[fd] = -1;
      procs[i].cwd = vfs_proc_root_dentry();
      return &procs[i];
    }
  }
  return 0;
}

int
alloc_fd(struct vfs_proc *vp, int vf_idx)
{
  for(int fd = 0; fd < NOFILE; fd++){
    if(vp->ofile[fd] < 0){
      vp->ofile[fd] = (short)vf_idx;
      return fd;
    }
  }
  return -1;
}

struct vfs_file *
vfile_get(int vf_idx)
{
  return (struct vfs_file *)upool_get(&vfile_pool, vf_idx);
}

int
alloc_vfile(void)
{
  vfs_pools_init();
  int id = -1;
  struct vfs_file *vf = (struct vfs_file *)upool_alloc(&vfile_pool, &id);
  if(vf == 0)
    return -1;
  vf->type = VF_NONE;
  vf->refcnt = 1;
  vf->pipe_id = -1;
  vf->vp = 0;
  return id;
}

struct vfs_pipe *
pipe_get(int pipe_id)
{
  return (struct vfs_pipe *)upool_get(&pipe_pool, pipe_id);
}

int
alloc_pipe_slot(void)
{
  vfs_pools_init();
  int id = -1;
  struct vfs_pipe *pi = (struct vfs_pipe *)upool_alloc(&pipe_pool, &id);
  if(pi == 0)
    return -1;

  if(id < NPIPE_STATIC){
    pi->data = pipe_static_bufs[id];
  } else {
    char *buf = (char *)upage_alloc();
    if(buf == 0){
      upool_free(&pipe_pool, id);
      return -1;
    }
    pi->data = buf;
  }

  pi->used = 1;
  pi->readopen = 1;
  pi->writeopen = 1;
  pi->nread = 0;
  pi->nwrite = 0;
  return id;
}

void
pipe_free_slot(int pipe_id)
{
  struct vfs_pipe *pi = pipe_get(pipe_id);
  if(pi == 0)
    return;
  char *dyn_buf = (pipe_id >= NPIPE_STATIC) ? pi->data : 0;
  pi->data = 0;
  pi->used = 0;
  upool_free(&pipe_pool, pipe_id);
  if(dyn_buf != 0)
    upage_free(dyn_buf);
}

int
park_waiter(enum wait_kind kind, int pid, int pipe_id,
            uint64 rcvid, uint32 len, uint32 off)
{
  for(int i = 0; i < NPROC; i++){
    if(waiters[i].kind == WAIT_NONE){
      waiters[i].kind = kind;
      waiters[i].pid = pid;
      waiters[i].pipe_id = pipe_id;
      waiters[i].rcvid = rcvid;
      waiters[i].len = len;
      waiters[i].off = off;
      waiters[i].seq = ++wait_seq_gen;
      return 0;
    }
  }
  return -1;
}

int
has_console_waiters(void)
{
  for(int i = 0; i < NPROC; i++){
    if(waiters[i].kind == WAIT_CONSOLE_READ)
      return 1;
  }
  return 0;
}

struct io_waiter *
oldest_waiter(enum wait_kind kind, int pipe_id)
{
  struct io_waiter *best = 0;
  for(int i = 0; i < NPROC; i++){
    if(waiters[i].kind != kind)
      continue;
    if(kind != WAIT_CONSOLE_READ && kind != WAIT_CONSOLE_WRITE &&
       waiters[i].pipe_id != pipe_id)
      continue;
    if(best == 0 || waiters[i].seq < best->seq)
      best = &waiters[i];
  }
  return best;
}

static void
pipe_close_end(int pipe_id, int writable)
{
  struct vfs_pipe *pi = pipe_get(pipe_id);
  if(pi == 0 || !pi->used)
    return;

  if(writable)
    pi->writeopen = 0;
  else
    pi->readopen = 0;

  pump_pipe(pipe_id);

  if(!pi->readopen && !pi->writeopen)
    pipe_free_slot(pipe_id);
}

void
vfile_close(int vf_idx)
{
  struct vfs_file *vf = vfile_get(vf_idx);
  if(vf == 0 || vf->refcnt <= 0)
    return;
  if(--vf->refcnt > 0)
    return;

  struct vfs_file copy = *vf;
  upool_free(&vfile_pool, vf_idx);

  if(copy.type == VF_PIPE){
    pipe_close_end(copy.pipe_id, copy.writable);
  } else if(copy.type == VF_INODE){
    if(copy.vp != 0){
      if(copy.vp->type == T_FILE && copy.writable && copy.vp->write_vfiles > 0)
        copy.vp->write_vfiles--;
      vput(copy.vp);
    }
  }
}

// ---- Pipe & Console non-blocking pumps ----

int
pipe_step_read(struct vfs_pipe *pi, uint64 rcvid, uint32 n)
{
  if(n == 0){
    vfs_reply_status(rcvid, 0, 0);
    return 1;
  }
  if(pi->nread == pi->nwrite){
    if(!pi->writeopen){
      vfs_reply_status(rcvid, 0, 0);
      return 1;
    }
    return 0;
  }

  uint32 avail = pi->nwrite - pi->nread;
  uint32 m = (n < avail) ? n : avail;
  uint32 idx = pi->nread & (PIPESIZE - 1);
  uint32 first = PIPESIZE - idx;
  if(first > m)
    first = m;
  uint32 second = m - first;

  int rc = ipc_grant_write(rcvid, 0, 0, &pi->data[idx], first);
  if(rc == EIPC_OK && second > 0)
    rc = ipc_grant_write(rcvid, 0, first, &pi->data[0], second);
  if(rc == EIPC_DEAD)
    return 1;
  if(rc != EIPC_OK){
    vfs_reply_status(rcvid, -1, 0);
    return 1;
  }

  pi->nread += m;
  vfs_reply_status(rcvid, (int)m, 0);
  return 1;
}

int
pipe_step_write(struct vfs_pipe *pi, uint64 rcvid, uint32 n, uint32 *io_off)
{
  if(!pi->readopen){
    vfs_reply_status(rcvid, -1, 0);
    return 1;
  }
  if(n == 0){
    vfs_reply_status(rcvid, 0, 0);
    return 1;
  }

  uint32 off = *io_off;

  while(off < n && (pi->nwrite - pi->nread) < PIPESIZE){
    if(!pi->readopen){
      *io_off = off;
      vfs_reply_status(rcvid, -1, 0);
      return 1;
    }
    uint32 space = PIPESIZE - (pi->nwrite - pi->nread);
    uint32 chunk = n - off;
    if(chunk > space)
      chunk = space;

    uint32 idx = pi->nwrite & (PIPESIZE - 1);
    uint32 first = PIPESIZE - idx;
    if(first > chunk)
      first = chunk;
    uint32 second = chunk - first;

    int rc = ipc_grant_read(rcvid, 0, &pi->data[idx], off, first);
    if(rc == EIPC_OK && second > 0)
      rc = ipc_grant_read(rcvid, 0, &pi->data[0], off + first, second);
    if(rc == EIPC_DEAD){
      *io_off = off;
      return 1;
    }
    if(rc != EIPC_OK){
      *io_off = off;
      vfs_reply_status(rcvid, (off > 0) ? (int)off : -1, 0);
      return 1;
    }

    pi->nwrite += chunk;
    off += chunk;
  }

  *io_off = off;
  if(off >= n){
    vfs_reply_status(rcvid, (int)n, 0);
    return 1;
  }
  if(!pi->readopen){
    vfs_reply_status(rcvid, -1, 0);
    return 1;
  }
  return 0;
}

void
pump_pipe(int pipe_id)
{
  struct vfs_pipe *pi = pipe_get(pipe_id);
  if(pi == 0 || !pi->used)
    return;

  for(;;){
    int progressed = 0;

    while(pi->nread != pi->nwrite || !pi->writeopen){
      struct io_waiter *w = oldest_waiter(WAIT_PIPE_READ, pipe_id);
      if(w == 0)
        break;
      struct io_waiter cur = *w;
      memset(w, 0, sizeof(*w));
      if(pipe_step_read(pi, cur.rcvid, cur.len))
        progressed = 1;
    }

    while((pi->nwrite - pi->nread) < PIPESIZE || !pi->readopen){
      struct io_waiter *w = oldest_waiter(WAIT_PIPE_WRITE, pipe_id);
      if(w == 0)
        break;
      uint32 off = w->off;
      if(pipe_step_write(pi, w->rcvid, w->len, &off)){
        memset(w, 0, sizeof(*w));
        progressed = 1;
      } else {
        if(off != w->off)
          progressed = 1;
        w->off = off;
        break;
      }
    }

    if(!progressed)
      break;
  }
}

int
console_step_read(uint64 rcvid, uint32 len)
{
  if(len == 0){
    vfs_reply_status(rcvid, 0, 0);
    return 1;
  }

  // Probe caller liveness before polling consoled so a killed waiter never drops input.
  int probe = ipc_grant_write(rcvid, 0, 0, vfs_stage, 0);
  if(probe == EIPC_DEAD)
    return 1;
  if(probe != EIPC_OK){
    vfs_reply_status(rcvid, -1, 0);
    return 1;
  }

  uint32 ask = len < STAGE_SZ ? len : STAGE_SZ;
  struct ipc_request_msg creq;
  struct ipc_reply_msg cresp;
  struct ipc_grant cgrant;

  memset(&creq, 0, sizeof(creq));
  memset(&cresp, 0, sizeof(cresp));
  creq.tag = CONSOLE_OP_READ_POLL;
  creq.data[0] = 1; // peek first; consume only after caller copy succeeds
  cgrant.va = (uint64)vfs_stage;
  cgrant.len = ask;
  cgrant.flags = IPC_GRANT_W;

  if(ipc_call_grant(vfs_console_cap, &creq, &cresp, &cgrant, 1) != EIPC_OK){
    vfs_reply_status(rcvid, -1, 0);
    return 1;
  }
  if(cresp.status == CONSOLE_AGAIN)
    return 0;
  if(cresp.status < 0 || (uint32)cresp.status > ask){
    vfs_reply_status(rcvid, -1, 0);
    return 1;
  }

  uint32 got = (uint32)cresp.status;
  uint64 raw_consumed = cresp.data[0];
  if(got > 0){
    int rc = ipc_grant_write(rcvid, 0, 0, vfs_stage, got);
    if(rc == EIPC_DEAD)
      return 1;
    if(rc != EIPC_OK){
      vfs_reply_status(rcvid, -1, 0);
      return 1;
    }
  }

  if(raw_consumed > 0){
    struct ipc_request_msg ack_req;
    struct ipc_reply_msg ack_rep;
    memset(&ack_req, 0, sizeof(ack_req));
    memset(&ack_rep, 0, sizeof(ack_rep));
    ack_req.tag = CONSOLE_OP_READ_CONSUME;
    ack_req.data[0] = raw_consumed;
    (void)ipc_call(vfs_console_cap, &ack_req, &ack_rep);
  }

  vfs_reply_status(rcvid, (int)got, 0);
  return 1;
}

void
pump_console_waiters(void)
{
  for(;;){
    struct io_waiter *w = oldest_waiter(WAIT_CONSOLE_READ, -1);
    if(w == 0)
      break;
    if(console_step_read(w->rcvid, w->len)){
      memset(w, 0, sizeof(*w));
    } else {
      break;
    }
  }
}

#define CONSOLE_WRITE_CHUNK 1024U

int
console_step_write(uint64 rcvid, uint32 len, uint32 *io_off)
{
  if(len == 0){
    vfs_reply_status(rcvid, 0, 0);
    return 1;
  }

  uint32 off = *io_off;
  while(off < len){
    uint32 chunk = len - off;
    if(chunk > CONSOLE_WRITE_CHUNK)
      chunk = CONSOLE_WRITE_CHUNK;

    int rc = ipc_grant_read(rcvid, 0, vfs_stage, off, chunk);
    if(rc == EIPC_DEAD){
      *io_off = off;
      return 1;
    }
    if(rc != EIPC_OK){
      *io_off = off;
      vfs_reply_status(rcvid, (off > 0) ? (int)off : -1, 0);
      return 1;
    }

    struct ipc_request_msg creq;
    struct ipc_reply_msg cresp;
    struct ipc_grant cgrant;
    memset(&creq, 0, sizeof(creq));
    memset(&cresp, 0, sizeof(cresp));
    creq.tag = CONSOLE_OP_WRITE;
    cgrant.va = (uint64)vfs_stage;
    cgrant.len = chunk;
    cgrant.flags = IPC_GRANT_R;

    if(ipc_call_grant(vfs_console_cap, &creq, &cresp, &cgrant, 1) != EIPC_OK){
      *io_off = off;
      vfs_reply_status(rcvid, (off > 0) ? (int)off : -1, 0);
      return 1;
    }
    if(cresp.status == CONSOLE_AGAIN){
      *io_off = off;
      return 0;
    }
    if(cresp.status <= 0 || (uint32)cresp.status > chunk){
      *io_off = off;
      vfs_reply_status(rcvid, (off > 0) ? (int)off : -1, 0);
      return 1;
    }
    off += (uint32)cresp.status;
  }

  *io_off = off;
  vfs_reply_status(rcvid, (int)len, 0);
  return 1;
}

void
pump_console_write_waiters(void)
{
  for(;;){
    struct io_waiter *w = oldest_waiter(WAIT_CONSOLE_WRITE, -1);
    if(w == 0)
      break;
    uint32 off = w->off;
    if(console_step_write(w->rcvid, w->len, &off)){
      memset(w, 0, sizeof(*w));
    } else {
      w->off = off;
      break;
    }
  }
}

// ---- Process Manager coordination (req->badge == VFS_BADGE_PM strictly enforced) ----

int
handle_hook_fork(const struct ipc_request_msg *req)
{
  if(req->badge != VFS_BADGE_PM)
    return -1;

  int ppid = (int)req->data[0];
  int cpid = (int)req->data[1];
  if(cpid <= 0)
    return -1;

  struct vfs_proc *parent = find_proc(ppid);
  struct vfs_proc *child = find_proc(cpid);
  if(child != 0){
    // Clean any stale slot left behind by an earlier PID collision so open
    // file/pipe/dentry references never leak across fork.
    for(int fd = 0; fd < NOFILE; fd++){
      if(child->ofile[fd] >= 0){
        vfile_close(child->ofile[fd]);
        child->ofile[fd] = -1;
      }
    }
    if(child->cwd != 0){
      dput(child->cwd);
      child->cwd = 0;
    }
  } else {
    for(int i = 0; i < NPROC; i++){
      if(!procs[i].used){
        child = &procs[i];
        child->used = 1;
        child->pid = cpid;
        for(int fd = 0; fd < NOFILE; fd++)
          child->ofile[fd] = -1;
        child->cwd = 0;
        break;
      }
    }
    if(child == 0)
      return -1;
  }

  if(parent != 0){
    for(int fd = 0; fd < NOFILE; fd++){
      short vf_idx = parent->ofile[fd];
      child->ofile[fd] = -1;
      if(vf_idx >= 0){
        struct vfs_file *vf = vfile_get(vf_idx);
        if(vf != 0){
          child->ofile[fd] = vf_idx;
          vf->refcnt++;
        }
      }
    }
    child->cwd = (parent->cwd != 0) ? dget(parent->cwd) : vfs_proc_root_dentry();
  } else {
    child->cwd = vfs_proc_root_dentry();
  }

  return 0;
}

int
handle_hook_exit(const struct ipc_request_msg *req)
{
  if(req->badge != VFS_BADGE_PM)
    return -1;

  int pid = (int)req->data[0];

  vfs_async_on_proc_exit(pid);

  int had_console_read_waiter = 0;
  int had_console_write_waiter = 0;
  for(int i = 0; i < NPROC; i++){
    if(waiters[i].kind != WAIT_NONE && waiters[i].pid == pid){
      if(waiters[i].kind == WAIT_CONSOLE_READ)
        had_console_read_waiter = 1;
      else if(waiters[i].kind == WAIT_CONSOLE_WRITE)
        had_console_write_waiter = 1;
      memset(&waiters[i], 0, sizeof(waiters[i]));
    }
  }

  struct vfs_proc *vp = find_proc(pid);
  if(vp != 0){
    for(int fd = 0; fd < NOFILE; fd++){
      if(vp->ofile[fd] >= 0){
        int vf_idx = vp->ofile[fd];
        vp->ofile[fd] = -1;
        vfile_close(vf_idx);
      }
    }
    if(vp->cwd != 0){
      dput(vp->cwd);
      vp->cwd = 0;
    }
    vp->used = 0;
    vp->pid = 0;
  }

  if(had_console_read_waiter)
    pump_console_waiters();
  if(had_console_write_waiter)
    pump_console_write_waiters();

  return 0;
}
