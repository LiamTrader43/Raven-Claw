/* libpthread on Win32 primitives.
 *
 * Every blocking primitive is built on one futex (lx_futex_wait/wake): the
 * waiter puts a node on its own stack into a bucket list and sleeps on its
 * thread's own event. All of that state is in memory a checkpoint copies (the
 * objects themselves, the threads' stacks and the bucket table, in .ghb) and
 * the event belongs to the logical thread, not the Windows one, so a thread
 * stopped in a wait can be restored into it later on another Windows thread
 * (snapshot.c): it wakes, finds it wasn't woken and waits again. Windows'
 * SRW locks and condition variables can't be used for this: their waiters
 * are woken by Windows thread id.
 *
 * Linux code often initialises these objects statically to all-zero bytes
 * (PTHREAD_MUTEX_INITIALIZER etc.), so all-zero is a valid initial state.
 *
 * pthread_mutex_t (40 bytes), glibc offsets we keep:
 *   +0 lock word (0 free, 1 locked, 2 locked with waiters)
 *   +4 recursion count   +8 owner thread id   +16 __kind (1 = recursive)
 * pthread_cond_t (48):  +0 sequence number
 * pthread_rwlock_t (56): +0 state (readers, or -1 for a writer), +4 writer's id
 * sem_t (32):           +0 count
 */
#include "lx.h"
#include "registry.h"
#include "lxthread.h"
#include "../snapshot.h"

#define LX_ETIMEDOUT_RC LX_ETIMEDOUT

static __declspec(thread) lx_thread *t_self;
SRWLOCK g_lx_threads_lock = SRWLOCK_INIT;
lx_thread *g_lx_threads;

static lx_thread *thread_new(void) {
    lx_thread *t = calloc(1, sizeof *t);
    t->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    return t;
}

static void thread_list_add(lx_thread *t) {
    AcquireSRWLockExclusive(&g_lx_threads_lock);
    t->next = g_lx_threads;
    g_lx_threads = t;
    ReleaseSRWLockExclusive(&g_lx_threads_lock);
}

/* A thread we did not create (FMOD's, a driver's) calling into game code. */
static lx_thread *self_slow(void) {
    lx_thread *t = thread_new();
    t->tid = t->os_tid = GetCurrentThreadId();
    t->detached = 1;
    t_self = t;
    thread_list_add(t);
    return t;
}

void lx_thread_register_main(void) {
    lx_thread *t = thread_new();
    t->tid = t->os_tid = GetCurrentThreadId();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &t->os, 0, FALSE, DUPLICATE_SAME_ACCESS);
    t->detached = 1;
    t->game = t->is_main = true;
    t_self = t;
    thread_list_add(t);
}

#pragma clang section bss = ".ghb" text = ".ghc"

lx_thread *lx_self(void) { return t_self ? t_self : self_slow(); }
static lx_thread *self_thread(void) { return lx_self(); }
DWORD lx_gettid(void) { return lx_self()->tid; }
void lx_safe_begin(void) { lx_self()->safe = 1; }
void lx_safe_end(void) { lx_self()->safe = 0; }

/* ---- futex ---- */
typedef struct fx_node {
    struct fx_node *next;
    volatile LONG *addr;
    lx_thread *t;
    volatile LONG woken;
} fx_node;
typedef struct { volatile LONG lock; fx_node *head; } fx_bucket;
#define FX_BUCKETS 512
static fx_bucket g_fx[FX_BUCKETS];

static fx_bucket *fx_bucket_for(volatile LONG *addr) {
    uintptr_t a = (uintptr_t)addr;
    return &g_fx[((a >> 3) ^ (a >> 12)) & (FX_BUCKETS - 1)];
}
static void fx_lock(fx_bucket *b) {
    for (int spins = 0; InterlockedExchange(&b->lock, 1); spins++) {
        if (spins < 64) YieldProcessor();
        else SwitchToThread();
    }
}
static void fx_unlock(fx_bucket *b) { InterlockedExchange(&b->lock, 0); }

