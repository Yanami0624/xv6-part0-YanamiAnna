//
// File-system system calls.
// Mostly argument checking, since we don't trust
// user code, and calls into file.c and fs.c.
//

#include "include/fat32.h"
#include "include/fcntl.h"
#include "include/file.h"
#include "include/param.h"
#include "include/pipe.h"
#include "include/printf.h"
#include "include/proc.h"
#include "include/riscv.h"
#include "include/sleeplock.h"
#include "include/spinlock.h"
#include "include/stat.h"
#include "include/string.h"
#include "include/syscall.h"
#include "include/types.h"
#include "include/vm.h"

// Fetch the nth word-sized system call argument as a file descriptor
// and return both the descriptor and the corresponding struct file.
static int argfd(int n, int* pfd, struct file** pf) {
  int fd;
  struct file* f;

  if (argint(n, &fd) < 0) return -1;
  if (fd < 0 || fd >= NOFILE || (f = myproc()->ofile[fd]) == NULL) return -1;
  if (pfd) *pfd = fd;
  if (pf) *pf = f;
  return 0;
}

// Allocate a file descriptor for the given file.
// Takes over file reference from caller on success.
static int fdalloc(struct file* f) {
  int fd;
  struct proc* p = myproc();

  for (fd = 0; fd < NOFILE; fd++) {
    if (p->ofile[fd] == 0) {
      p->ofile[fd] = f;
      return fd;
    }
  }
  return -1;
}

uint64 sys_dup(void) {
  struct file* f;
  int fd;

  if (argfd(0, 0, &f) < 0) return -1;
  if ((fd = fdalloc(f)) < 0) return -1;
  filedup(f);
  return fd;
}

uint64 sys_read(void) {
  struct file* f;
  int n;
  uint64 p;

  if (argfd(0, 0, &f) < 0 || argint(2, &n) < 0 || argaddr(1, &p) < 0) return -1;
  return fileread(f, p, n);
}

uint64 sys_write(void) {
  struct file* f;
  int n;
  uint64 p;

  if (argfd(0, 0, &f) < 0 || argint(2, &n) < 0 || argaddr(1, &p) < 0) return -1;

  return filewrite(f, p, n);
}

uint64 sys_close(void) {
  int fd;
  struct file* f;

  if (argfd(0, &fd, &f) < 0) return -1;
  myproc()->ofile[fd] = 0;
  fileclose(f);
  return 0;
}

uint64 sys_fstat(void) {
  struct file* f;
  uint64 st;  // user pointer to struct stat

  if (argfd(0, 0, &f) < 0 || argaddr(1, &st) < 0) return -1;
  return filestat(f, st);
}

static struct dirent* create(char* path, short type, int mode) {
  struct dirent *ep, *dp;
  char name[FAT32_MAX_FILENAME + 1];

  if ((dp = enameparent(path, name)) == NULL) return NULL;

  if (type == T_DIR) {
    mode = ATTR_DIRECTORY;
  } else if (mode & O_RDONLY) {
    mode = ATTR_READ_ONLY;
  } else {
    mode = 0;
  }

  elock(dp);
  if ((ep = ealloc(dp, name, mode)) == NULL) {
    eunlock(dp);
    eput(dp);
    return NULL;
  }

  if ((type == T_DIR && !(ep->attribute & ATTR_DIRECTORY)) ||
      (type == T_FILE && (ep->attribute & ATTR_DIRECTORY))) {
    eunlock(dp);
    eput(ep);
    eput(dp);
    return NULL;
  }

  eunlock(dp);
  eput(dp);

  elock(ep);
  return ep;
}

