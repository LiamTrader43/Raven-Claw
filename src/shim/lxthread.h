#pragma once
/* The game's threads (pthread.c), as checkpoints (snapshot.c) see them. */
#include "../common.h"
#include <windows.h>

typedef struct lx_thread {
    /* pthread_t is a pointer to this, so it never moves or goes away. */
    DWORD tid;                    /* the thread's id for the game (mutex owners, gettid): kept across loads */
    HANDLE os;                    /* the Windows thread running it now (a load replaces it) */
    DWORD os_tid;
    SYSV void *(*start)(void *);
    void *arg;
    void *ret;
    size_t stack;
    volatile LONG detached;
    volatile LONG done;           /* start() has returned: futex word for pthread_join */
    HANDLE wake;                  /* auto-reset event: futex waits sleep on it */
    volatile LONG safe;           /* sleeping in a futex wait or sleep(): may be stopped and restored there */
    volatile LONG exited;         /* the Windows thread has ended (or is ending) */
    int64_t cpu_adjust;           /* added to the Windows thread's CPU time (100 ns): kept across loads */
    bool game;                    /* created by the game (or its main thread), not FMOD's or a driver's */
    bool is_main;
    struct lx_thread *next;       /* every thread, under g_lx_threads_lock */
} lx_thread;

extern SRWLOCK g_lx_threads_lock;
extern lx_thread *g_lx_threads;

lx_thread *lx_self(void);
void lx_thread_register_main(void);
DWORD lx_gettid(void);
/* sleep() and friends: the thread may be stopped and restored inside */
void lx_safe_begin(void);
void lx_safe_end(void);
/* futexes: wait while *addr == val (ms: INFINITE or a timeout); 0 = woken,
 * 1 = *addr differed, -1 = timed out */
int lx_futex_wait(volatile LONG *addr, LONG val, DWORD ms);
/* CPU-time clocks as the game sees them (100 ns): a load sets them back */
int64_t lx_cpu_thread(lx_thread *t);
int64_t lx_cpu_process(void);
void lx_cpu_process_set(int64_t v);
void lx_futex_wake(volatile LONG *addr, int n);
