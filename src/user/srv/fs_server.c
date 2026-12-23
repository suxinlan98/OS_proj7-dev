// SPDX-License-Identifier: BSD-2-Clause
//
// Shared user-space filesystem daemon IPC server framework (fs_server).
//

#include "kernel/include/types.h"
#include "kernel/include/ipc.h"
#include "abi/blk_abi.h"
#include "abi/fs_abi.h"
#include "user/lib/user.h"
#include "user/srv/fs_server.h"

uint
fs_dirent_pack(void *dst, uint64 ino, uint8 type,
               const char *name, uint namelen)
{
  if(namelen > FS_MAXNAME)
    namelen = FS_MAXNAME;
  uint reclen = FS_DIRENT_RECLEN(namelen);
  memset(dst, 0, reclen);
  struct fs_dirent *fde = (struct fs_dirent *)dst;
  fde->ino = ino;
  fde->reclen = (uint16)reclen;
  fde->type = type;
  fde->namelen = (uint8)namelen;
  memmove(fde->name, name, namelen);
  return reclen;
}

static void
reply_status(struct fs_server *srv, uint64 rcvid, int status)
{
  if(rcvid == 0)
    return;
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));
  rep.status = status;
  ipc_loop_reply(&srv->loop, rcvid, &rep);
}

static void
reply_node(struct fs_server *srv, uint64 rcvid, const struct fs_node_info *ni)
{
  if(rcvid == 0)
    return;
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));
  rep.status = FS_OK;
  rep.data[0] = ni->inum;
  rep.data[1] = (uint64)(ushort)ni->type;
  rep.data[2] = (uint64)(ushort)ni->major;
  rep.data[3] = (uint64)(ushort)ni->minor;
  ipc_loop_reply(&srv->loop, rcvid, &rep);
}

static void
reply_stat(struct fs_server *srv, uint64 rcvid, const struct fs_stat_info *st)
{
  if(rcvid == 0)
    return;
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));
  rep.status = FS_OK;
  rep.data[0] = (uint64)(ushort)st->type;
  rep.data[1] = (uint64)(ushort)st->nlink;
  rep.data[2] = st->size;
  ipc_loop_reply(&srv->loop, rcvid, &rep);
}

static void
reply_read(struct fs_server *srv, uint64 rcvid, int status, uint next_off)
{
  if(rcvid == 0)
    return;
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));
  rep.status = status;
  rep.data[0] = (uint64)next_off;
  ipc_loop_reply(&srv->loop, rcvid, &rep);
}

static int
is_dot_or_dotdot(const char *name, uint nlen)
{
  if(nlen == 1 && name[0] == '.')
    return 1;
  if(nlen == 2 && name[0] == '.' && name[1] == '.')
    return 1;
  return 0;
}

static int
read_name_grant(struct fs_server *srv, const struct ipc_request_msg *req,
                uint *len_out)
{
  uint32 glen = req->grant_len[0];
  if((req->grant_flags[0] & IPC_GRANT_R) == 0 ||
     glen == 0 || glen > FS_MAXNAME)
    return FS_ERR_INVAL;

  if(ipc_grant_read(req->rcvid, 0, srv->name_buf, 0, glen) != EIPC_OK)
    return FS_ERR_INVAL;

  for(uint32 i = 0; i < glen; i++){
    if(srv->name_buf[i] == '\0' || srv->name_buf[i] == '/')
      return FS_ERR_INVAL;
  }
  srv->name_buf[glen] = '\0';
  *len_out = glen;
  return FS_OK;
}

static int
check_session(const struct fs_server *srv, const struct ipc_request_msg *req)
{
  if(!srv->mounted)
    return FS_ERR_UNMOUNTED;
  if(req->badge == 0 || (req->badge & FS_BADGE_DATA) != 0 ||
     req->badge != srv->client_badge)
    return FS_ERR_INVAL;
  return FS_OK;
}

static void
fs_ofd_reset(struct fs_server *srv)
{
  memset(srv->ofds, 0, sizeof(srv->ofds));
  memset(srv->procs, 0, sizeof(srv->procs));
}

static struct fs_client_proc *
fs_find_proc(struct fs_server *srv, int pid)
{
  if(pid <= 0)
    return 0;
  for(int i = 0; i < NPROC; i++){
    if(srv->procs[i].pid == pid)
      return &srv->procs[i];
  }
  return 0;
}

