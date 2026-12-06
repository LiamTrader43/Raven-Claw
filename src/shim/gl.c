/* OpenGL 1.1 entry points the game links directly, plus GLU and GLX bits.
 *
 * Everything else is fetched at runtime through glXGetProcAddressARB (GLEW
 * asks for ~2800 names). For those, a System V -> Microsoft x64 thunk is
 * generated around the driver's function. A thunk only depends on which
 * arguments are floating point, which comes from gl_sigs.inc (generated
 * from Khronos' glext.h by tools/gen_glsigs.py). The calls that name the
 * window's framebuffer are wrapped by vfb.c instead. */
#include "lx.h"
#include "registry.h"
#include "../vfb.h"
#include "../snapshot.h"
#include <windows.h>
#include <GL/gl.h>

#define GLW(ret, name, params, args) static SYSV ret sh_##name params { return name args; }
#define GLV(name, params, args) static SYSV void sh_##name params { name args; }

GLV(glClearDepth, (GLclampd d), (d))
GLW(GLboolean, glIsTexture, (GLuint t), (t))
GLV(glMatrixMode, (GLenum m), (m))
GLV(glHint, (GLenum a, GLenum b), (a, b))
GLV(glClearColor, (GLclampf r, GLclampf g, GLclampf b, GLclampf a), (r, g, b, a))
GLV(glLineWidth, (GLfloat w), (w))
GLV(glTexEnvi, (GLenum t, GLenum p, GLint v), (t, p, v))
GLV(glDepthRange, (GLclampd n, GLclampd f), (n, f))
GLV(glFlush, (void), ())
GLV(glVertexPointer, (GLint s, GLenum t, GLsizei st, const void *p), (s, t, st, p))
GLV(glTexImage1D, (GLenum t, GLint l, GLint i, GLsizei w, GLint b, GLenum f, GLenum ty, const void *p), (t, l, i, w, b, f, ty, p))
GLV(glDepthFunc, (GLenum f), (f))
GLV(glDrawElements, (GLenum m, GLsizei c, GLenum t, const void *i), (m, c, t, i))
GLV(glDisableClientState, (GLenum a), (a))
GLV(glLoadIdentity, (void), ())
GLV(glColorMask, (GLboolean r, GLboolean g, GLboolean b, GLboolean a), (r, g, b, a))
GLV(glColor3f, (GLfloat r, GLfloat g, GLfloat b), (r, g, b))
GLV(glFrontFace, (GLenum m), (m))
GLV(glOrtho, (GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f), (l, r, b, t, n, f))
GLV(glTranslatef, (GLfloat x, GLfloat y, GLfloat z), (x, y, z))
GLV(glPointSize, (GLfloat s), (s))
GLV(glPolygonMode, (GLenum f, GLenum m), (f, m))
GLV(glTexParameteriv, (GLenum t, GLenum p, const GLint *v), (t, p, v))
GLV(glViewport, (GLint x, GLint y, GLsizei w, GLsizei h), (x, y, w, h))
GLW(const GLubyte *, glGetString, (GLenum n), (n))
GLV(glDepthMask, (GLboolean f), (f))
GLV(glPolygonOffset, (GLfloat f, GLfloat u), (f, u))
GLV(glTexParameterf, (GLenum t, GLenum p, GLfloat v), (t, p, v))
GLV(glEnable, (GLenum c), (c))
GLV(glClear, (GLbitfield m), (m))
GLV(glScissor, (GLint x, GLint y, GLsizei w, GLsizei h), (x, y, w, h))
GLV(glReadPixels, (GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p), (x, y, w, h, f, t, p))
GLV(glStencilMask, (GLuint m), (m))
GLV(glTexParameterfv, (GLenum t, GLenum p, const GLfloat *v), (t, p, v))
GLW(GLboolean, glAreTexturesResident, (GLsizei n, const GLuint *t, GLboolean *r), (n, t, r))
GLV(glStencilFunc, (GLenum f, GLint r, GLuint m), (f, r, m))
GLV(glTexParameteri, (GLenum t, GLenum p, GLint v), (t, p, v))
GLV(glStencilOp, (GLenum a, GLenum b, GLenum c), (a, b, c))
GLV(glEnableClientState, (GLenum a), (a))
GLV(glClearStencil, (GLint s), (s))
GLV(glLightModelfv, (GLenum p, const GLfloat *v), (p, v))
GLV(glFinish, (void), ())
GLV(glGetTexLevelParameteriv, (GLenum t, GLint l, GLenum p, GLint *v), (t, l, p, v))
GLV(glAlphaFunc, (GLenum f, GLclampf r), (f, r))
GLV(glDisable, (GLenum c), (c))
GLV(glCopyTexSubImage2D, (GLenum t, GLint l, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h), (t, l, xo, yo, x, y, w, h))
GLV(glLightModeli, (GLenum p, GLint v), (p, v))
GLV(glPixelStorei, (GLenum p, GLint v), (p, v))
GLV(glTexCoordPointer, (GLint s, GLenum t, GLsizei st, const void *p), (s, t, st, p))
GLW(GLenum, glGetError, (void), ())
GLV(glTexImage2D, (GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, const void *p), (t, l, i, w, h, b, f, ty, p))
GLV(glBlendFunc, (GLenum s, GLenum d), (s, d))
GLV(glDrawArrays, (GLenum m, GLint f, GLsizei c), (m, f, c))
GLV(glLoadMatrixf, (const GLfloat *m), (m))
GLV(glBindTexture, (GLenum t, GLuint x), (t, x))
GLV(glCullFace, (GLenum m), (m))