int lx_futex_wait(volatile LONG *addr, LONG val, DWORD ms) {
    lx_thread *t = self_thread();
    fx_bucket *b = fx_bucket_for(addr);
    fx_node n = {.addr = addr, .t = t};
    fx_lock(b);
    if (*addr != val) { fx_unlock(b); return 1; }
    n.next = b->head;
    b->head = &n;
    fx_unlock(b);
    ULONGLONG t0 = ms == INFINITE ? 0 : GetTickCount64();
    for (;;) {
        DWORD left = INFINITE;
        if (ms != INFINITE) {
            ULONGLONG gone = GetTickCount64() - t0;
            left = gone >= ms ? 0 : (DWORD)(ms - gone);
        }
        if (!n.woken && left) {
            t->safe = 1;
            WaitForSingleObject(t->wake, left);
            t->safe = 0;
        }
        if (n.woken) return 0;
        if (!left) {
            fx_lock(b);
            bool woken = n.woken;
            if (!woken)
                for (fx_node **pp = &b->head; *pp; pp = &(*pp)->next)
                    if (*pp == &n) { *pp = n.next; break; }
            fx_unlock(b);
            return woken ? 0 : -1;
        }
    }
}

void lx_futex_wake(volatile LONG *addr, int count) {
    fx_bucket *b = fx_bucket_for(addr);
    for (;;) {
        HANDLE ev[32];
        int k = 0;
        bool more = false;
        fx_lock(b);
        for (fx_node **pp = &b->head; *pp;) {
            fx_node *n = *pp;
            if (n->addr != addr) { pp = &n->next; continue; }
            if (!count || k == ARRAY_LEN(ev)) { more = count > 0; break; }
            *pp = n->next;
            ev[k++] = n->t->wake;
            n->woken = 1;  /* the waiter may return (and its node vanish) from here on */
            count--;
        }
        fx_unlock(b);
        for (int i = 0; i < k; i++) SetEvent(ev[i]);
        if (!more) return;
    }
}

/* Milliseconds from now to an absolute CLOCK_REALTIME deadline as the game
 * sees it (lags while paused). */
static DWORD abstime_to_ms(const lx_timespec *abs) {
    int64_t now_ns = lx_realtime_ns();
    int64_t when_ns = abs->tv_sec * 1000000000LL + abs->tv_nsec;
    int64_t ms = (when_ns - now_ns + 999999) / 1000000;
    return ms <= 0 ? 0 : ms > 0x7FFFFFFF ? INFINITE - 1 : (DWORD)ms;
}

#pragma clang section bss = "" text = ""

/* ---- keys (thread-specific data) ---- */
#define MAX_KEYS 1024
static SYSV void (*g_key_dtor[MAX_KEYS])(void *);
static volatile LONG g_key_used[MAX_KEYS];
static __declspec(thread) void *t_keys[MAX_KEYS];

static SYSV int sh_pthread_key_create(unsigned *key, SYSV void (*dtor)(void *)) {
    for (unsigned i = 1; i < MAX_KEYS; i++) {
        if (!InterlockedCompareExchange(&g_key_used[i], 1, 0)) {
            g_key_dtor[i] = dtor;
            *key = i;
            return 0;
        }
    }
    return LX_EAGAIN;
}
static SYSV int sh_pthread_key_delete(unsigned key) {
    if (key >= MAX_KEYS) return LX_EINVAL;
    g_key_dtor[key] = NULL;
    InterlockedExchange(&g_key_used[key], 0);
    return 0;
}
static SYSV void *sh_pthread_getspecific(unsigned key) { return key < MAX_KEYS ? t_keys[key] : NULL; }
static SYSV int sh_pthread_setspecific(unsigned key, const void *v) {
    if (key >= MAX_KEYS) return LX_EINVAL;
    t_keys[key] = (void *)v;
    return 0;
}
static void run_tls_dtors(void);
static void run_key_dtors(void) {
    for (int round = 0; round < 4; round++) {
        bool any = false;
        for (unsigned i = 1; i < MAX_KEYS; i++) {
            void *v = t_keys[i];
            if (v && g_key_dtor[i]) { t_keys[i] = NULL; g_key_dtor[i](v); any = true; }
        }
        if (!any) break;
    }
}

/* ---- threads ---- */
static void run_tls_dtors(void);
static void run_key_dtors(void);

/* start() returned or pthread_exit(): tell joiners, then end the Windows
 * thread, unless a checkpoint exists: that may still need this thread (its
 * stack, and the thread itself if the checkpoint is loaded), so it waits
 * here, where it may be stopped, for good. */
