
#include "include/kalloc.h"
#include "include/memlayout.h"
#include "include/param.h"
#include "include/printf.h"
#include "include/proc.h"
#include "include/riscv.h"
#include "include/spinlock.h"
#include "include/string.h"
#include "include/syscall.h"
#include "include/timer.h"
#include "include/types.h"

extern int exec(char* path, char** argv);

uint64 sys_exec(void) {
  char path[FAT32_MAX_PATH], *argv[MAXARG];
  int i;
  uint64 uargv, uarg;

  if (argstr(0, path, FAT32_MAX_PATH) < 0 || argaddr(1, &uargv) < 0) {
    return -1;
  }
  memset(argv, 0, sizeof(argv));
  for (i = 0;; i++) {
    if (i >= NELEM(argv)) {
      goto bad;
    }
    if (fetchaddr(uargv + sizeof(uint64) * i, (uint64*)&uarg) < 0) {
      goto bad;
    }
    if (uarg == 0) {
      argv[i] = 0;
      break;
    }
    argv[i] = kalloc();
    if (argv[i] == 0) goto bad;
    if (fetchstr(uarg, argv[i], PGSIZE) < 0) goto bad;
  }

  int ret = exec(path, argv);

  for (i = 0; i < NELEM(argv) && argv[i] != 0; i++) kfree(argv[i]);

  return ret;

bad:
  for (i = 0; i < NELEM(argv) && argv[i] != 0; i++) kfree(argv[i]);
  return -1;
}

uint64 sys_exit(void) {
  int n;
  if (argint(0, &n) < 0) return -1;
  exit(n);
  return 0;  // not reached
}

uint64 sys_getpid(void) { return myproc()->pid; }

uint64 sys_fork(void) { return fork(); }

uint64 sys_wait(void) {
  uint64 p;
  if (argaddr(0, &p) < 0) return -1;
  return wait(p);
}

uint64 sys_sbrk(void) {
  int addr;
  int n;

  if (argint(0, &n) < 0) return -1;
  addr = myproc()->sz;
  if (growproc(n) < 0) return -1;
  return addr;
}

uint64 sys_sleep(void) {
  int n;
  uint ticks0;

  if (argint(0, &n) < 0) return -1;
  acquire(&tickslock);
  ticks0 = ticks;
  while (ticks - ticks0 < n) {
    if (myproc()->killed) {
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}

uint64 sys_kill(void) {
  int pid;

  if (argint(0, &pid) < 0) return -1;
  return kill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64 sys_uptime(void) {
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

uint64 sys_trace(void) {
  int mask;
  if (argint(0, &mask) < 0) {
    return -1;
  }
  myproc()->tmask = mask;
  return 0;
}

#include "include/timer.h"
uint64 sys_times(void) {
  uint64 addr;
  argaddr(0, &addr);
  struct tms tms;
  tms.utime = tms.stime = tms.cstime = tms.cutime = ticks;
  memmove((void*)addr, &tms, sizeof(struct tms));
  return 0;
}

uint64 sys_uname(void) {
  uint64 addr;
  argaddr(0, &addr);
  struct uname un;
  memmove(un.sysname, "Tomorin", UNAME_LEN);
  memmove(un.nodename, "Anno", UNAME_LEN);
  memmove(un.release, "Lana", UNAME_LEN);
  memmove(un.version, "Riki", UNAME_LEN);
  memmove(un.machine, "Soyo", UNAME_LEN);
  memmove(un.domainname, "!!!!!", UNAME_LEN);
  memmove((void*)addr, &un, sizeof(struct uname));
  return 0;
}

#include "include/proc.h"
#include "include/vm.h"

uint64 sys_clone(void) {
  int i, pid;
  struct proc* np;
  struct proc* p = myproc();

  // Allocate process.
  if ((np = allocproc()) == NULL) {
    return -1;
  }

  // Copy user memory from parent to child.
  if (uvmcopy(p->pagetable, np->pagetable, np->kpagetable, p->sz) < 0) {
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;

  np->parent = p;

  // copy tracing mask from parent.
  np->tmask = p->tmask;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  uint64 stack_addr = NULL;
  argaddr(1, &stack_addr);
  if (stack_addr != NULL) {
    uint64 arg = NULL;
    uint64 func = NULL;
    copyin(p->pagetable, (char*)&func, stack_addr, sizeof(func));
    copyin(p->pagetable, (char*)&arg, stack_addr + 8, sizeof(arg));
    // printf("%p\n", func);
    np->trapframe->epc = func;
    np->trapframe->a1 = arg;
  }

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for (i = 0; i < NOFILE; i++)
    if (p->ofile[i]) np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = edup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;

  np->state = RUNNABLE;

  release(&np->lock);

  return pid;
}

uint64 sys_wait4(void) {
  int pid;
  argint(0, &pid);
  uint64 addr;
  argaddr(1, &addr);
  return wait4(pid, addr);
}

uint64 sys_sched_yield(void) {
  yield();
  return 0;
}

uint64 sys_gettimeofday(void) {
  uint64 addr;
  argaddr(0, &addr);
  uint64 htick = r_time();
  struct timeval tv;
  tv.tv_sec = htick / CLOCK_FREQ;
  tv.tv_usec = (htick % CLOCK_FREQ) * SEC2USEC / CLOCK_FREQ;
  // printf("%d %d\n", tv.tv_sec, tv.tv_usec);
  memmove((char*)addr, &tv, sizeof(struct timeval));

  return 0;
}

uint64 sys_nanosleep(void) {
  uint ticks0;

  uint64 addr;
  argaddr(0, &addr);
  struct timeval tv;
  memmove(&tv, (char*)addr, sizeof(struct timeval));
  int n = (tv.tv_sec * SEC2USEC + tv.tv_usec) / CLOCK_FREQ;

  acquire(&tickslock);
  ticks0 = ticks;
  while (ticks - ticks0 < n) {
    if (myproc()->killed) {
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}

uint64 sys_brk(void) {
  int addr;
  int n;

  argint(0, &n);
  addr = myproc()->sz;
  if (n == 0) return addr;

  // printf("%d, %d\n", n, addr);
  n = n - addr;
  growproc(n);

  return addr;
}

uint64 sys_mmap(void) {
  uint64 addr;
  int length;
  int prot;
  int flags;
  int fd;
  // uint64 offset;

  argint(1, &length);
  argint(2, &prot);
  argint(3, &flags);
  argint(4, &fd);

  addr = myproc()->sz;
  growproc(length);

  if (fd != NULL) {
    struct proc* p = myproc();
    struct file* f = p->ofile[fd];
    eread(f->ep, 0, addr, 0, length);
  }
  return addr;
}

uint64 sys_munmap(void) {
  uint64 addr;
  int length;

  argaddr(0, &addr);
  argint(1, &length);
  length = PGROUNDUP(length);

  growproc(-length);

  return 0;
}