/* ---- GLU ---- */
static SYSV const GLubyte *sh_gluErrorString(GLenum e) {
    switch (e) {
    case GL_NO_ERROR: return (const GLubyte *)"no error";
    case GL_INVALID_ENUM: return (const GLubyte *)"invalid enumerant";
    case GL_INVALID_VALUE: return (const GLubyte *)"invalid value";
    case GL_INVALID_OPERATION: return (const GLubyte *)"invalid operation";
    case GL_STACK_OVERFLOW: return (const GLubyte *)"stack overflow";
    case GL_STACK_UNDERFLOW: return (const GLubyte *)"stack underflow";
    case GL_OUT_OF_MEMORY: return (const GLubyte *)"out of memory";
    default: return (const GLubyte *)"unknown error";
    }
}
/* Let the driver build the chain: upload level 0 with GL_GENERATE_MIPMAP on. */
static SYSV GLint sh_gluBuild2DMipmaps(GLenum target, GLint ifmt, GLsizei w, GLsizei h, GLenum fmt, GLenum type, const void *data) {
    glTexParameteri(target, 0x8191 /* GL_GENERATE_MIPMAP */, GL_TRUE);
    glTexImage2D(target, 0, ifmt, w, h, 0, fmt, type, data);
    return 0;
}

/* ---- System V -> Microsoft x64 thunks ---- */

typedef struct { const char *name, *sig; } gl_sig;
static const gl_sig k_sigs[] = {
#include "../gl_sigs.inc"
};

static int sig_cmp(const void *key, const void *e) { return strcmp(key, ((const gl_sig *)e)->name); }