static __declspec(noreturn) void thread_finish(lx_thread *t) {
    run_tls_dtors();
    run_key_dtors();
    InterlockedExchange(&t->done, 1);
    lx_futex_wake(&t->done, 0x7FFFFFFF);
    if (snapshot_exists()) {
        for (;;) {
            t->safe = 1;
            Sleep(INFINITE);
        }
    }
    InterlockedExchange(&t->exited, 1);
    ExitThread(0);
}

static DWORD WINAPI thread_entry(void *p) {
    lx_thread *t = p;
    t_self = t;
    t->ret = t->start(t->arg);
    thread_finish(t);
}

/* pthread_attr_t (56 bytes) layout we use: +0 detachstate, +8 stacksize. */
typedef struct { int detach; int pad; size_t stack; uint8_t rest[40]; } lx_attr;

static SYSV int sh_pthread_attr_init(lx_attr *a) { memset(a, 0, sizeof *a); a->stack = 8 << 20; return 0; }
static SYSV int sh_pthread_attr_destroy(lx_attr *a) { return 0; }
static SYSV int sh_pthread_attr_setdetachstate(lx_attr *a, int s) { a->detach = s; return 0; }
static SYSV int sh_pthread_attr_setstacksize(lx_attr *a, size_t s) { a->stack = s; return 0; }
static SYSV int sh_pthread_attr_setstack(lx_attr *a, void *addr, size_t s) {
    LOGD("pthread_attr_setstack: caller-provided stack ignored (size %zu kept)", s);
    a->stack = s;
    return 0;
}
static SYSV int sh_pthread_attr_setinheritsched(lx_attr *a, int v) { return 0; }
static SYSV int sh_pthread_attr_setschedparam(lx_attr *a, const void *p) { return 0; }
static SYSV int sh_pthread_attr_setschedpolicy(lx_attr *a, int p) { return 0; }

static SYSV int sh_pthread_create(lx_thread **out, const lx_attr *attr, SYSV void *(*start)(void *), void *arg) {
    lx_thread *t = thread_new();
    t->start = start;
    t->arg = arg;
    t->stack = attr && attr->stack ? attr->stack : (8 << 20);
    if (t->stack < (1 << 20)) t->stack = 1 << 20;
    t->detached = attr && attr->detach == 1;
    t->game = true;
    /* Without STACK_SIZE_PARAM_IS_A_RESERVATION the whole stack is committed
     * up front, which Linux code needs (it never touches guard pages in order). */
    t->os = CreateThread(NULL, t->stack, thread_entry, t, CREATE_SUSPENDED, &t->os_tid);
    if (!t->os) { CloseHandle(t->wake); free(t); return LX_EAGAIN; }
    t->tid = t->os_tid;
    thread_list_add(t);
    *out = t;
    LOGD("pthread_create: tid %lu entry %p stack %zu", t->tid, (void *)start, t->stack);
    ResumeThread(t->os);
    return 0;
}

#pragma clang section text = ".ghc"

/* lx_thread records are never freed: a checkpoint may bring a joined thread back. */
static SYSV int sh_pthread_join(lx_thread *t, void **ret) {
    if (!t) return LX_ESRCH;
    while (!t->done) lx_futex_wait(&t->done, 0, INFINITE);
    if (ret) *ret = t->ret;
    return 0;
}

static SYSV int sh_pthread_timedjoin_np(lx_thread *t, void **ret, const lx_timespec *abs) {
    if (!t) return LX_ESRCH;
    while (!t->done) {
        DWORD ms = abstime_to_ms(abs);
        if (!ms) return LX_ETIMEDOUT_RC;
        lx_futex_wait(&t->done, 0, ms);
    }
    return sh_pthread_join(t, ret);
}

static SYSV int sh_pthread_detach(lx_thread *t) {
    if (!t) return LX_ESRCH;
    InterlockedExchange(&t->detached, 1);
    return 0;
}

static SYSV lx_thread *sh_pthread_self(void) { return self_thread(); }
static SYSV int sh_pthread_equal(lx_thread *a, lx_thread *b) { return a == b; }

#pragma clang section text = ""

static SYSV void sh_pthread_exit(void *ret) {
    lx_thread *t = self_thread();
    t->ret = ret;
    thread_finish(t);
}

static SYSV int sh_pthread_cancel(lx_thread *t) { LOGW("pthread_cancel ignored (tid %lu)", t ? t->tid : 0); return 0; }
static SYSV int sh_pthread_kill(lx_thread *t, int sig) { return (sig == 0 || !t) ? 0 : 0; }
static SYSV int sh_pthread_setcanceltype(int type, int *old) { if (old) *old = 0; return 0; }
static SYSV int sh_pthread_sigmask(int how, const void *set, void *old) { if (old) memset(old, 0, 128); return 0; }