uint64 sys_open(void) {
  char path[FAT32_MAX_PATH];
  int fd, omode;
  struct file* f;
  struct dirent* ep;

  if (argstr(0, path, FAT32_MAX_PATH) < 0 || argint(1, &omode) < 0) return -1;

  if (omode & O_CREATE) {
    ep = create(path, T_FILE, omode);
    if (ep == NULL) {
      return -1;
    }
  } else {
    if ((ep = ename(path)) == NULL) {
      return -1;
    }
    elock(ep);
    if ((ep->attribute & ATTR_DIRECTORY) && omode != O_RDONLY) {
      eunlock(ep);
      eput(ep);
      return -1;
    }
  }

  if ((f = filealloc()) == NULL || (fd = fdalloc(f)) < 0) {
    if (f) {
      fileclose(f);
    }
    eunlock(ep);
    eput(ep);
    return -1;
  }

  if (!(ep->attribute & ATTR_DIRECTORY) && (omode & O_TRUNC)) {
    etrunc(ep);
  }

  f->type = FD_ENTRY;
  f->off = (omode & O_APPEND) ? ep->file_size : 0;
  f->ep = ep;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);

  eunlock(ep);

  return fd;
}

uint64 sys_mkdir(void) {
  char path[FAT32_MAX_PATH];
  struct dirent* ep;

  if (argstr(0, path, FAT32_MAX_PATH) < 0 ||
      (ep = create(path, T_DIR, 0)) == 0) {
    return -1;
  }
  eunlock(ep);
  eput(ep);
  return 0;
}

int get_abspath(struct dirent* de, char* path_buf, int buf_size) {
  if (de == NULL || de->parent == NULL) {
    if (buf_size < 2) {
      return -1;
    }
    strncpy(path_buf, "/", buf_size);
    return 0;
  }
  if (get_abspath(de->parent, path_buf, buf_size) < 0) {
    return -1;
  }
  int parent_len = strlen(path_buf);

  if (parent_len > 1) {
    if (parent_len + 1 >= buf_size) {
      return -1;
    }
    path_buf[parent_len++] = '/';
    path_buf[parent_len] = '\0';
  }

  safestrcpy(path_buf + parent_len, de->filename, buf_size - parent_len);
  return 0;
}

#include "include/fcntl.h"
int get_path(char* path, int fd) {
  if(path[0] == '/') return 0;
  if(path[0] == '.' && path[1] == '/') path += 2;

  char base_path[FAT32_MAX_PATH];
  struct dirent* base_de = NULL;
  // 相对当前目录进行定位
  if (fd == AT_FDCWD) {
    base_de = myproc()->cwd;
  }
  else {
    if (fd < 0 || fd >= NOFILE) {
      return -1;
    }
    struct file* f = myproc()->ofile[fd];
    if (f == NULL || !(f->ep->attribute & ATTR_DIRECTORY)) {
      return -1;
    }
    base_de = f->ep;
  }
  if (get_abspath(base_de, base_path, FAT32_MAX_PATH) < 0) {
    return -1;
  }
  char final_path[FAT32_MAX_PATH];

  safestrcpy(final_path, base_path, FAT32_MAX_PATH);
  int base_len = strlen(final_path);

  if (base_len > 1) {
    if (base_len + 1 >= sizeof(final_path)) {
      return -1;
    }
    final_path[base_len++] = '/';
    final_path[base_len] = '\0';
  }

  safestrcpy(final_path + base_len, path, FAT32_MAX_PATH - base_len);
  safestrcpy(path, final_path, FAT32_MAX_PATH);

  return 0;
}

uint64 sys_mkdirat(void) {
  char path[FAT32_MAX_PATH];
  int dirfd;
  struct dirent* ep;

  argint(0, &dirfd);
  argstr(1, path, FAT32_MAX_PATH);

  get_path(path, dirfd);
  ep = create(path, T_DIR, 0);

  eunlock(ep);
  eput(ep);
  return 0;
}

uint64 sys_chdir(void) {
  char path[FAT32_MAX_PATH];
  struct dirent* ep;
  struct proc* p = myproc();

  if (argstr(0, path, FAT32_MAX_PATH) < 0 || (ep = ename(path)) == NULL) {
    return -1;
  }
  elock(ep);
  if (!(ep->attribute & ATTR_DIRECTORY)) {
    eunlock(ep);
    eput(ep);
    return -1;
  }
  eunlock(ep);
  eput(p->cwd);
  p->cwd = ep;
  return 0;
}