typedef struct { uint8_t *p; } asm_buf;
static void a8(asm_buf *a, uint8_t b) { *a->p++ = b; }
static void a32(asm_buf *a, int32_t v) { memcpy(a->p, &v, 4); a->p += 4; }
/* [rsp + disp32] addressing: modrm mod=10 rm=100, SIB 0x24. */
static void rsp_mem(asm_buf *a, int reg, int32_t disp) { a8(a, 0x84 | (reg & 7) << 3); a8(a, 0x24); a32(a, disp); }
static void mov_store(asm_buf *a, int reg, int32_t d) { a8(a, 0x48 | (reg >= 8 ? 4 : 0)); a8(a, 0x89); rsp_mem(a, reg, d); }
static void mov_load(asm_buf *a, int reg, int32_t d) { a8(a, 0x48 | (reg >= 8 ? 4 : 0)); a8(a, 0x8B); rsp_mem(a, reg, d); }
static void movsd_store(asm_buf *a, int x, int32_t d) { a8(a, 0xF2); if (x >= 8) a8(a, 0x44); a8(a, 0x0F); a8(a, 0x11); rsp_mem(a, x, d); }
static void movsd_load(asm_buf *a, int x, int32_t d) { a8(a, 0xF2); if (x >= 8) a8(a, 0x44); a8(a, 0x0F); a8(a, 0x10); rsp_mem(a, x, d); }

enum { RAX = 0, RCX = 1, RDX = 2, RSI = 6, RDI = 7, R8 = 8, R9 = 9 };

/* Build a thunk that takes System V arguments classified by `sig` and calls
 * `fn` with the Microsoft convention. All System V argument registers are
 * spilled first, then each Microsoft argument is loaded from the spill area
 * (or the caller's stack), so no register shuffle ordering is needed. Both
 * conventions return integers in rax and floats in xmm0, and every register
 * System V callers expect preserved is also preserved by Microsoft callees. */
static void *make_thunk(void *fn, const char *sig) {
    static const int sysv_int[6] = {RDI, RSI, RDX, RCX, R8, R9};
    static const int ms_int[4] = {RCX, RDX, R8, R9};
    int n = (int)strlen(sig);
    int out = n > 4 ? n - 4 : 0;
    int save_i = 32 + 8 * out, save_x = save_i + 48;
    int frame = save_x + 64;
    if (frame % 16 != 8) frame += 8;  /* rsp is 8 mod 16 on entry; 0 at the call */

    uint8_t *mem = exec_alloc(160 + 24 * n);
    asm_buf a = {mem};
    a8(&a, 0x48); a8(&a, 0x81); a8(&a, 0xEC); a32(&a, frame);  /* sub rsp, frame */
    for (int i = 0; i < 6; i++) mov_store(&a, sysv_int[i], save_i + 8 * i);
    for (int i = 0; i < 8; i++) movsd_store(&a, i, save_x + 8 * i);
    int ni = 0, nf = 0, ns = 0;
    for (int k = 0; k < n; k++) {
        bool f = sig[k] == 'f';
        int32_t src;
        if (f) src = nf < 8 ? save_x + 8 * nf++ : frame + 8 + 8 * ns++;
        else src = ni < 6 ? save_i + 8 * ni++ : frame + 8 + 8 * ns++;
        if (k < 4) {
            if (f) movsd_load(&a, k, src);
            else mov_load(&a, ms_int[k], src);
        } else {
            mov_load(&a, RAX, src);
            mov_store(&a, RAX, 32 + 8 * (k - 4));
        }
    }
    a8(&a, 0xFF); a8(&a, 0x15);                    /* call qword ptr [rip + disp] */
    uint8_t *disp_at = a.p;
    a32(&a, 0);
    a8(&a, 0x48); a8(&a, 0x81); a8(&a, 0xC4); a32(&a, frame);  /* add rsp, frame */
    a8(&a, 0xC3);
    while ((uintptr_t)a.p & 7) a8(&a, 0xCC);
    int32_t disp = (int32_t)(a.p - (disp_at + 4));
    memcpy(disp_at, &disp, 4);
    memcpy(a.p, &fn, 8);
    return mem;
}

/* Check the generator once at startup: 17 arguments overflow both the
 * integer and the SSE registers of both conventions. */
static double thunk_probe(int a, float b, double c, int d, int e, float f, int g, int h, int i, float j, double k,
                          int l, double m, double n, double o, double p, double q) {
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i + 10 * j + 11 * k + 12 * l + 13 * m +
           14 * n + 15 * o + 16 * p + 17 * q;
}
typedef SYSV double (*probe_sysv)(int, float, double, int, int, float, int, int, int, float, double, int, double,
                                  double, double, double, double);