#pragma clang section text = ".ghc"

/* ---- mutex ---- */
typedef struct {
    volatile LONG lock;
    unsigned count;
    DWORD owner;
    unsigned nusers;
    int kind;
    int spins;
    void *pad[2];
} lx_mutex;
_Static_assert(sizeof(lx_mutex) == 40, "lx_mutex layout");

static SYSV int sh_pthread_mutexattr_init(int *a) { *a = 0; return 0; }
static SYSV int sh_pthread_mutexattr_destroy(int *a) { return 0; }
static SYSV int sh_pthread_mutexattr_settype(int *a, int kind) { *a = kind; return 0; }

static SYSV int sh_pthread_mutex_init(lx_mutex *m, const int *attr) {
    memset(m, 0, sizeof *m);
    m->kind = attr ? *attr : 0;
    return 0;
}
static SYSV int sh_pthread_mutex_destroy(lx_mutex *m) { return 0; }

static void mutex_acquire(lx_mutex *m) {
    if (InterlockedCompareExchange(&m->lock, 1, 0) == 0) return;
    for (int i = 0; i < 100; i++) {
        YieldProcessor();
        if (m->lock == 0 && InterlockedCompareExchange(&m->lock, 1, 0) == 0) return;
    }
    while (InterlockedExchange(&m->lock, 2) != 0) lx_futex_wait(&m->lock, 2, INFINITE);
}
static void mutex_release(lx_mutex *m) {
    if (InterlockedExchange(&m->lock, 0) == 2) lx_futex_wake(&m->lock, 1);
}

static SYSV int sh_pthread_mutex_lock(lx_mutex *m) {
    DWORD me = lx_gettid();
    if (m->owner == me) {
        if ((m->kind & 3) == 1) { m->count++; return 0; }
        if ((m->kind & 3) == 2) return LX_EDEADLK;
    }
    mutex_acquire(m);
    m->owner = me;
    m->count = 1;
    return 0;
}
static SYSV int sh_pthread_mutex_trylock(lx_mutex *m) {
    DWORD me = lx_gettid();
    if (m->owner == me && (m->kind & 3) == 1) { m->count++; return 0; }
    if (InterlockedCompareExchange(&m->lock, 1, 0) != 0) return LX_EBUSY;
    m->owner = me;
    m->count = 1;
    return 0;
}
static SYSV int sh_pthread_mutex_unlock(lx_mutex *m) {
    if (m->owner != lx_gettid()) {
        if ((m->kind & 3) == 2 || (m->kind & 3) == 1) return LX_EPERM;
    }
    if (--m->count > 0 && (m->kind & 3) == 1) return 0;
    m->count = 0;
    m->owner = 0;
    mutex_release(m);
    return 0;
}

/* ---- condition variables ---- */
typedef struct { volatile LONG seq; uint8_t rest[44]; } lx_cond;
_Static_assert(sizeof(lx_cond) == 48, "lx_cond layout");

static int cond_wait_ms(lx_cond *c, lx_mutex *m, DWORD ms) {
    LONG seq = c->seq;
    unsigned count = m->count;
    DWORD owner = m->owner;
    m->owner = 0;
    m->count = 0;
    mutex_release(m);
    int r = lx_futex_wait(&c->seq, seq, ms);
    mutex_acquire(m);
    m->owner = owner;
    m->count = count;
    return r < 0 ? LX_ETIMEDOUT_RC : 0;
}
static SYSV int sh_pthread_cond_init(lx_cond *c, const void *attr) { memset(c, 0, sizeof *c); return 0; }
static SYSV int sh_pthread_cond_destroy(lx_cond *c) { return 0; }
static SYSV int sh_pthread_cond_wait(lx_cond *c, lx_mutex *m) { return cond_wait_ms(c, m, INFINITE); }
static SYSV int sh_pthread_cond_timedwait(lx_cond *c, lx_mutex *m, const lx_timespec *abs) {
    return cond_wait_ms(c, m, abstime_to_ms(abs));
}
static SYSV int sh_pthread_cond_signal(lx_cond *c) {
    InterlockedIncrement(&c->seq);
    lx_futex_wake(&c->seq, 1);
    return 0;
}
static SYSV int sh_pthread_cond_broadcast(lx_cond *c) {
    InterlockedIncrement(&c->seq);
    lx_futex_wake(&c->seq, 0x7FFFFFFF);
    return 0;
}

