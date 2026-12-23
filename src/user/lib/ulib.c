#include "kernel/include/types.h"
#include "include/stat.h"
#include "include/fcntl.h"
#include "kernel/include/riscv.h"
#include "kernel/include/vm.h"
#include "kernel/include/param.h"
#include "include/fs_param.h"
#include "kernel/include/ipc.h"
#include "abi/fs_abi.h"
#include "abi/vfs_abi.h"
#include "user/lib/user.h"

// Process environment vector initialized by start() from kernel envp.
char **environ;

// Cached fd 0 classification for gets(): 0 = unknown, 1 = non-device, 2 = T_DEVICE.
// Invalidated whenever ulib mutates fd 0 via open/close/dup/pipe.
static int stdin_kind;

// Per-image cached capability slot for CAP_NAME_VFSD (-1 = unresolved).
static int cached_vfs_cap = -1;

int
vfs_cap(void)
{
  int c = cached_vfs_cap;
  if(c >= 0)
    return c;
  c = ipc_cap_find(CAP_NAME_VFSD);
  if(c >= 0)
    cached_vfs_cap = c;
  return c;
}

static int
ulib_vfs_call(const struct ipc_request_msg *req, struct ipc_reply_msg *resp)
{
  int c = vfs_cap();
  if(c < 0)
    return EIPC_NOENT;
  int rc = ipc_call(c, req, resp);
  if(rc == EIPC_INVAL || rc == EIPC_PERM){
    int nc = ipc_cap_find(CAP_NAME_VFSD);
    if(nc < 0){
      cached_vfs_cap = -1;
    } else if(nc != c){
      cached_vfs_cap = nc;
      rc = ipc_call(nc, req, resp);
    }
  }
  return rc;
}

static int
ulib_vfs_call_caps(const struct ipc_request_msg *req, struct ipc_reply_msg *resp,
                   int max_caps)
{
  int c = vfs_cap();
  if(c < 0)
    return EIPC_NOENT;
  int rc = ipc_call_caps(c, req, resp, max_caps);
  if(rc == EIPC_INVAL || rc == EIPC_PERM){
    int nc = ipc_cap_find(CAP_NAME_VFSD);
    if(nc < 0){
      cached_vfs_cap = -1;
    } else if(nc != c){
      cached_vfs_cap = nc;
      rc = ipc_call_caps(nc, req, resp, max_caps);
    }
  }
  return rc;
}

static int
ulib_vfs_call_grant(const struct ipc_request_msg *req, struct ipc_reply_msg *resp,
                    const struct ipc_grant *grants, int ngrants)
{
  int c = vfs_cap();
  if(c < 0)
    return EIPC_NOENT;
  int rc = ipc_call_grant(c, req, resp, grants, ngrants);
  if(rc == EIPC_INVAL || rc == EIPC_PERM){
    int nc = ipc_cap_find(CAP_NAME_VFSD);
    if(nc < 0){
      cached_vfs_cap = -1;
    } else if(nc != c){
      cached_vfs_cap = nc;
      rc = ipc_call_grant(nc, req, resp, grants, ngrants);
    }
  }
  return rc;
}

// Per-FD fast-path routing cache (VFS_FS_NONE = vfsd-mediated or unknown;
// VFS_FS_XV6..VFS_FS_FAT32 = regular T_FILE served directly by backend FS).
static uint8  fd_route_fs[NOFILE];
static uint64 fd_route_epoch[NOFILE];

// Cached per-FS data-plane CAP_W slot + 1 (0 = not yet acquired in this image).
static uint8  fs_data_cap_p1[VFS_FS_MAX];
static uint64 fs_data_epoch[VFS_FS_MAX];

static void
ulib_sync_vfs_epoch(uint64 epoch)
{
  if(epoch == 0)
    return;
  for(uint t = VFS_FS_XV6; t < VFS_FS_MAX; t++){
    if(fs_data_cap_p1[t] > 0 && fs_data_epoch[t] != epoch){
      ipc_close((int)fs_data_cap_p1[t] - 1);
      fs_data_cap_p1[t] = 0;
      fs_data_epoch[t] = 0;
    }
  }
  for(int fd = 0; fd < NOFILE; fd++){
    if(fd_route_fs[fd] != VFS_FS_NONE && fd_route_epoch[fd] != epoch){
      fd_route_fs[fd] = VFS_FS_NONE;
      fd_route_epoch[fd] = 0;
    }
  }
}

static void
ulib_clear_fd_route(int fd)
{
  if(fd >= 0 && fd < NOFILE){
    fd_route_fs[fd] = VFS_FS_NONE;
    fd_route_epoch[fd] = 0;
  }
}

