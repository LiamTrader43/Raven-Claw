/* libpthread on Win32 primitives.
 *
 * Linux code often initialises these objects statically to all-zero bytes
 * (PTHREAD_MUTEX_INITIALIZER etc.), so the Windows objects stored inside them
 * must also be valid when zeroed: SRWLOCK and CONDITION_VARIABLE are.
 *
 * pthread_mutex_t (40 bytes), glibc offsets we keep:
 *   +4  recursion count   +8 owner thread id   +16 __kind (1 = recursive)
 *   +24 SRWLOCK (overlays glibc's unused list pointers)
 * pthread_cond_t (48):  +0 CONDITION_VARIABLE
 * pthread_rwlock_t (56): +0 SRWLOCK, +8 exclusive owner thread id
 * sem_t (32):           +0 HANDLE, +8 approximate count
 */
#include "lx.h"
#include "registry.h"

#define LX_ETIMEDOUT_RC LX_ETIMEDOUT

typedef struct lx_thread {
    HANDLE handle;
    DWORD tid;
    SYSV void *(*start)(void *);
    void *arg;
    void *ret;
    size_t stack;
    volatile LONG detached;
    volatile LONG finished;
} lx_thread;

static __declspec(thread) lx_thread *t_self;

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
static lx_thread *self_thread(void) {
    if (!t_self) {  /* main thread or a thread we did not create (FMOD, drivers) */
        t_self = calloc(1, sizeof *t_self);
        t_self->tid = GetCurrentThreadId();
        t_self->detached = 1;
    }
    return t_self;
}

static DWORD WINAPI thread_entry(void *p) {
    lx_thread *t = p;
    t_self = t;
    t->ret = t->start(t->arg);
    run_tls_dtors();
    run_key_dtors();
    InterlockedExchange(&t->finished, 1);
    if (t->detached) { CloseHandle(t->handle); free(t); }
    return 0;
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
    lx_thread *t = calloc(1, sizeof *t);
    t->start = start;
    t->arg = arg;
    t->stack = attr && attr->stack ? attr->stack : (8 << 20);
    if (t->stack < (1 << 20)) t->stack = 1 << 20;
    t->detached = attr && attr->detach == 1;
    /* Without STACK_SIZE_PARAM_IS_A_RESERVATION the whole stack is committed
     * up front, which Linux code needs (it never touches guard pages in order). */
    t->handle = CreateThread(NULL, t->stack, thread_entry, t, CREATE_SUSPENDED, &t->tid);
    if (!t->handle) { free(t); return LX_EAGAIN; }
    *out = t;
    LOGD("pthread_create: tid %lu entry %p stack %zu", t->tid, (void *)start, t->stack);
    ResumeThread(t->handle);
    return 0;
}

static SYSV int sh_pthread_join(lx_thread *t, void **ret) {
    if (!t || !t->handle) return LX_ESRCH;
    WaitForSingleObject(t->handle, INFINITE);
    if (ret) *ret = t->ret;
    CloseHandle(t->handle);
    free(t);
    return 0;
}

static DWORD abstime_to_ms(const lx_timespec *abs) {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    int64_t now_ns = ft_to_unix_sec(ft) * 1000000000LL + ft_to_unix_nsec(ft);
    int64_t when_ns = abs->tv_sec * 1000000000LL + abs->tv_nsec;
    int64_t ms = (when_ns - now_ns + 999999) / 1000000;
    return ms <= 0 ? 0 : ms > 0x7FFFFFFF ? INFINITE - 1 : (DWORD)ms;
}

static SYSV int sh_pthread_timedjoin_np(lx_thread *t, void **ret, const lx_timespec *abs) {
    if (!t || !t->handle) return LX_ESRCH;
    if (WaitForSingleObject(t->handle, abstime_to_ms(abs)) == WAIT_TIMEOUT) return LX_ETIMEDOUT_RC;
    return sh_pthread_join(t, ret);
}

static SYSV int sh_pthread_detach(lx_thread *t) {
    if (!t) return LX_ESRCH;
    if (InterlockedExchange(&t->detached, 1) == 0 && t->finished) { CloseHandle(t->handle); free(t); }
    return 0;
}

static SYSV lx_thread *sh_pthread_self(void) { return self_thread(); }
static SYSV int sh_pthread_equal(lx_thread *a, lx_thread *b) { return a == b; }

static SYSV void sh_pthread_exit(void *ret) {
    lx_thread *t = self_thread();
    t->ret = ret;
    run_tls_dtors();
    run_key_dtors();
    InterlockedExchange(&t->finished, 1);
    if (t->detached && t->handle) { CloseHandle(t->handle); free(t); }
    ExitThread(0);
}