/* ---- rwlock ---- */
typedef struct { volatile LONG state; DWORD writer; uint8_t rest[48]; } lx_rwlock;
_Static_assert(sizeof(lx_rwlock) == 56, "lx_rwlock layout");
static SYSV int sh_pthread_rwlock_init(lx_rwlock *l, const void *a) { memset(l, 0, sizeof *l); return 0; }
static SYSV int sh_pthread_rwlock_destroy(lx_rwlock *l) { return 0; }
static SYSV int sh_pthread_rwlock_rdlock(lx_rwlock *l) {
    for (;;) {
        LONG v = l->state;
        if (v >= 0 && InterlockedCompareExchange(&l->state, v + 1, v) == v) return 0;
        if (v < 0) lx_futex_wait(&l->state, v, INFINITE);
    }
}
static SYSV int sh_pthread_rwlock_wrlock(lx_rwlock *l) {
    for (;;) {
        if (InterlockedCompareExchange(&l->state, -1, 0) == 0) { l->writer = lx_gettid(); return 0; }
        LONG v = l->state;
        if (v != 0) lx_futex_wait(&l->state, v, INFINITE);
    }
}
static SYSV int sh_pthread_rwlock_unlock(lx_rwlock *l) {
    if (l->state == -1 && l->writer == lx_gettid()) {
        l->writer = 0;
        InterlockedExchange(&l->state, 0);
    } else {
        InterlockedDecrement(&l->state);
    }
    lx_futex_wake(&l->state, 0x7FFFFFFF);
    return 0;
}

/* ---- once ---- */
static SYSV int sh_pthread_once(volatile LONG *once, SYSV void (*fn)(void)) {
    if (*once == 2) return 0;
    if (InterlockedCompareExchange(once, 1, 0) == 0) {
        fn();
        InterlockedExchange(once, 2);
        lx_futex_wake(once, 0x7FFFFFFF);
        return 0;
    }
    while (*once == 1) lx_futex_wait(once, 1, INFINITE);
    return 0;
}

/* ---- semaphores ---- */
typedef struct { volatile LONG count; uint8_t rest[28]; } lx_sem;
_Static_assert(sizeof(lx_sem) == 32, "lx_sem layout");
static SYSV int sh_sem_init(lx_sem *s, int pshared, unsigned value) {
    memset(s, 0, sizeof *s);
    s->count = (LONG)value;
    return 0;
}
static SYSV int sh_sem_destroy(lx_sem *s) { return 0; }
static SYSV int sh_sem_post(lx_sem *s) {
    InterlockedIncrement(&s->count);
    lx_futex_wake(&s->count, 1);
    return 0;
}
static bool sem_take(lx_sem *s) {
    for (;;) {
        LONG v = s->count;
        if (v <= 0) return false;
        if (InterlockedCompareExchange(&s->count, v - 1, v) == v) return true;
    }
}
static SYSV int sh_sem_wait(lx_sem *s) {
    while (!sem_take(s)) lx_futex_wait(&s->count, 0, INFINITE);
    return 0;
}
static SYSV int sh_sem_trywait(lx_sem *s) { return sem_take(s) ? 0 : lx_fail(LX_EAGAIN); }
static SYSV int sh_sem_timedwait(lx_sem *s, const lx_timespec *abs) {
    while (!sem_take(s)) {
        DWORD ms = abstime_to_ms(abs);
        if (!ms) return lx_fail(LX_ETIMEDOUT);
        lx_futex_wait(&s->count, 0, ms);
    }
    return 0;
}
static SYSV int sh_sem_getvalue(lx_sem *s, int *v) { *v = s->count; return 0; }

#pragma clang section text = ""