static void
ulib_cache_fd_route(int fd, uint64 d0)
{
  if(fd < 0 || fd >= NOFILE)
    return;
  uint64 epoch = VFS_ROUTE_EPOCH(d0);
  uint fstype = VFS_ROUTE_FS(d0);
  ulib_sync_vfs_epoch(epoch);
  if(fstype >= VFS_FS_XV6 && fstype < VFS_FS_MAX && epoch > 0){
    fd_route_fs[fd] = (uint8)fstype;
    fd_route_epoch[fd] = epoch;
  } else {
    ulib_clear_fd_route(fd);
  }
}

static int
ulib_ensure_fs_cap(uint fstype, uint64 expected_epoch, int force_new)
{
  if(fstype < VFS_FS_XV6 || fstype >= VFS_FS_MAX)
    return -1;
  if(!force_new && fs_data_cap_p1[fstype] > 0 &&
     (expected_epoch == 0 || fs_data_epoch[fstype] == expected_epoch))
    return (int)fs_data_cap_p1[fstype] - 1;

  if(fs_data_cap_p1[fstype] > 0 && expected_epoch > 0 &&
     fs_data_epoch[fstype] != expected_epoch){
    ipc_close((int)fs_data_cap_p1[fstype] - 1);
    fs_data_cap_p1[fstype] = 0;
    fs_data_epoch[fstype] = 0;
  }

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_DATA_CAP;
  req.data[0] = (uint64)fstype;
  req.data[1] = force_new ? 1ULL : 0ULL;

  if(ulib_vfs_call_caps(&req, &resp, 1) != EIPC_OK ||
     resp.status < 0 || resp.status >= NOIPC || resp.data[0] == 0)
    return -1;

  ulib_sync_vfs_epoch(resp.data[0]);
  fs_data_cap_p1[fstype] = (uint8)(resp.status + 1);
  fs_data_epoch[fstype] = resp.data[0];
  return resp.status;
}

static int
vfs_rw_slow(int fd, void *buf, int n, int is_write)
{
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = is_write ? VFS_OP_WRITE : VFS_OP_READ;
  req.data[0] = (uint64)fd;
  req.data[1] = (uint64)n;

  int rc;
  if(n == 0){
    rc = ulib_vfs_call(&req, &resp);
  } else {
    grant.va = (uint64)buf;
    grant.len = (uint32)n;
    grant.flags = is_write ? IPC_GRANT_R : IPC_GRANT_W;
    rc = ulib_vfs_call_grant(&req, &resp, &grant, 1);
  }
  if(rc != EIPC_OK)
    return -1;
  if(resp.status >= 0 && resp.data[0] != 0)
    ulib_cache_fd_route(fd, resp.data[0]);
  else if(resp.status < 0)
    ulib_clear_fd_route(fd);
  return resp.status;
}