static void thunk_selftest(void) {
    probe_sysv t = (probe_sysv)make_thunk((void *)thunk_probe, "iffiifiiiffifffff");
    double want = thunk_probe(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17);
    double got = t(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17);
    if (got != want) fatal("GL thunk self-test failed: %f != %f", got, want);
}

/* ---- GLX ---- */
static SRWLOCK g_proc_lock = SRWLOCK_INIT;

static SYSV void *sh_glXGetProcAddressARB(const char *name) {
    if (!name) return NULL;
    void *p = registry_find(name);
    if (p) return p;
    if (strncmp(name, "gl", 2) || !strncmp(name, "glX", 3)) {
        LOGD("glXGetProcAddressARB(%s): not available", name);
        return NULL;
    }
    const gl_sig *s = bsearch(name, k_sigs, ARRAY_LEN(k_sigs), sizeof k_sigs[0], sig_cmp);
    if (!s) {
        LOGD("glXGetProcAddressARB(%s): unknown signature", name);
        return NULL;
    }
    void *fn = (void *)wglGetProcAddress(name);
    /* wglGetProcAddress may return small sentinel values instead of NULL. */
    if ((uintptr_t)fn <= 3 || (intptr_t)fn == -1) fn = NULL;
    if (!fn) fn = (void *)GetProcAddress(GetModuleHandleW(L"opengl32.dll"), name);
    if (!fn) {
        LOGD("glXGetProcAddressARB(%s): driver does not provide it", name);
        return NULL;
    }
    AcquireSRWLockExclusive(&g_proc_lock);
    p = registry_find(name);
    if (!p) {
        p = make_thunk(fn, s->sig);
        registry_add(s->name, p);
    }
    ReleaseSRWLockExclusive(&g_proc_lock);
    LOGT("glXGetProcAddressARB(%s) -> %p (%s)", name, p, s->sig);
    return p;
}
static SYSV int sh_glXQueryVersion(void *dpy, int *maj, int *min) {
    if (maj) *maj = 1;
    if (min) *min = 4;
    return 1;
}
static SYSV const char *sh_glXGetClientString(void *dpy, int name) {
    switch (name) {
    case 1: return "Fireteam";  /* GLX_VENDOR */
    case 2: return "1.4";       /* GLX_VERSION */
    default: return "";         /* GLX_EXTENSIONS */
    }
}

static const shim_entry k_gl[] = {
    SHIM(glClearDepth), SHIM(glIsTexture), SHIM(glMatrixMode), SHIM(glHint), SHIM(glClearColor), SHIM(glLineWidth),
    SHIM(glTexEnvi), SHIM(glDepthRange), SHIM(glFlush), SHIM(glVertexPointer), SHIM(glTexImage1D), SHIM(glDepthFunc),
    SHIM(glDrawElements), SHIM(glDisableClientState), SHIM(glLoadIdentity), SHIM(glColorMask), SHIM(glColor3f),
    SHIM(glFrontFace), SHIM(glOrtho), SHIM(glTranslatef), SHIM(glPointSize), SHIM(glPolygonMode),
    SHIM(glTexParameteriv), SHIM(glViewport), SHIM(glGetString), SHIM(glDepthMask), SHIM(glPolygonOffset),
    SHIM(glTexParameterf), SHIM(glEnable), SHIM(glClear), SHIM(glScissor), SHIM(glReadPixels), SHIM(glStencilMask),
    SHIM(glTexParameterfv), SHIM(glAreTexturesResident), SHIM(glStencilFunc), SHIM(glTexParameteri),
    SHIM(glStencilOp), SHIM(glEnableClientState), SHIM(glClearStencil), SHIM(glLightModelfv), 
    SHIM(glFinish), SHIM(glGetTexLevelParameteriv), SHIM(glAlphaFunc), SHIM(glDisable), SHIM(glCopyTexSubImage2D),
    SHIM(glLightModeli), SHIM(glPixelStorei), SHIM(glTexCoordPointer), SHIM(glGetError),
    SHIM(glTexImage2D), SHIM(glBlendFunc), SHIM(glDrawArrays), SHIM(glLoadMatrixf), SHIM(glBindTexture),
    SHIM(glCullFace),
    SHIM(gluErrorString), SHIM(gluBuild2DMipmaps),
    SHIM(glXGetProcAddressARB), SHIM_AS("glXGetProcAddress", sh_glXGetProcAddressARB), SHIM(glXQueryVersion),
    SHIM(glXGetClientString),
};