static struct fs_client_proc *
fs_find_or_alloc_proc(struct fs_server *srv, int pid)
{
  struct fs_client_proc *cp = fs_find_proc(srv, pid);
  if(cp != 0)
    return cp;
  if(pid <= 0)
    return 0;
  for(int i = 0; i < NPROC; i++){
    if(srv->procs[i].pid == 0){
      srv->procs[i].pid = pid;
      srv->procs[i].open_cnt = 0;
      for(int fd = 0; fd < NOFILE; fd++)
        srv->procs[i].fd_ofd[fd] = -1;
      return &srv->procs[i];
    }
  }
  return 0;
}

static void
fs_bind_proc_fd(struct fs_client_proc *cp, uint fd, int ofd_slot)
{
  if(cp->fd_ofd[fd] < 0)
    cp->open_cnt++;
  cp->fd_ofd[fd] = (short)ofd_slot;
}

static void
fs_unbind_proc_fd(struct fs_client_proc *cp, uint fd)
{
  if(cp->fd_ofd[fd] >= 0){
    cp->fd_ofd[fd] = -1;
    cp->open_cnt--;
    if(cp->open_cnt <= 0){
      cp->pid = 0;
      cp->open_cnt = 0;
    }
  }
}

int
fs_server_query_blk(int blk_cap, uint64 expected_dev, uint64 *vol_blocks_out)
{
  if(blk_cap < 0 || vol_blocks_out == 0)
    return FS_ERR_INVAL;

  struct ipc_request_msg breq;
  struct ipc_reply_msg brep;
  memset(&breq, 0, sizeof(breq));
  memset(&brep, 0, sizeof(brep));
  breq.tag = BLK_OP_INFO;
  if(ipc_call(blk_cap, &breq, &brep) != EIPC_OK || brep.status < 0)
    return FS_ERR_IO;
  if(brep.data[1] != BLK_BSIZE || brep.data[3] != expected_dev)
    return FS_ERR_INVAL;

  *vol_blocks_out = brep.data[0];
  return FS_OK;
}

int
fs_server_init(struct fs_server *srv, int recv_cap, int blk_cap,
               const struct fs_ops *ops, void *ctx)
{
  if(srv == 0 || recv_cap < 0 || blk_cap < 0 || ops == 0 || ops->mount == 0)
    return -1;
  memset(srv, 0, sizeof(*srv));
  srv->recv_cap = recv_cap;
  srv->blk_cap = blk_cap;
  srv->ops = ops;
  srv->ctx = ctx;
  ipc_loop_init(&srv->loop, recv_cap);
  return 0;
}