static SYSV int sh_pthread_cancel(lx_thread *t) { LOGW("pthread_cancel ignored (tid %lu)", t ? t->tid : 0); return 0; }
static SYSV int sh_pthread_kill(lx_thread *t, int sig) { return (sig == 0 || !t) ? 0 : 0; }
static SYSV int sh_pthread_setcanceltype(int type, int *old) { if (old) *old = 0; return 0; }
static SYSV int sh_pthread_sigmask(int how, const void *set, void *old) { if (old) memset(old, 0, 128); return 0; }

/* ---- mutex ---- */
typedef struct {
    int lock_unused;
    unsigned count;
    DWORD owner;
    unsigned nusers;
    int kind;
    int spins;
    SRWLOCK srw;
    void *pad;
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

static SYSV int sh_pthread_mutex_lock(lx_mutex *m) {
    DWORD me = GetCurrentThreadId();
    if (m->owner == me) {
        if ((m->kind & 3) == 1) { m->count++; return 0; }
        if ((m->kind & 3) == 2) return LX_EDEADLK;
    }
    AcquireSRWLockExclusive(&m->srw);
    m->owner = me;
    m->count = 1;
    return 0;
}
static SYSV int sh_pthread_mutex_trylock(lx_mutex *m) {
    DWORD me = GetCurrentThreadId();
    if (m->owner == me && (m->kind & 3) == 1) { m->count++; return 0; }
    if (!TryAcquireSRWLockExclusive(&m->srw)) return LX_EBUSY;
    m->owner = me;
    m->count = 1;
    return 0;
}
static SYSV int sh_pthread_mutex_unlock(lx_mutex *m) {
    if (m->owner != GetCurrentThreadId()) {
        if ((m->kind & 3) == 2 || (m->kind & 3) == 1) return LX_EPERM;
    }
    if (--m->count > 0 && (m->kind & 3) == 1) return 0;
    m->count = 0;
    m->owner = 0;
    ReleaseSRWLockExclusive(&m->srw);
    return 0;
}

/* ---- condition variables ---- */
static int cond_wait_ms(CONDITION_VARIABLE *cv, lx_mutex *m, DWORD ms) {
    unsigned count = m->count;
    m->owner = 0;
    m->count = 0;
    BOOL ok = SleepConditionVariableSRW(cv, &m->srw, ms, 0);
    m->owner = GetCurrentThreadId();
    m->count = count;
    if (!ok) return GetLastError() == ERROR_TIMEOUT ? LX_ETIMEDOUT_RC : LX_EINVAL;
    return 0;
}
static SYSV int sh_pthread_cond_init(CONDITION_VARIABLE *cv, const void *attr) { InitializeConditionVariable(cv); return 0; }
static SYSV int sh_pthread_cond_destroy(CONDITION_VARIABLE *cv) { return 0; }
static SYSV int sh_pthread_cond_wait(CONDITION_VARIABLE *cv, lx_mutex *m) { return cond_wait_ms(cv, m, INFINITE); }
static SYSV int sh_pthread_cond_timedwait(CONDITION_VARIABLE *cv, lx_mutex *m, const lx_timespec *abs) {
    return cond_wait_ms(cv, m, abstime_to_ms(abs));
}
static SYSV int sh_pthread_cond_signal(CONDITION_VARIABLE *cv) { WakeConditionVariable(cv); return 0; }
static SYSV int sh_pthread_cond_broadcast(CONDITION_VARIABLE *cv) { WakeAllConditionVariable(cv); return 0; }

/* ---- rwlock ---- */
typedef struct { SRWLOCK srw; DWORD writer; uint8_t rest[44]; } lx_rwlock;
_Static_assert(sizeof(lx_rwlock) == 56, "lx_rwlock layout");
static SYSV int sh_pthread_rwlock_init(lx_rwlock *l, const void *a) { memset(l, 0, sizeof *l); return 0; }
static SYSV int sh_pthread_rwlock_destroy(lx_rwlock *l) { return 0; }
static SYSV int sh_pthread_rwlock_rdlock(lx_rwlock *l) { AcquireSRWLockShared(&l->srw); return 0; }
static SYSV int sh_pthread_rwlock_wrlock(lx_rwlock *l) {
    AcquireSRWLockExclusive(&l->srw);
    l->writer = GetCurrentThreadId();
    return 0;
}
static SYSV int sh_pthread_rwlock_unlock(lx_rwlock *l) {
    if (l->writer == GetCurrentThreadId()) {
        l->writer = 0;
        ReleaseSRWLockExclusive(&l->srw);
    } else {
        ReleaseSRWLockShared(&l->srw);
    }
    return 0;
}

/* ---- once ---- */
static SYSV int sh_pthread_once(volatile LONG *once, SYSV void (*fn)(void)) {
    if (*once == 2) return 0;
    if (InterlockedCompareExchange(once, 1, 0) == 0) {
        fn();
        InterlockedExchange(once, 2);
        WakeByAddressAll((void *)once);
        return 0;
    }
    LONG busy = 1;
    while (*once == 1) WaitOnAddress(once, &busy, sizeof busy, 10);
    return 0;
}

/* ---- semaphores ---- */
typedef struct { HANDLE h; volatile LONG count; uint8_t rest[20]; } lx_sem;
_Static_assert(sizeof(lx_sem) == 32, "lx_sem layout");
static SYSV int sh_sem_init(lx_sem *s, int pshared, unsigned value) {
    s->h = CreateSemaphoreW(NULL, (LONG)value, 0x7FFFFFFF, NULL);
    s->count = (LONG)value;
    return s->h ? 0 : lx_fail(LX_ENOSPC);
}
static SYSV int sh_sem_destroy(lx_sem *s) { if (s->h) CloseHandle(s->h); s->h = NULL; return 0; }
static SYSV int sh_sem_post(lx_sem *s) {
    InterlockedIncrement(&s->count);
    return ReleaseSemaphore(s->h, 1, NULL) ? 0 : lx_fail(LX_EINVAL);
}
static SYSV int sh_sem_wait(lx_sem *s) {
    if (WaitForSingleObject(s->h, INFINITE) != WAIT_OBJECT_0) return lx_fail(LX_EINVAL);
    InterlockedDecrement(&s->count);
    return 0;
}
static SYSV int sh_sem_trywait(lx_sem *s) {
    if (WaitForSingleObject(s->h, 0) != WAIT_OBJECT_0) return lx_fail(LX_EAGAIN);
    InterlockedDecrement(&s->count);
    return 0;
}
static SYSV int sh_sem_timedwait(lx_sem *s, const lx_timespec *abs) {
    DWORD r = WaitForSingleObject(s->h, abstime_to_ms(abs));
    if (r == WAIT_TIMEOUT) return lx_fail(LX_ETIMEDOUT);
    if (r != WAIT_OBJECT_0) return lx_fail(LX_EINVAL);
    InterlockedDecrement(&s->count);
    return 0;
}
static SYSV int sh_sem_getvalue(lx_sem *s, int *v) { *v = s->count; return 0; }

/* Named semaphores: process-local Win32 named semaphores. */
__attribute__((used)) static SYSV lx_sem *sem_open_impl(sysv_va *ap) {
    const char *name = va_ptr(ap);
    int oflag = va_int(ap);
    unsigned value = 0;
    if (oflag & LX_O_CREAT) { va_gp(ap); value = (unsigned)va_gp(ap); }
    wchar_t wname[256];
    swprintf(wname, ARRAY_LEN(wname), L"Local\\fireteam_sem_%hs", name[0] == '/' ? name + 1 : name);
    HANDLE h = (oflag & LX_O_CREAT) ? CreateSemaphoreW(NULL, (LONG)value, 0x7FFFFFFF, wname)
                                    : OpenSemaphoreW(SEMAPHORE_ALL_ACCESS, FALSE, wname);
    if (!h) { lx_errno = LX_ENOENT; return NULL; }
    if ((oflag & LX_O_EXCL) && GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(h); lx_errno = LX_EEXIST; return NULL; }
    lx_sem *s = calloc(1, sizeof *s);
    s->h = h;
    s->count = (LONG)value;
    return s;
}
SYSV_VARIADIC(sh_sem_open, sem_open_impl)
static SYSV int sh_sem_close(lx_sem *s) { if (s) { CloseHandle(s->h); free(s); } return 0; }
static SYSV int sh_sem_unlink(const char *name) { return 0; }

/* C++11 thread_local destructors. */
typedef struct tls_dtor { SYSV void (*fn)(void *); void *obj; struct tls_dtor *next; } tls_dtor;
static __declspec(thread) tls_dtor *t_tls_dtors;
static SYSV int sh___cxa_thread_atexit_impl(SYSV void (*fn)(void *), void *obj, void *dso) {
    tls_dtor *d = malloc(sizeof *d);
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
        free(d);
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