/* ---- checkpoints: the game's GL objects ----
 * While a checkpoint exists, objects the game deletes are kept (a load
 * brings back the game's references to them) until the next save, and
 * objects it creates are remembered: after a load nothing refers to them, so
 * they are deleted. Objects created and deleted between a save and a load
 * are deleted right away. */
typedef void(WINAPI *gen_fn)(GLsizei, GLuint *);
typedef void(WINAPI *del_fn)(GLsizei, const GLuint *);
typedef GLuint(WINAPI *create1_fn)(GLenum);
typedef void(WINAPI *del1_fn)(GLuint);
typedef struct { GLuint *v; size_t n, cap; } name_list;
typedef struct {
    const char *gen, *del;
    bool single;  /* glCreateProgram/glCreateShader style */
    void *real_gen, *real_del;
    name_list born, dead;
} gl_kind;
static gl_kind g_kinds[] = {
    {"glGenTextures", "glDeleteTextures"},
    {"glGenBuffers", "glDeleteBuffers"},
    {"glGenBuffersARB", "glDeleteBuffersARB"},
    {"glGenFramebuffers", "glDeleteFramebuffers"},
    {"glGenFramebuffersEXT", "glDeleteFramebuffersEXT"},
    {"glGenRenderbuffers", "glDeleteRenderbuffers"},
    {"glGenRenderbuffersEXT", "glDeleteRenderbuffersEXT"},
    {"glGenVertexArrays", "glDeleteVertexArrays"},
    {"glGenQueries", "glDeleteQueries"},
    {"glGenSamplers", "glDeleteSamplers"},
    {"glCreateProgram", "glDeleteProgram", true},
    {"glCreateShader", "glDeleteShader", true},
};
static SRWLOCK g_obj_lock = SRWLOCK_INIT;