static int
ulib_rw(int fd, void *buf, int n, int is_write)
{
  if(fd < 0 || fd >= NOFILE || n < 0)
    return -1;

  uint fstype = fd_route_fs[fd];
  if(fstype < VFS_FS_XV6 || fstype >= VFS_FS_MAX)
    return vfs_rw_slow(fd, buf, n, is_write);

  int dcap = ulib_ensure_fs_cap(fstype, fd_route_epoch[fd], 0);
  if(dcap < 0)
    return vfs_rw_slow(fd, buf, n, is_write);

  uint64 op_tag = is_write ? FS_OP_DATA_WRITE : FS_OP_DATA_READ;
  if(n == 0){
    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.tag = op_tag;
    req.data[0] = (uint64)fd;
    req.data[1] = 0;

    int rc = ipc_call(dcap, &req, &resp);
    if(rc == EIPC_INVAL || rc == EIPC_PERM){
      fs_data_cap_p1[fstype] = 0;
      dcap = ulib_ensure_fs_cap(fstype, fd_route_epoch[fd], 1);
      if(dcap < 0)
        return vfs_rw_slow(fd, buf, 0, is_write);
      rc = ipc_call(dcap, &req, &resp);
    }
    if(rc != EIPC_OK){
      if(rc == EIPC_DEAD)
        ulib_clear_fd_route(fd);
      return -1;
    }
    if(resp.status == FS_ERR_BADF || resp.status == FS_ERR_UNMOUNTED){
      ulib_clear_fd_route(fd);
      return vfs_rw_slow(fd, buf, 0, is_write);
    }
    return (resp.status < 0) ? -1 : 0;
  }

  uint32 done = 0;
  uchar *p = (uchar *)buf;
  while(done < (uint32)n){
    uint32 chunk = (uint32)n - done;
    if(chunk > FS_DATA_CHUNK)
      chunk = FS_DATA_CHUNK;

    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    struct ipc_grant grant;
    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.tag = op_tag;
    req.data[0] = (uint64)fd;
    req.data[1] = (uint64)chunk;
    grant.va = (uint64)(p + done);
    grant.len = chunk;
    grant.flags = is_write ? IPC_GRANT_R : IPC_GRANT_W;

    int rc = ipc_call_grant(dcap, &req, &resp, &grant, 1);
    if(rc == EIPC_INVAL || rc == EIPC_PERM){
      fs_data_cap_p1[fstype] = 0;
      dcap = ulib_ensure_fs_cap(fstype, fd_route_epoch[fd], 1);
      if(dcap < 0){
        int rem = vfs_rw_slow(fd, p + done, (int)((uint32)n - done), is_write);
        if(rem < 0)
          return (done > 0) ? (int)done : -1;
        return (int)(done + (uint32)rem);
      }
      rc = ipc_call_grant(dcap, &req, &resp, &grant, 1);
    }
    if(rc != EIPC_OK){
      if(rc == EIPC_DEAD)
        ulib_clear_fd_route(fd);
      return (done > 0) ? (int)done : -1;
    }

    if(resp.status == FS_ERR_NOSPC ||
       resp.status == FS_ERR_UNMOUNTED ||
       resp.status == FS_ERR_BADF){
      if(resp.status != FS_ERR_NOSPC)
        ulib_clear_fd_route(fd);
      int rem = vfs_rw_slow(fd, p + done, (int)((uint32)n - done), is_write);
      if(rem < 0)
        return (done > 0) ? (int)done : -1;
      return (int)(done + (uint32)rem);
    }

    if(resp.status < 0)
      return (done > 0) ? (int)done : -1;

    if(is_write){
      if(resp.status > 0)
        done += (uint32)resp.status;
      if(resp.status != (int)chunk)
        return (done > 0) ? (int)done : -1;
    } else {
      if(resp.status == 0)
        break;
      done += (uint32)resp.status;
      if((uint32)resp.status < chunk)
        break;
    }
  }
  return (int)done;
}

int
exec(const char *path, char **argv)
{
  return execve(path, argv, environ);
}

int
open(const char *path, int omode)
{
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_OPEN;
  req.data[0] = (uint64)omode;

  grant.va = (uint64)path;
  grant.len = MAXPATH;
  grant.flags = IPC_GRANT_R;

  if(ulib_vfs_call_grant(&req, &resp, &grant, 1) != EIPC_OK)
    return -1;
  if(resp.status >= 0){
    if(resp.status == 0)
      stdin_kind = 0;
    ulib_cache_fd_route(resp.status, resp.data[0]);
  }
  return resp.status;
}

int
read(int fd, void *buf, int n)
{
  return ulib_rw(fd, buf, n, 0);
}

int
getdents(int fd, void *buf, int n)
{
  if(fd < 0 || fd >= NOFILE || n < 0)
    return -1;

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_GETDENTS;
  req.data[0] = (uint64)fd;
  req.data[1] = (uint64)n;

  if(n == 0){
    if(ulib_vfs_call(&req, &resp) != EIPC_OK)
      return -1;
    return resp.status;
  }

  grant.va = (uint64)buf;
  grant.len = (uint32)n;
  grant.flags = IPC_GRANT_W;

  if(ulib_vfs_call_grant(&req, &resp, &grant, 1) != EIPC_OK)
    return -1;
  return resp.status;
}

int
write(int fd, const void *buf, int n)
{
  return ulib_rw(fd, (void *)buf, n, 1);
}

int
close(int fd)
{
  if(fd < 0 || fd >= NOFILE)
    return -1;

  ulib_clear_fd_route(fd);

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_CLOSE;
  req.data[0] = (uint64)fd;

  if(ulib_vfs_call(&req, &resp) != EIPC_OK)
    return -1;
  if(fd == 0)
    stdin_kind = 0;
  return resp.status;
}

int
dup(int fd)
{
  if(fd < 0 || fd >= NOFILE)
    return -1;

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_DUP;
  req.data[0] = (uint64)fd;

  if(ulib_vfs_call(&req, &resp) != EIPC_OK)
    return -1;
  if(resp.status >= 0){
    if(resp.status == 0)
      stdin_kind = 0;
    ulib_cache_fd_route(resp.status, resp.data[0]);
  }
  return resp.status;
}