/* Named semaphores: within this process only. */
static struct { char name[64]; lx_sem *s; } g_named_sem[32];
static SRWLOCK g_named_lock = SRWLOCK_INIT;
__attribute__((used)) static SYSV lx_sem *sem_open_impl(sysv_va *ap) {
    const char *name = va_ptr(ap);
    int oflag = va_int(ap);
    unsigned value = 0;
    if (oflag & LX_O_CREAT) { va_gp(ap); value = (unsigned)va_gp(ap); }
    if (name[0] == '/') name++;
    lx_sem *r = NULL;
    AcquireSRWLockExclusive(&g_named_lock);
    for (int i = 0; i < 32 && !r; i++)
        if (g_named_sem[i].s && !strcmp(g_named_sem[i].name, name)) {
            if ((oflag & LX_O_CREAT) && (oflag & LX_O_EXCL)) { lx_errno = LX_EEXIST; ReleaseSRWLockExclusive(&g_named_lock); return NULL; }
            r = g_named_sem[i].s;
        }
    if (!r && (oflag & LX_O_CREAT))
        for (int i = 0; i < 32 && !r; i++)
            if (!g_named_sem[i].s) {
                r = gh_calloc(1, sizeof *r);
                r->count = (LONG)value;
                snprintf(g_named_sem[i].name, sizeof g_named_sem[i].name, "%s", name);
                g_named_sem[i].s = r;
            }
    ReleaseSRWLockExclusive(&g_named_lock);
    if (!r) lx_errno = LX_ENOENT;
    return r;
}
SYSV_VARIADIC(sh_sem_open, sem_open_impl)
static SYSV int sh_sem_close(lx_sem *s) { return 0; }
static SYSV int sh_sem_unlink(const char *name) { return 0; }

/* C++11 thread_local destructors. */
typedef struct tls_dtor { SYSV void (*fn)(void *); void *obj; struct tls_dtor *next; } tls_dtor;
static __declspec(thread) tls_dtor *t_tls_dtors;
static SYSV int sh___cxa_thread_atexit_impl(SYSV void (*fn)(void *), void *obj, void *dso) {
    tls_dtor *d = gh_malloc(sizeof *d);  /* in the game's heap: checkpoints restore the list */
    d->fn = fn;
    d->obj = obj;
    d->next = t_tls_dtors;
    t_tls_dtors = d;
    return 0;
}
static void run_tls_dtors(void) {
    while (t_tls_dtors) {
        tls_dtor *d = t_tls_dtors;
        t_tls_dtors = d->next;
        d->fn(d->obj);
        gh_free(d);
    }
}

static const shim_entry k_pthread[] = {
    SHIM(pthread_key_create), SHIM_AS("__pthread_key_create", sh_pthread_key_create), SHIM(pthread_key_delete),
    SHIM(pthread_getspecific), SHIM(pthread_setspecific),
    SHIM(pthread_attr_init), SHIM(pthread_attr_destroy), SHIM(pthread_attr_setdetachstate),
    SHIM(pthread_attr_setstacksize), SHIM(pthread_attr_setstack), SHIM(pthread_attr_setinheritsched),
    SHIM(pthread_attr_setschedparam), SHIM(pthread_attr_setschedpolicy),
    SHIM(pthread_create), SHIM(pthread_join), SHIM(pthread_timedjoin_np), SHIM(pthread_detach), SHIM(pthread_self),
    SHIM(pthread_equal), SHIM(pthread_exit), SHIM(pthread_cancel), SHIM(pthread_kill), SHIM(pthread_setcanceltype),
    SHIM(pthread_sigmask),
    SHIM(pthread_mutexattr_init), SHIM(pthread_mutexattr_destroy), SHIM(pthread_mutexattr_settype),
    SHIM(pthread_mutex_init), SHIM(pthread_mutex_destroy), SHIM(pthread_mutex_lock), SHIM(pthread_mutex_trylock),
    SHIM(pthread_mutex_unlock),
    SHIM(pthread_cond_init), SHIM(pthread_cond_destroy), SHIM(pthread_cond_wait), SHIM(pthread_cond_timedwait),
    SHIM(pthread_cond_signal), SHIM(pthread_cond_broadcast),
    SHIM(pthread_rwlock_init), SHIM(pthread_rwlock_destroy), SHIM(pthread_rwlock_rdlock), SHIM(pthread_rwlock_wrlock),
    SHIM(pthread_rwlock_unlock), SHIM(pthread_once),
    SHIM(sem_init), SHIM(sem_destroy), SHIM(sem_post), SHIM(sem_wait), SHIM(sem_trywait), SHIM(sem_timedwait),
    SHIM(sem_getvalue), SHIM(sem_open), SHIM(sem_close), SHIM(sem_unlink), SHIM(__cxa_thread_atexit_impl),
};

SHIM_TABLE(pthread) { REGISTER_TABLE(k_pthread); }