uint64 sys_pipe(void) {
  uint64 fdarray;  // user pointer to array of two integers
  struct file *rf, *wf;
  int fd0, fd1;
  struct proc* p = myproc();

  if (argaddr(0, &fdarray) < 0) return -1;
  if (pipealloc(&rf, &wf) < 0) return -1;
  fd0 = -1;
  if ((fd0 = fdalloc(rf)) < 0 || (fd1 = fdalloc(wf)) < 0) {
    if (fd0 >= 0) p->ofile[fd0] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  // if(copyout(p->pagetable, fdarray, (char*)&fd0, sizeof(fd0)) < 0 ||
  //    copyout(p->pagetable, fdarray+sizeof(fd0), (char *)&fd1, sizeof(fd1)) <
  //    0){
  if (copyout2(fdarray, (char*)&fd0, sizeof(fd0)) < 0 ||
      copyout2(fdarray + sizeof(fd0), (char*)&fd1, sizeof(fd1)) < 0) {
    p->ofile[fd0] = 0;
    p->ofile[fd1] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  return 0;
}

// To open console device.
uint64 sys_dev(void) {
  int fd, omode;
  int major, minor;
  struct file* f;

  if (argint(0, &omode) < 0 || argint(1, &major) < 0 || argint(2, &minor) < 0) {
    return -1;
  }

  if (omode & O_CREATE) {
    panic("dev file on FAT");
  }

  if (major < 0 || major >= NDEV) return -1;

  if ((f = filealloc()) == NULL || (fd = fdalloc(f)) < 0) {
    if (f) fileclose(f);
    return -1;
  }

  f->type = FD_DEVICE;
  f->off = 0;
  f->ep = 0;
  f->major = major;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);

  return fd;
}

// To support ls command
uint64 sys_readdir(void) {
  struct file* f;
  uint64 p;

  if (argfd(0, 0, &f) < 0 || argaddr(1, &p) < 0) return -1;
  return dirnext(f, p);
}

// get absolute cwd string
uint64 sys_getcwd(void) {
  uint64 addr;
  int size;
  if (argaddr(0, &addr) < 0) return NULL;
  argint(1, &size);

  struct dirent* de = myproc()->cwd;
  char path[FAT32_MAX_PATH];

  char* s = path + sizeof(path) - 1;
  *s = '\0';

  if (de->parent == NULL) {
    s--;
    *s = '/';
  } else {
    while (de->parent) {
      int len = strlen(de->filename);
      s -= len;
      if (s < path) return NULL;
      memmove(s, de->filename, len);

      s--;
      if (s < path) return NULL;
      *s = '/';

      de = de->parent;
    }
  }

  if (strlen(s) >= size) return NULL;
  if (copyout2(addr, s, strlen(s)) < 0) return NULL;

  return addr;
}
// Is the directory dp empty except for "." and ".." ?
static int isdirempty(struct dirent* dp) {
  struct dirent ep;
  int count;
  int ret;
  ep.valid = 0;
  ret = enext(dp, &ep, 2 * 32, &count);  // skip the "." and ".."
  return ret == -1;
}

uint64 sys_remove(void) {
  char path[FAT32_MAX_PATH];
  struct dirent* ep;
  int len;
  if ((len = argstr(0, path, FAT32_MAX_PATH)) <= 0) return -1;

  char* s = path + len - 1;
  while (s >= path && *s == '/') {
    s--;
  }
  if (s >= path && *s == '.' && (s == path || *--s == '/')) {
    return -1;
  }

  if ((ep = ename(path)) == NULL) {
    return -1;
  }
  elock(ep);
  if ((ep->attribute & ATTR_DIRECTORY) && !isdirempty(ep)) {
    eunlock(ep);
    eput(ep);
    return -1;
  }
  elock(ep->parent);  // Will this lead to deadlock?
  eremove(ep);
  eunlock(ep->parent);
  eunlock(ep);
  eput(ep);

  return 0;
}

// Must hold too many locks at a time! It's possible to raise a deadlock.
// Because this op takes some steps, we can't promise
uint64 sys_rename(void) {
  char old[FAT32_MAX_PATH], new[FAT32_MAX_PATH];
  if (argstr(0, old, FAT32_MAX_PATH) < 0 ||
      argstr(1, new, FAT32_MAX_PATH) < 0) {
    return -1;
  }

  struct dirent *src = NULL, *dst = NULL, *pdst = NULL;
  int srclock = 0;
  char* name;
  if ((src = ename(old)) == NULL || (pdst = enameparent(new, old)) == NULL ||
      (name = formatname(old)) == NULL) {
    goto fail;  // src doesn't exist || dst parent doesn't exist || illegal new
                // name
  }
  for (struct dirent* ep = pdst; ep != NULL; ep = ep->parent) {
    if (ep ==
        src) {  // In what universe can we move a directory into its child?
      goto fail;
    }
  }

  uint off;
  elock(src);  // must hold child's lock before acquiring parent's, because we
               // do so in other similar cases
  srclock = 1;
  elock(pdst);
  dst = dirlookup(pdst, name, &off);
  if (dst != NULL) {
    eunlock(pdst);
    if (src == dst) {
      goto fail;
    } else if (src->attribute & dst->attribute & ATTR_DIRECTORY) {
      elock(dst);
      if (!isdirempty(dst)) {  // it's ok to overwrite an empty dir
        eunlock(dst);
        goto fail;
      }
      elock(pdst);
    } else {  // src is not a dir || dst exists and is not an dir
      goto fail;
    }
  }

  if (dst) {
    eremove(dst);
    eunlock(dst);
  }
  memmove(src->filename, name, FAT32_MAX_FILENAME);
  emake(pdst, src, off);
  if (src->parent != pdst) {
    eunlock(pdst);
    elock(src->parent);
  }
  eremove(src);
  eunlock(src->parent);
  struct dirent* psrc =
      src->parent;  // src must not be root, or it won't pass the for-loop test
  src->parent = edup(pdst);
  src->off = off;
  src->valid = 1;
  eunlock(src);

  eput(psrc);
  if (dst) {
    eput(dst);
  }
  eput(pdst);
  eput(src);

  return 0;

fail:
  if (srclock) eunlock(src);
  if (dst) eput(dst);
  if (pdst) eput(pdst);
  if (src) eput(src);
  return -1;
}


uint64
sys_openat(void) {
  char path[FAT32_MAX_PATH];
  int dirfd, flags, mode, fd;
  struct file* f;
  struct dirent* ep;

  if (
    argint(0, &dirfd) < 0 ||
    argstr(1, path, FAT32_MAX_PATH) < 0 ||
    argint(2, &flags) < 0 ||
    argint(3, &mode) < 0
    ) {
    return -1;
  }

  if (strlen(path) == 0) {
    return -1;
  }

  if (get_path(path, dirfd) < 0) {
    return -1;
  }

  if (flags & O_CREATE) {
    ep = create(path, T_FILE, mode);
    if (ep == NULL) {
      return -1;
    }
  }
  else {
    if ((ep = ename(path)) == NULL) {
      return -1;
    }
    elock(ep);
    if ((ep->attribute & ATTR_DIRECTORY) && (flags & (O_WRONLY | O_RDWR))) {
      eunlock(ep);
      eput(ep);
      return -1;
    }
  }

  if ((f = filealloc()) == NULL || (fd = fdalloc(f)) < 0) {
    if (f) {
      fileclose(f);
    }
    eunlock(ep);
    eput(ep);
    return -1;
  }

  if (!(ep->attribute & ATTR_DIRECTORY) && (flags & O_TRUNC)) {
    etrunc(ep);
  }

  f->type = FD_ENTRY;
  f->off = (flags & O_APPEND) ? ep->file_size : 0;
  f->ep = ep;
  f->readable = !(flags & O_WRONLY);
  f->writable = (flags & O_WRONLY) || (flags & O_RDWR);

  eunlock(ep);

  return fd;
}

uint64 sys_dup2(void) {
  struct file* f;
  int new;

  if (argfd(0, 0, &f) < 0) return -1;
  argint(1, &new);
  myproc()->ofile[new] = f; 
  filedup(f);
  return new;
}

uint64
sys_getdents(void) {
  struct file *f;
  uint64 dirp64_addr;
  int len;
  const int reclen = sizeof(struct linux_dirent64);

  argfd(0, 0, &f);
  argaddr(1, &dirp64_addr);
  argint(2, &len);

  int nread = 0;
  while(nread + reclen < len) {
    struct dirent d;
    int cnt = 0;
    int ret = 0;

    elock(f->ep);
    while((ret = enext(f->ep, &d, f->off, &cnt)) == 0) {
      f->off += cnt * 32;
    }
    eunlock(f->ep);

    if(ret == -1)
      return nread;

    struct linux_dirent64 lde;
    lde.d_off = f->off;
    lde.d_reclen = reclen;
    if(d.attribute & ATTR_DIRECTORY)
      lde.d_type = DT_DIR;
    else
      lde.d_type = DT_REG;
    strncpy(lde.d_name, d.filename, FAT32_MAX_FILENAME + 1);

    memmove((char*)dirp64_addr, (char*)&lde, sizeof(lde));

    dirp64_addr += sizeof(lde);
    nread += sizeof(lde);
    f->off += cnt * 32;
  }

  return nread;
}

uint64 sys_unlinkat(void) {
  char path[FAT32_MAX_PATH];
  int dirfd, flags;
  struct dirent* ep;

  argint(0, &dirfd);
  argstr(1, path, FAT32_MAX_PATH);
  argint(2, &flags);

  get_path(path, dirfd);

  char* basename = path;
  char* p = path;

  while (*p) {
    if (*p == '/') {
      basename = p + 1;
    }
    p++;
  }
  if (strncmp(basename, ".", 1) == 0 || strncmp(basename, "..", 2) == 0) {
    return -1;
  }
  ep = ename(path);
  elock(ep);
  if (ep->attribute & ATTR_DIRECTORY) {
    eremove(ep);
  }

  elock(ep->parent);
  eremove(ep);
  eunlock(ep->parent);
  eunlock(ep);
  eput(ep);
  return 0;
}

struct mount mounts[NMOUNT];

int is_mounted(const struct dirent* de) {
    for (int i = 0; i < NMOUNT; i++) {
        if (mounts[i].used && mounts[i].de == de) {
            return 1;
        }
    }
    return 0;
}

int find_mount(const char* path) {
    for (int i = 0; i < NMOUNT; i++) {
        if (mounts[i].used && strncmp(mounts[i].path, path, FAT32_MAX_PATH) == 0) {
            return i;
        }
    }
    return -1;
}

uint64 
sys_mount(void) {
  char src[FAT32_MAX_PATH];
  char dst[FAT32_MAX_PATH];
  char fstype[32];
  int flags;
  uint64 data;

  argstr(0, src, FAT32_MAX_PATH);
  argstr(1, dst, FAT32_MAX_PATH);
  argstr(2, fstype, sizeof(fstype));
  argint(3, &flags);
  argaddr(4, &data);

  get_path(dst, AT_FDCWD);
  struct dirent* dst_ep = ename(dst);
  elock(dst_ep);

  int idx = -1;
  for (int i = 0; i < NMOUNT; i++) {
    if (!mounts[i].used) {
      idx = i;
      break;
    }
  }
  mounts[idx].de = edup(dst_ep);
  mounts[idx].used = 1;
  safestrcpy(mounts[idx].path, dst, FAT32_MAX_PATH);
  eunlock(dst_ep);
  eput(dst_ep);
  return 0;
}

uint64 
sys_umount(void) {
  char path[FAT32_MAX_PATH];
  int flags;

    argstr(0, path, FAT32_MAX_PATH);
    argint(1, &flags);

  get_path(path, AT_FDCWD);
  int idx = find_mount(path);

  if (mounts[idx].de) {
    eput(mounts[idx].de);
  }

  mounts[idx].de = NULL;
  safestrcpy(mounts[idx].path, "", FAT32_MAX_PATH);
  mounts[idx].used = 0;

  return 0;
}