int
fstat(int fd, struct stat *st)
{
  if(fd < 0 || fd >= NOFILE)
    return -1;

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_FSTAT;
  req.data[0] = (uint64)fd;

  grant.va = (uint64)st;
  grant.len = sizeof(struct stat);
  grant.flags = IPC_GRANT_W;

  if(ulib_vfs_call_grant(&req, &resp, &grant, 1) != EIPC_OK)
    return -1;
  return resp.status;
}

int
pipe(int *p)
{
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_PIPE;

  grant.va = (uint64)p;
  grant.len = 2 * sizeof(int);
  grant.flags = IPC_GRANT_W;

  if(ulib_vfs_call_grant(&req, &resp, &grant, 1) != EIPC_OK)
    return -1;
  if(resp.status == 0){
    ulib_clear_fd_route(p[0]);
    ulib_clear_fd_route(p[1]);
    if(p[0] == 0 || p[1] == 0)
      stdin_kind = 0;
  }
  return resp.status;
}

static int
vfs_path1_call(uint64 tag, const char *path, uint64 d0, uint64 d1)
{
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = tag;
  req.data[0] = d0;
  req.data[1] = d1;

  grant.va = (uint64)path;
  grant.len = MAXPATH;
  grant.flags = IPC_GRANT_R;

  if(ulib_vfs_call_grant(&req, &resp, &grant, 1) != EIPC_OK)
    return -1;
  return resp.status;
}

int
chdir(const char *path)
{
  return vfs_path1_call(VFS_OP_CHDIR, path, 0, 0);
}

int
mkdir(const char *path)
{
  return vfs_path1_call(VFS_OP_MKDIR, path, 0, 0);
}

int
mknod(const char *path, short major, short minor)
{
  return vfs_path1_call(VFS_OP_MKNOD, path, (uint64)(int)major, (uint64)(int)minor);
}

int
unlink(const char *path)
{
  return vfs_path1_call(VFS_OP_UNLINK, path, 0, 0);
}

int
umount(const char *path)
{
  return vfs_path1_call(VFS_OP_UMOUNT, path, 0, 0);
}

int
link(const char *old, const char *new)
{
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grants[2];

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_LINK;

  grants[0].va = (uint64)old;
  grants[0].len = MAXPATH;
  grants[0].flags = IPC_GRANT_R;
  grants[1].va = (uint64)new;
  grants[1].len = MAXPATH;
  grants[1].flags = IPC_GRANT_R;

  if(ulib_vfs_call_grant(&req, &resp, grants, 2) != EIPC_OK)
    return -1;
  return resp.status;
}

int
mount(const char *fstype, const char *path, int dev)
{
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grants[2];

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_MOUNT;
  req.data[0] = (uint64)dev;

  grants[0].va = (uint64)fstype;
  grants[0].len = VFS_MAX_FSTYPE;
  grants[0].flags = IPC_GRANT_R;
  grants[1].va = (uint64)path;
  grants[1].len = MAXPATH;
  grants[1].flags = IPC_GRANT_R;

  if(ulib_vfs_call_grant(&req, &resp, grants, 2) != EIPC_OK)
    return -1;
  return resp.status;
}

int
fsck(const char *fstype, int dev)
{
  if(fstype == 0)
    return -1;

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_FSCK;
  req.data[0] = (uint64)dev;

  grant.va = (uint64)fstype;
  grant.len = VFS_MAX_FSTYPE;
  grant.flags = IPC_GRANT_R;

  if(ulib_vfs_call_grant(&req, &resp, &grant, 1) != EIPC_OK)
    return -1;
  return resp.status;
}

//
// wrapper so that it's OK if main() does not call exit().
//
void
start(int argc, char **argv, char **envp)
{
  extern int main(int, char**, char**);
  environ = envp;
  main(argc, argv, envp);
  exit(0);
}

char*
strcpy(char *s, const char *t)
{
  char *os;

  os = s;
  while((*s++ = *t++) != 0)
    ;
  return os;
}

int
strcmp(const char *p, const char *q)
{
  while(*p && *p == *q)
    p++, q++;
  return (uchar)*p - (uchar)*q;
}

uint
strlen(const char *s)
{
  int n;

  for(n = 0; s[n]; n++)
    ;
  return n;
}

typedef uint64 __attribute__((__may_alias__)) u64_alias;