static void
dispatch_mount(struct fs_server *srv, const struct ipc_request_msg *req)
{
  if(req->badge == 0 || (req->badge & FS_BADGE_DATA) != 0 ||
     req->badge < srv->client_badge){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  if(srv->mounted){
    if(req->badge == srv->client_badge){
      // A single VFS session mounts this backend at most once.
      reply_status(srv, req->rcvid, FS_ERR_BUSY);
      return;
    }
    // Replacement vfsd session (strictly newer monotonic badge minted by init):
    // tear down old session state and reclaim any unlinked orphans before mount.
    fs_ofd_reset(srv);
    if(srv->ops->teardown != 0)
      srv->ops->teardown(srv->ctx);
    srv->mounted = 0;
    srv->client_badge = req->badge;
  } else {
    fs_ofd_reset(srv);
  }

  uint64 vol_blocks = 0;
  int brc = fs_server_query_blk(srv->blk_cap, req->data[0], &vol_blocks);
  if(brc != FS_OK){
    reply_status(srv, req->rcvid, brc);
    return;
  }

  struct fs_node_info root;
  memset(&root, 0, sizeof(root));
  int rc = srv->ops->mount(srv->ctx, (uint)req->data[0], vol_blocks, &root);
  if(rc != FS_OK){
    reply_status(srv, req->rcvid, rc);
    return;
  }

  srv->mounted = 1;
  srv->client_badge = req->badge;
  reply_node(srv, req->rcvid, &root);
}

static void
dispatch_fsck(struct fs_server *srv, const struct ipc_request_msg *req)
{
  if(srv->ops->fsck == 0){
    reply_status(srv, req->rcvid, FS_ERR_NOSYS);
    return;
  }
  if(req->badge == 0 || (req->badge & FS_BADGE_DATA) != 0 ||
     req->badge < srv->client_badge){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  if(srv->mounted){
    if(req->badge == srv->client_badge){
      reply_status(srv, req->rcvid, FS_ERR_BUSY);
      return;
    }
    // Replacement vfsd session (strictly newer monotonic badge minted by init):
    // tear down stale session state before running offline fsck on the volume.
    fs_ofd_reset(srv);
    if(srv->ops->teardown != 0)
      srv->ops->teardown(srv->ctx);
    srv->mounted = 0;
  } else {
    fs_ofd_reset(srv);
  }
  srv->client_badge = req->badge;

  uint64 vol_blocks = 0;
  int brc = fs_server_query_blk(srv->blk_cap, req->data[0], &vol_blocks);
  if(brc != FS_OK){
    reply_status(srv, req->rcvid, brc);
    return;
  }

  int rc = srv->ops->fsck(srv->ctx, (uint)req->data[0], vol_blocks);
  reply_status(srv, req->rcvid, rc);
}

static void
dispatch_read_common(struct fs_server *srv, const struct ipc_request_msg *req,
                     int is_readdir)
{
  if(req->data[1] > 0xffffffffULL || req->data[2] > 0x7fffffffULL){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }
  uint off = (uint)req->data[1];
  uint n = (uint)req->data[2];
  if(n > 0 && ((req->grant_flags[0] & IPC_GRANT_W) == 0 || req->grant_len[0] < n)){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  int (*op)(void *, uint64, uint64, uint *, uint) =
    is_readdir ? srv->ops->readdir : srv->ops->read;
  if(op == 0){
    reply_status(srv, req->rcvid, FS_ERR_NOSYS);
    return;
  }
  int rc = op(srv->ctx, req->rcvid, req->data[0], &off, n);

  if(rc < 0)
    reply_status(srv, req->rcvid, rc);
  else
    reply_read(srv, req->rcvid, rc, off);
}

static void
dispatch_write(struct fs_server *srv, const struct ipc_request_msg *req)
{
  if(srv->ops->write == 0){
    reply_status(srv, req->rcvid, FS_ERR_NOSYS);
    return;
  }
  if(req->data[1] > 0xffffffffULL || req->data[2] > 0x7fffffffULL){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }
  uint off = (uint)req->data[1];
  uint n = (uint)req->data[2];
  if(n > 0 && ((req->grant_flags[0] & IPC_GRANT_R) == 0 || req->grant_len[0] < n)){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  int rc = srv->ops->write(srv->ctx, req->rcvid, req->data[0], off, n);
  reply_status(srv, req->rcvid, rc);
}

static void
dispatch_ofd_io(struct fs_server *srv, const struct ipc_request_msg *req,
                struct fs_ofd *ofd, uint64 raw_n, int is_write)
{
  uint8 need_flag = is_write ? FS_OFD_WRITE : FS_OFD_READ;
  if((ofd->flags & need_flag) == 0 || raw_n > 0x7fffffffULL){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  uint n = (uint)raw_n;
  if(n == 0){
    reply_status(srv, req->rcvid, 0);
    return;
  }

  uint16 need_gflag = is_write ? IPC_GRANT_R : IPC_GRANT_W;
  if((req->grant_flags[0] & need_gflag) == 0 || req->grant_len[0] < n){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  if(is_write){
    if(srv->ops->write == 0){
      reply_status(srv, req->rcvid, FS_ERR_NOSYS);
      return;
    }
    int rc = srv->ops->write(srv->ctx, req->rcvid, ofd->inum, ofd->off, n);
    if(rc > 0)
      ofd->off += (uint)rc;
    reply_status(srv, req->rcvid, rc);
  } else {
    if(srv->ops->read == 0){
      reply_status(srv, req->rcvid, FS_ERR_NOSYS);
      return;
    }
    uint off = ofd->off;
    int rc = srv->ops->read(srv->ctx, req->rcvid, ofd->inum, &off, n);
    if(rc >= 0)
      ofd->off = off;
    reply_status(srv, req->rcvid, rc);
  }
}

static void
dispatch_ofd_open(struct fs_server *srv, const struct ipc_request_msg *req)
{
  uint64 inum = req->data[0];
  uint64 slot = req->data[1];
  int pid = (int)(uint32)(req->data[2] & 0xffffffffULL);
  uint fd = (uint)(req->data[2] >> 32);
  uint64 flags = req->data[3];

  if(slot >= NFILE || pid <= 0 || fd >= NOFILE ||
     (flags & ~(uint64)(FS_OFD_READ | FS_OFD_WRITE)) != 0){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  struct fs_client_proc *cp = fs_find_or_alloc_proc(srv, pid);
  if(cp == 0){
    reply_status(srv, req->rcvid, FS_ERR_NOMEM);
    return;
  }

  srv->ofds[slot].used = 1;
  srv->ofds[slot].flags = (uint8)flags;
  srv->ofds[slot].off = 0;
  srv->ofds[slot].inum = inum;
  fs_bind_proc_fd(cp, fd, (int)slot);
  reply_status(srv, req->rcvid, FS_OK);
}

static void
dispatch_ofd_dup(struct fs_server *srv, const struct ipc_request_msg *req)
{
  uint64 slot = req->data[0];
  int pid = (int)req->data[1];
  uint new_fd = (uint)req->data[2];

  if(slot >= NFILE || !srv->ofds[slot].used ||
     pid <= 0 || req->data[2] >= NOFILE){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  struct fs_client_proc *cp = fs_find_or_alloc_proc(srv, pid);
  if(cp == 0){
    reply_status(srv, req->rcvid, FS_ERR_NOMEM);
    return;
  }

  fs_bind_proc_fd(cp, new_fd, (int)slot);
  reply_status(srv, req->rcvid, FS_OK);
}

static void
dispatch_ofd_close(struct fs_server *srv, const struct ipc_request_msg *req)
{
  int pid = (int)req->data[0];
  uint64 fd = req->data[1];
  uint64 rel_slot = req->data[2];

  if(pid > 0 && fd < NOFILE){
    struct fs_client_proc *cp = fs_find_proc(srv, pid);
    if(cp != 0)
      fs_unbind_proc_fd(cp, (uint)fd);
  }
  if(rel_slot < NFILE)
    memset(&srv->ofds[rel_slot], 0, sizeof(srv->ofds[0]));

  reply_status(srv, req->rcvid, FS_OK);
}

static void
dispatch_ofd_fork(struct fs_server *srv, const struct ipc_request_msg *req)
{
  int ppid = (int)req->data[0];
  int cpid = (int)req->data[1];
  if(ppid <= 0 || cpid <= 0 || ppid == cpid){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  struct fs_client_proc *stale = fs_find_proc(srv, cpid);
  if(stale != 0){
    stale->pid = 0;
    stale->open_cnt = 0;
  }

  struct fs_client_proc *pp = fs_find_proc(srv, ppid);
  if(pp == 0 || pp->open_cnt <= 0){
    reply_status(srv, req->rcvid, FS_OK);
    return;
  }

  struct fs_client_proc *cp = fs_find_or_alloc_proc(srv, cpid);
  if(cp == 0){
    reply_status(srv, req->rcvid, FS_ERR_NOMEM);
    return;
  }

  cp->open_cnt = pp->open_cnt;
  for(int fd = 0; fd < NOFILE; fd++)
    cp->fd_ofd[fd] = pp->fd_ofd[fd];
  reply_status(srv, req->rcvid, FS_OK);
}

static void
dispatch_ofd_exit(struct fs_server *srv, const struct ipc_request_msg *req)
{
  int pid = (int)req->data[0];
  uint64 dead_lo = req->data[1];
  uint64 dead_hi = req->data[2];

  struct fs_client_proc *cp = fs_find_proc(srv, pid);
  if(cp != 0){
    cp->pid = 0;
    cp->open_cnt = 0;
  }

  for(uint s = 0; s < NFILE; s++){
    uint64 mask = (s < 64) ? (dead_lo >> s) : (dead_hi >> (s - 64));
    if(mask & 1ULL)
      memset(&srv->ofds[s], 0, sizeof(srv->ofds[0]));
  }
  reply_status(srv, req->rcvid, FS_OK);
}

static void
dispatch_ctrl_ofd_rw(struct fs_server *srv, const struct ipc_request_msg *req,
                     int is_write)
{
  uint64 slot = req->data[0];
  if(slot >= NFILE || !srv->ofds[slot].used){
    reply_status(srv, req->rcvid, FS_ERR_BADF);
    return;
  }
  dispatch_ofd_io(srv, req, &srv->ofds[slot], req->data[1], is_write);
}

static void
dispatch_data_rw(struct fs_server *srv, const struct ipc_request_msg *req,
                 int is_write)
{
  if(!srv->mounted){
    reply_status(srv, req->rcvid, FS_ERR_UNMOUNTED);
    return;
  }
  if(req->sender_pid <= 0 || srv->client_badge == 0 ||
     req->badge != (FS_BADGE_DATA | srv->client_badge)){
    reply_status(srv, req->rcvid, FS_ERR_BADF);
    return;
  }
  if(req->data[0] >= NOFILE){
    reply_status(srv, req->rcvid, FS_ERR_INVAL);
    return;
  }

  struct fs_client_proc *cp = fs_find_proc(srv, req->sender_pid);
  if(cp == 0){
    reply_status(srv, req->rcvid, FS_ERR_BADF);
    return;
  }
  int slot = cp->fd_ofd[(uint)req->data[0]];
  if(slot < 0 || slot >= NFILE || !srv->ofds[slot].used){
    reply_status(srv, req->rcvid, FS_ERR_BADF);
    return;
  }

  dispatch_ofd_io(srv, req, &srv->ofds[slot], req->data[1], is_write);
}

void
fs_server_run(struct fs_server *srv)
{
  struct ipc_request_msg req;
  while(ipc_loop_next(&srv->loop, &req) == EIPC_OK){
    if(req.tag == IPC_TAG_NOTIFY)
      continue;
    if(req.rcvid == 0)
      continue;

    // Strict badge-domain separation: user data-plane capabilities carry
    // FS_BADGE_DATA and can never invoke control-plane or raw-inum opcodes.
    if((req.badge & FS_BADGE_DATA) != 0){
      if(req.tag == FS_OP_DATA_READ)
        dispatch_data_rw(srv, &req, 0);
      else if(req.tag == FS_OP_DATA_WRITE)
        dispatch_data_rw(srv, &req, 1);
      else
        reply_status(srv, req.rcvid, EIPC_PERM);
      continue;
    }

    if(req.tag == FS_OP_PING){
      reply_status(srv, req.rcvid, FS_OK);
      continue;
    }
    if(req.tag == FS_OP_MOUNT){
      dispatch_mount(srv, &req);
      continue;
    }
    if(req.tag == FS_OP_FSCK){
      dispatch_fsck(srv, &req);
      continue;
    }
    if(req.tag < FS_OP_UNMOUNT || req.tag > FS_OP_OFD_WRITE ||
       req.tag == FS_OP_FSCK){
      reply_status(srv, req.rcvid, EIPC_INVAL);
      continue;
    }

    int src = check_session(srv, &req);
    if(src < 0){
      reply_status(srv, req.rcvid,
                   (req.tag == FS_OP_FORGET || req.tag == FS_OP_OFD_CLOSE ||
                    req.tag == FS_OP_OFD_EXIT) ? FS_OK : src);
      continue;
    }

    switch(req.tag){
    case FS_OP_UNMOUNT: {
      if(srv->ops->unmount == 0){
        reply_status(srv, req.rcvid, FS_ERR_NOSYS);
        break;
      }
      int rc = srv->ops->unmount(srv->ctx);
      if(rc != FS_ERR_BUSY && rc != FS_ERR_NOSYS){
        fs_ofd_reset(srv);
        srv->mounted = 0;
      }
      reply_status(srv, req.rcvid, rc);
      break;
    }
    case FS_OP_LOOKUP: {
      if(srv->ops->lookup == 0){
        reply_status(srv, req.rcvid, FS_ERR_NOSYS);
        break;
      }
      uint nlen = 0;
      int nrc = read_name_grant(srv, &req, &nlen);
      if(nrc != FS_OK){
        reply_status(srv, req.rcvid, nrc);
        break;
      }
      struct fs_node_info ni;
      memset(&ni, 0, sizeof(ni));
      int rc = srv->ops->lookup(srv->ctx, req.data[0],
                                srv->name_buf, nlen, &ni);
      if(rc == FS_OK)
        reply_node(srv, req.rcvid, &ni);
      else
        reply_status(srv, req.rcvid, rc);
      break;
    }
    case FS_OP_CREATE: {
      if(srv->ops->create == 0){
        reply_status(srv, req.rcvid, FS_ERR_NOSYS);
        break;
      }
      uint nlen = 0;
      int nrc = read_name_grant(srv, &req, &nlen);
      if(nrc != FS_OK || is_dot_or_dotdot(srv->name_buf, nlen)){
        reply_status(srv, req.rcvid, FS_ERR_INVAL);
        break;
      }
      struct fs_node_info ni;
      memset(&ni, 0, sizeof(ni));
      int rc = srv->ops->create(srv->ctx, req.data[0],
                                srv->name_buf, nlen,
                                (short)req.data[1], (int)req.data[2], &ni);
      if(rc == FS_OK)
        reply_node(srv, req.rcvid, &ni);
      else
        reply_status(srv, req.rcvid, rc);
      break;
    }
    case FS_OP_MKNOD: {
      if(srv->ops->mknod == 0){
        reply_status(srv, req.rcvid, FS_ERR_NOSYS);
        break;
      }
      uint nlen = 0;
      int nrc = read_name_grant(srv, &req, &nlen);
      if(nrc != FS_OK || is_dot_or_dotdot(srv->name_buf, nlen)){
        reply_status(srv, req.rcvid, FS_ERR_INVAL);
        break;
      }
      struct fs_node_info ni;
      memset(&ni, 0, sizeof(ni));
      int rc = srv->ops->mknod(srv->ctx, req.data[0],
                               srv->name_buf, nlen,
                               (short)req.data[1], (short)req.data[2], &ni);
      if(rc == FS_OK)
        reply_node(srv, req.rcvid, &ni);
      else
        reply_status(srv, req.rcvid, rc);
      break;
    }
    case FS_OP_UNLINK: {
      if(srv->ops->unlink == 0){
        reply_status(srv, req.rcvid, FS_ERR_NOSYS);
        break;
      }
      uint nlen = 0;
      int nrc = read_name_grant(srv, &req, &nlen);
      if(nrc != FS_OK || is_dot_or_dotdot(srv->name_buf, nlen)){
        reply_status(srv, req.rcvid, FS_ERR_INVAL);
        break;
      }
      int rc = srv->ops->unlink(srv->ctx, req.data[0], srv->name_buf, nlen);
      reply_status(srv, req.rcvid, rc);
      break;
    }
    case FS_OP_LINK: {
      if(srv->ops->link == 0){
        reply_status(srv, req.rcvid, FS_ERR_NOSYS);
        break;
      }
      uint nlen = 0;
      int nrc = read_name_grant(srv, &req, &nlen);
      if(nrc != FS_OK || is_dot_or_dotdot(srv->name_buf, nlen)){
        reply_status(srv, req.rcvid, FS_ERR_INVAL);
        break;
      }
      int rc = srv->ops->link(srv->ctx, req.data[0], req.data[1],
                              srv->name_buf, nlen);
      reply_status(srv, req.rcvid, rc);
      break;
    }
    case FS_OP_READ:
      dispatch_read_common(srv, &req, 0);
      break;
    case FS_OP_READDIR:
      dispatch_read_common(srv, &req, 1);
      break;
    case FS_OP_WRITE:
      dispatch_write(srv, &req);
      break;
    case FS_OP_STAT: {
      if(srv->ops->stat == 0){
        reply_status(srv, req.rcvid, FS_ERR_NOSYS);
        break;
      }
      struct fs_stat_info st;
      memset(&st, 0, sizeof(st));
      int rc = srv->ops->stat(srv->ctx, req.data[0], &st);
      if(rc == FS_OK)
        reply_stat(srv, req.rcvid, &st);
      else
        reply_status(srv, req.rcvid, rc);
      break;
    }
    case FS_OP_TRUNC: {
      if(srv->ops->trunc == 0){
        reply_status(srv, req.rcvid, FS_ERR_NOSYS);
        break;
      }
      int rc = srv->ops->trunc(srv->ctx, req.data[0]);
      reply_status(srv, req.rcvid, rc);
      break;
    }
    case FS_OP_FORGET:
      if(srv->ops->forget != 0)
        srv->ops->forget(srv->ctx, req.data[0], req.data[1]);
      reply_status(srv, req.rcvid, FS_OK);
      break;
    case FS_OP_OFD_OPEN:
      dispatch_ofd_open(srv, &req);
      break;
    case FS_OP_OFD_DUP:
      dispatch_ofd_dup(srv, &req);
      break;
    case FS_OP_OFD_CLOSE:
      dispatch_ofd_close(srv, &req);
      break;
    case FS_OP_OFD_FORK:
      dispatch_ofd_fork(srv, &req);
      break;
    case FS_OP_OFD_EXIT:
      dispatch_ofd_exit(srv, &req);
      break;
    case FS_OP_OFD_READ:
      dispatch_ctrl_ofd_rw(srv, &req, 0);
      break;
    case FS_OP_OFD_WRITE:
      dispatch_ctrl_ofd_rw(srv, &req, 1);
      break;
    default:
      reply_status(srv, req.rcvid, EIPC_INVAL);
      break;
    }
  }
}