static void *gl_real(const char *name) {
    void *fn = (void *)wglGetProcAddress(name);
    if ((uintptr_t)fn <= 3 || (intptr_t)fn == -1) fn = NULL;
    if (!fn) fn = (void *)GetProcAddress(GetModuleHandleW(L"opengl32.dll"), name);
    if (!fn) fatal("OpenGL: %s is missing", name);
    return fn;
}
static void list_add(name_list *l, GLuint id) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->v = realloc(l->v, l->cap * sizeof *l->v);
    }
    l->v[l->n++] = id;
}
static bool list_take(name_list *l, GLuint id) {
    for (size_t i = l->n; i-- > 0;)
        if (l->v[i] == id) { l->v[i] = l->v[--l->n]; return true; }
    return false;
}
static void real_delete(gl_kind *g, GLsizei n, const GLuint *ids) {
    if (n <= 0) return;
    if (!g->real_del) g->real_del = gl_real(g->del);
    if (g->single) for (GLsizei i = 0; i < n; i++) ((del1_fn)g->real_del)(ids[i]);
    else ((del_fn)g->real_del)(n, ids);
}
static void kind_gen(int k, GLsizei n, GLuint *ids) {
    gl_kind *g = &g_kinds[k];
    if (!g->real_gen) g->real_gen = gl_real(g->gen);
    ((gen_fn)g->real_gen)(n, ids);
    if (!snapshot_exists() || n <= 0) return;
    AcquireSRWLockExclusive(&g_obj_lock);
    for (GLsizei i = 0; i < n; i++) list_add(&g->born, ids[i]);
    ReleaseSRWLockExclusive(&g_obj_lock);
}
static GLuint kind_create(int k, GLenum type) {
    gl_kind *g = &g_kinds[k];
    if (!g->real_gen) g->real_gen = gl_real(g->gen);
    GLuint id = k == 10 ? ((GLuint(WINAPI *)(void))g->real_gen)() : ((create1_fn)g->real_gen)(type);
    if (id && snapshot_exists()) {
        AcquireSRWLockExclusive(&g_obj_lock);
        list_add(&g->born, id);
        ReleaseSRWLockExclusive(&g_obj_lock);
    }
    return id;
}
static void kind_del(int k, GLsizei n, const GLuint *ids) {
    gl_kind *g = &g_kinds[k];
    if (!snapshot_exists()) { real_delete(g, n, ids); return; }
    GLuint now[64];
    GLsizei k2 = 0;
    AcquireSRWLockExclusive(&g_obj_lock);
    for (GLsizei i = 0; i < n; i++) {
        if (!ids[i]) continue;
        if (list_take(&g->born, ids[i]) && k2 < (GLsizei)ARRAY_LEN(now)) now[k2++] = ids[i];
        else list_add(&g->dead, ids[i]);
    }
    ReleaseSRWLockExclusive(&g_obj_lock);
    real_delete(g, k2, now);
}
#define KIND(i)                                                                                         static SYSV void gen_##i(GLsizei n, GLuint *ids) { kind_gen(i, n, ids); }                           static SYSV void del_##i(GLsizei n, const GLuint *ids) { kind_del(i, n, ids); }
KIND(0) KIND(1) KIND(2) KIND(3) KIND(4) KIND(5) KIND(6) KIND(7) KIND(8) KIND(9)
static SYSV GLuint create_program(void) { return kind_create(10, 0); }
static SYSV void del_program(GLuint id) { kind_del(10, 1, &id); }
static SYSV GLuint create_shader(GLenum t) { return kind_create(11, t); }
static SYSV void del_shader(GLuint id) { kind_del(11, 1, &id); }
static void *const k_gen_w[] = {gen_0, gen_1, gen_2, gen_3, gen_4, gen_5, gen_6, gen_7, gen_8, gen_9, create_program, create_shader};
static void *const k_del_w[] = {del_0, del_1, del_2, del_3, del_4, del_5, del_6, del_7, del_8, del_9, del_program, del_shader};

static size_t flush(bool born) {
    size_t total = 0;
    AcquireSRWLockExclusive(&g_obj_lock);
    for (size_t k = 0; k < ARRAY_LEN(g_kinds); k++) {
        gl_kind *g = &g_kinds[k];
        name_list *l = born ? &g->born : &g->dead;
        if (l->n) real_delete(g, (GLsizei)l->n, l->v);
        total += l->n;
        g->born.n = g->dead.n = 0;
    }
    ReleaseSRWLockExclusive(&g_obj_lock);
    return total;
}
/* after a save: what the game deleted before it can go now */
void gl_snapshot_saved(void) {
    size_t n = flush(false);
    if (n) LOGI("checkpoint: deleted %zu GL objects the game had let go of", n);
}
/* after a load: what the game made since the save is unreferenced */
void gl_snapshot_loaded(void) {
    size_t n = flush(true);
    LOGI("checkpoint: deleted %zu GL objects made after the save", n);
}

SHIM_TABLE(gl) {
    thunk_selftest();
    REGISTER_TABLE(k_gl);
    for (size_t k = 0; k < ARRAY_LEN(g_kinds); k++) {
        registry_add(g_kinds[k].gen, k_gen_w[k]);
        registry_add(g_kinds[k].del, k_del_w[k]);
    }
    vfb_register();  /* glDrawBuffer, glReadBuffer, glGetIntegerv and framebuffer binding */
}