void*
memset(void *dst, int c, uint n)
{
  uchar *cdst = (uchar *)dst;
  uchar byte = (uchar)c;

  while(n > 0 && ((uint64)cdst & 7) != 0){
    *cdst++ = byte;
    n--;
  }
  if(n >= 8){
    uint64 word = (uint64)byte * 0x0101010101010101ULL;
    u64_alias *wdst = (u64_alias *)cdst;
    while(n >= 8){
      *wdst++ = word;
      n -= 8;
    }
    cdst = (uchar *)wdst;
  }
  while(n-- > 0)
    *cdst++ = byte;
  return dst;
}

char*
strchr(const char *s, char c)
{
  for(; *s; s++)
    if(*s == c)
      return (char*)s;
  return 0;
}

char*
gets(char *buf, int max)
{
  int i, cc;
  char c;

  if(max <= 0)
    return buf;

  if(max > 2){
    if(stdin_kind == 0){
      struct stat st;
      stdin_kind = (fstat(0, &st) == 0 && st.type == T_DEVICE) ? 2 : 1;
    }
    if(stdin_kind == 2){
      // Canonical console device always returns at most one line ending at '\n',
      // avoiding per-byte IPC round-trips without over-reading past line end.
      for(i = 0; i + 1 < max; ){
        cc = read(0, buf + i, max - 1 - i);
        if(cc < 1)
          break;
        i += cc;
        if(buf[i - 1] == '\n' || buf[i - 1] == '\r')
          break;
      }
      buf[i] = '\0';
      return buf;
    }
  }

  for(i=0; i+1 < max; ){
    cc = read(0, &c, 1);
    if(cc < 1)
      break;
    buf[i++] = c;
    if(c == '\n' || c == '\r')
      break;
  }
  buf[i] = '\0';
  return buf;
}

int
stat(const char *n, struct stat *st)
{
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grants[2];

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_STAT;

  grants[0].va = (uint64)n;
  grants[0].len = MAXPATH;
  grants[0].flags = IPC_GRANT_R;
  grants[1].va = (uint64)st;
  grants[1].len = sizeof(struct stat);
  grants[1].flags = IPC_GRANT_W;

  if(ulib_vfs_call_grant(&req, &resp, grants, 2) != EIPC_OK)
    return -1;
  return resp.status;
}

int
atoi(const char *s)
{
  int n;

  n = 0;
  while('0' <= *s && *s <= '9')
    n = n*10 + *s++ - '0';
  return n;
}

void*
memmove(void *vdst, const void *vsrc, int n)
{
  uchar *d;
  const uchar *s;
  uint rem;

  if(n <= 0 || vdst == vsrc)
    return vdst;

  d = (uchar *)vdst;
  s = (const uchar *)vsrc;
  rem = (uint)n;

  if((uint64)s < (uint64)d && (uint64)s + rem > (uint64)d){
    s += rem;
    d += rem;
    if((((uint64)d ^ (uint64)s) & 7) == 0){
      while(rem > 0 && ((uint64)d & 7) != 0){
        *--d = *--s;
        rem--;
      }
      while(rem >= 8){
        d -= 8;
        s -= 8;
        *(u64_alias *)d = *(const u64_alias *)s;
        rem -= 8;
      }
    }
    while(rem-- > 0)
      *--d = *--s;
  } else {
    if((((uint64)d ^ (uint64)s) & 7) == 0){
      while(rem > 0 && ((uint64)d & 7) != 0){
        *d++ = *s++;
        rem--;
      }
      while(rem >= 8){
        *(u64_alias *)d = *(const u64_alias *)s;
        d += 8;
        s += 8;
        rem -= 8;
      }
    }
    while(rem-- > 0)
      *d++ = *s++;
  }
  return vdst;
}

int
memcmp(const void *s1, const void *s2, uint n)
{
  const uchar *p1 = (const uchar *)s1;
  const uchar *p2 = (const uchar *)s2;

  if((((uint64)p1 ^ (uint64)p2) & 7) == 0){
    while(n > 0 && ((uint64)p1 & 7) != 0){
      if(*p1 != *p2)
        return (int)*p1 - (int)*p2;
      p1++;
      p2++;
      n--;
    }
    while(n >= 8){
      if(*(const u64_alias *)p1 != *(const u64_alias *)p2)
        break;
      p1 += 8;
      p2 += 8;
      n -= 8;
    }
  }
  while(n-- > 0){
    if(*p1 != *p2)
      return (int)*p1 - (int)*p2;
    p1++;
    p2++;
  }
  return 0;
}

void *
memcpy(void *dst, const void *src, uint n)
{
  return memmove(dst, src, n);
}

char *
sbrk(int n) {
  return sys_sbrk(n, SBRK_EAGER);
}

char *
sbrklazy(int n) {
  return sys_sbrk(n, SBRK_LAZY);
}

