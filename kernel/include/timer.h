#ifndef __TIMER_H
#define __TIMER_H

#include "types.h"
#include "spinlock.h"

extern struct spinlock tickslock;
extern uint ticks;

struct tms {
               long utime;  /* user time */
               long stime;  /* system time */
               long cutime; /* user time of children */
               long cstime; /* system time of children */
};
struct uname {
    #define UNAME_LEN 65
    char sysname[UNAME_LEN];
    char nodename[UNAME_LEN];
    char release[UNAME_LEN];
    char version[UNAME_LEN];
    char machine[UNAME_LEN];
    char domainname[UNAME_LEN];
};

struct timeval {
               uint64      tv_sec;     /* seconds */
               uint64      tv_usec;    /* microseconds */
           };

void timerinit();
void set_next_timeout();
void timer_tick();

#define SEC2USEC    1000000
#define CLOCK_FREQ  100000


#endif
