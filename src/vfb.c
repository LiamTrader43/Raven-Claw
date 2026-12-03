/* Virtual back buffer: live window resizing.
 *
 * The game sizes its render targets once, from the window it creates. To let
 * the window change size afterwards (dragging its edges, maximising, a new
 * resolution or display mode from the settings overlay), the game draws into
 * a framebuffer object of that original size instead of the window, and at
 * every buffer swap the image is scaled into the window, keeping its aspect
 * ratio (sdl.c calls vfb_present). The game keeps seeing a window of its
 * original size (SDL_GetWindowSize, sdl.c).
 *
 * Every OpenGL call that names the window's framebuffer is redirected:
 *   glBindFramebuffer(EXT)(target, 0)        binds the virtual buffer
 *   glDrawBuffer(s) / glReadBuffer(GL_BACK..) GL_COLOR_ATTACHMENT0 while it is bound
 *   glGetIntegerv                            reports 0 and GL_BACK back
 *   glGetFramebufferAttachmentParameteriv,
 *   glInvalidate(Sub)Framebuffer             window attachments -> its attachments
 * The buffer copies the window's format: RGBA8, sRGB-encoded when the
 * window's is (the game enables GL_FRAMEBUFFER_SRGB), and depth/stencil.
 * While the game is paused (settings overlay) the buffer also holds the frame
 * shown under the overlay. */
#include "vfb.h"
#include "registry.h"
#include <windows.h>
#include <GL/gl.h>

#define GL_FRAMEBUFFER_ 0x8D40
#define GL_READ_FRAMEBUFFER_ 0x8CA8
#define GL_DRAW_FRAMEBUFFER_ 0x8CA9
#define GL_DRAW_FRAMEBUFFER_BINDING_ 0x8CA6  /* == GL_FRAMEBUFFER_BINDING */
#define GL_READ_FRAMEBUFFER_BINDING_ 0x8CAA
#define GL_RENDERBUFFER_ 0x8D41
#define GL_RENDERBUFFER_BINDING_ 0x8CA7
#define GL_COLOR_ATTACHMENT0_ 0x8CE0
#define GL_DEPTH_ATTACHMENT_ 0x8D00
#define GL_STENCIL_ATTACHMENT_ 0x8D20
#define GL_DEPTH_STENCIL_ATTACHMENT_ 0x821A
#define GL_DEPTH24_STENCIL8_ 0x88F0
#define GL_RGBA8_ 0x8058
#define GL_SRGB8_ALPHA8_ 0x8C43
#define GL_COLOR_ENCODING_ 0x8210  /* GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING */
#define GL_SRGB_ 0x8C40
#define GL_FRAMEBUFFER_COMPLETE_ 0x8CD5
#define GL_FRAMEBUFFER_SRGB_ 0x8DB9
#define GL_RASTERIZER_DISCARD_ 0x8C89
#define GL_DRAW_BUFFER0_ 0x8825
#define GL_COLOR_ 0x1800
#define GL_DEPTH_ 0x1801
#define GL_STENCIL_ 0x1802

typedef void(APIENTRY *bind_fn)(GLenum, GLuint);
typedef void(APIENTRY *gen_fn)(GLsizei, GLuint *);
static struct {
    bind_fn BindFramebuffer, BindFramebufferEXT, BindRenderbuffer;
    gen_fn GenFramebuffers, GenRenderbuffers;
    void(APIENTRY *RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
    void(APIENTRY *FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
    GLenum(APIENTRY *CheckFramebufferStatus)(GLenum);
    void(APIENTRY *BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    void(APIENTRY *DrawBuffers)(GLsizei, const GLenum *);
    void(APIENTRY *DrawBuffersARB)(GLsizei, const GLenum *);
    void(APIENTRY *GetFramebufferAttachmentParameteriv)(GLenum, GLenum, GLenum, GLint *);
    void(APIENTRY *InvalidateFramebuffer)(GLenum, GLsizei, const GLenum *);
    void(APIENTRY *InvalidateSubFramebuffer)(GLenum, GLsizei, const GLenum *, GLint, GLint, GLsizei, GLsizei);
} G;

static bool g_on, g_srgb;
static GLuint g_fb, g_color, g_depth;
static int g_w, g_h;
/* A still of the game's picture shown instead of it (vfb_freeze). */
static GLuint g_still_fb, g_still_color;
static DWORD g_still_until;
static bool g_still;

static void *proc(const char *name) {
    void *p = (void *)wglGetProcAddress(name);
    if ((uintptr_t)p <= 3 || (intptr_t)p == -1) p = NULL;
    return p;
}

bool vfb_active(void) { return g_on; }
void vfb_size(int *w, int *h) { *w = g_w; *h = g_h; }

void vfb_init(int w, int h) {
#define P(f) *(void **)&G.f = proc("gl" #f)
    P(BindFramebuffer); P(BindFramebufferEXT); P(BindRenderbuffer); P(GenFramebuffers); P(GenRenderbuffers);
    P(RenderbufferStorage); P(FramebufferRenderbuffer); P(CheckFramebufferStatus); P(BlitFramebuffer);
    P(DrawBuffers); P(DrawBuffersARB); P(GetFramebufferAttachmentParameteriv); P(InvalidateFramebuffer);
    P(InvalidateSubFramebuffer);
#undef P
    if (!G.BindFramebuffer || !G.BindRenderbuffer || !G.GenFramebuffers || !G.GenRenderbuffers ||
        !G.RenderbufferStorage || !G.FramebufferRenderbuffer || !G.CheckFramebufferStatus || !G.BlitFramebuffer ||
        w <= 0 || h <= 0) {
        LOGW("display: no framebuffer objects, the window can't be resized");
        return;
    }
    while (glGetError() != GL_NO_ERROR) {}
    GLint enc = 0x2601 /* GL_LINEAR */;
    if (G.GetFramebufferAttachmentParameteriv) {
        G.GetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER_, GL_BACK_LEFT, GL_COLOR_ENCODING_, &enc);
        if (glGetError() != GL_NO_ERROR) enc = 0x2601;
    }
    bool srgb = enc == GL_SRGB_;

    G.GenRenderbuffers(1, &g_color);
    G.GenRenderbuffers(1, &g_depth);
    G.BindRenderbuffer(GL_RENDERBUFFER_, g_color);
    G.RenderbufferStorage(GL_RENDERBUFFER_, srgb ? GL_SRGB8_ALPHA8_ : GL_RGBA8_, w, h);
    G.BindRenderbuffer(GL_RENDERBUFFER_, g_depth);
    G.RenderbufferStorage(GL_RENDERBUFFER_, GL_DEPTH24_STENCIL8_, w, h);
    G.BindRenderbuffer(GL_RENDERBUFFER_, 0);
    G.GenFramebuffers(1, &g_fb);
    G.BindFramebuffer(GL_FRAMEBUFFER_, g_fb);
    G.FramebufferRenderbuffer(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_, g_color);
    G.FramebufferRenderbuffer(GL_FRAMEBUFFER_, GL_DEPTH_STENCIL_ATTACHMENT_, GL_RENDERBUFFER_, g_depth);
    GLenum st = G.CheckFramebufferStatus(GL_FRAMEBUFFER_);
    GLenum err = glGetError();
    if (st != GL_FRAMEBUFFER_COMPLETE_ || err != GL_NO_ERROR) {
        G.BindFramebuffer(GL_FRAMEBUFFER_, 0);
        LOGW("display: off-screen buffer failed (status %#x, error %#x), the window can't be resized", st, err);
        return;
    }
    /* Left bound: to the game this is the window's framebuffer from the start. */
    glDrawBuffer(GL_COLOR_ATTACHMENT0_);
    glReadBuffer(GL_COLOR_ATTACHMENT0_);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glViewport(0, 0, w, h);
    g_w = w;
    g_h = h;
    g_srgb = srgb;
    g_on = true;
    LOGI("display: the game draws at %dx%d%s, scaled to the window", w, h, srgb ? " (sRGB)" : "");
}

static int g_aspect_w, g_aspect_h;
void vfb_set_aspect(int w, int h) { g_aspect_w = w; g_aspect_h = h; }

void vfb_rect(int ww, int wh, int *x, int *y, int *w, int *h) {
    int pw = g_on ? g_w : g_aspect_w, ph = g_on ? g_h : g_aspect_h;
    if (pw <= 0 || ph <= 0 || ww <= 0 || wh <= 0) {
        *x = *y = 0;
        *w = ww;
        *h = wh;
        return;
    }
    /* Largest rectangle of the game's aspect ratio, centred. */
    if ((int64_t)ww * ph > (int64_t)wh * pw) {
        *h = wh;
        *w = (int)((int64_t)wh * pw / ph);
    } else {
        *w = ww;
        *h = (int)((int64_t)ww * ph / pw);
    }
    *x = (ww - *w) / 2;
    *y = (wh - *h) / 2;
}

bool vfb_frozen(void) {
    if (g_still && (int)(GetTickCount() - g_still_until) >= 0) g_still = false;
    return g_still;
}

/* The buffer to show (and stream): the still while frozen, else the game's. */
static GLuint shown_fb(void) { return vfb_frozen() ? g_still_fb : g_fb; }

void vfb_freeze(int ms) {
    if (!g_on) return;
    if (!g_still_fb) {
        G.GenRenderbuffers(1, &g_still_color);
        G.BindRenderbuffer(GL_RENDERBUFFER_, g_still_color);
        G.RenderbufferStorage(GL_RENDERBUFFER_, g_srgb ? GL_SRGB8_ALPHA8_ : GL_RGBA8_, g_w, g_h);
        G.BindRenderbuffer(GL_RENDERBUFFER_, 0);
        G.GenFramebuffers(1, &g_still_fb);
    }
    GLint read_fb, draw_fb, read_buf, draw_buf;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_, &read_fb);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_, &draw_fb);
    glGetIntegerv(GL_READ_BUFFER, &read_buf);
    glGetIntegerv(GL_DRAW_BUFFER, &draw_buf);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), discard = glIsEnabled(GL_RASTERIZER_DISCARD_),
              srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB_);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_RASTERIZER_DISCARD_);
    glDisable(GL_FRAMEBUFFER_SRGB_);
    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER_, g_still_fb);
    G.FramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_, g_still_color);
    glDrawBuffer(GL_COLOR_ATTACHMENT0_);
    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, g_fb);
    glReadBuffer(GL_COLOR_ATTACHMENT0_);
    G.BlitFramebuffer(0, 0, g_w, g_h, 0, 0, g_w, g_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (discard) glEnable(GL_RASTERIZER_DISCARD_);
    if (srgb) glEnable(GL_FRAMEBUFFER_SRGB_);
    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, (GLuint)read_fb);
    glReadBuffer((GLenum)read_buf);
    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER_, (GLuint)draw_fb);
    glDrawBuffer((GLenum)draw_buf);
    g_still_until = GetTickCount() + (DWORD)ms;
    g_still = true;
}

void vfb_present(int ww, int wh) {
    if (!g_on || ww <= 0 || wh <= 0) return;
    GLint read_fb, draw_fb, read_buf, draw_buf, mask[4];
    GLfloat clear[4];
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_, &read_fb);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_, &draw_fb);
    glGetIntegerv(GL_READ_BUFFER, &read_buf);
    glGetIntegerv(GL_DRAW_BUFFER, &draw_buf);
    glGetIntegerv(GL_COLOR_WRITEMASK, mask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), discard = glIsEnabled(GL_RASTERIZER_DISCARD_),
              srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB_);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_RASTERIZER_DISCARD_);
    glDisable(GL_FRAMEBUFFER_SRGB_);  /* copy the stored (encoded) values as they are */

    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, shown_fb());
    glReadBuffer(GL_COLOR_ATTACHMENT0_);
    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER_, 0);
    glDrawBuffer(GL_BACK);
    int x, y, w, h;
    vfb_rect(ww, wh, &x, &y, &w, &h);
    if (w != ww || h != wh) {  /* black bars */
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    G.BlitFramebuffer(0, 0, g_w, g_h, x, y, x + w, y + h, GL_COLOR_BUFFER_BIT,
                      w == g_w && h == g_h ? GL_NEAREST : GL_LINEAR);

    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glColorMask((GLboolean)mask[0], (GLboolean)mask[1], (GLboolean)mask[2], (GLboolean)mask[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (discard) glEnable(GL_RASTERIZER_DISCARD_);
    if (srgb) glEnable(GL_FRAMEBUFFER_SRGB_);
    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, (GLuint)read_fb);
    glReadBuffer((GLenum)read_buf);
    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER_, (GLuint)draw_fb);
    glDrawBuffer((GLenum)draw_buf);
}

bool vfb_read(void *buf) {
    if (!g_on) return false;
    GLint read_fb, read_buf, pbo, align;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_, &read_fb);
    glGetIntegerv(GL_READ_BUFFER, &read_buf);
    glGetIntegerv(0x88ED /* GL_PIXEL_PACK_BUFFER_BINDING */, &pbo);
    glGetIntegerv(GL_PACK_ALIGNMENT, &align);
    static void(APIENTRY *bind_buffer)(GLenum, GLuint);
    if (!bind_buffer) *(void **)&bind_buffer = proc("glBindBuffer");
    if (bind_buffer) bind_buffer(0x88EB /* GL_PIXEL_PACK_BUFFER */, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, shown_fb());
    glReadBuffer(GL_COLOR_ATTACHMENT0_);
    glReadPixels(0, 0, g_w, g_h, 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, buf);
    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, (GLuint)read_fb);
    glReadBuffer((GLenum)read_buf);
    glPixelStorei(GL_PACK_ALIGNMENT, align);
    if (bind_buffer) bind_buffer(0x88EB, (GLuint)pbo);
    return true;
}

bool vfb_read_scaled(void *buf, int w, int h) {
    if (!g_on || w <= 0 || h <= 0) return false;
    static GLuint fb, rb;
    static int cw, ch;
    GLint read_fb, draw_fb, read_buf, draw_buf, pbo, align, rbind;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_, &read_fb);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_, &draw_fb);
    glGetIntegerv(GL_READ_BUFFER, &read_buf);
    glGetIntegerv(GL_DRAW_BUFFER, &draw_buf);
    glGetIntegerv(0x88ED /* GL_PIXEL_PACK_BUFFER_BINDING */, &pbo);
    glGetIntegerv(GL_PACK_ALIGNMENT, &align);
    glGetIntegerv(GL_RENDERBUFFER_BINDING_, &rbind);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), discard = glIsEnabled(GL_RASTERIZER_DISCARD_),
              srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB_);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_RASTERIZER_DISCARD_);
    glDisable(GL_FRAMEBUFFER_SRGB_);
    if (!fb || cw != w || ch != h) {
        if (!fb) { G.GenFramebuffers(1, &fb); G.GenRenderbuffers(1, &rb); }
        G.BindRenderbuffer(GL_RENDERBUFFER_, rb);
        G.RenderbufferStorage(GL_RENDERBUFFER_, GL_RGBA8_, w, h);
        G.BindFramebuffer(GL_DRAW_FRAMEBUFFER_, fb);
        G.FramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_, rb);
        cw = w; ch = h;
    }
    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, shown_fb());
    glReadBuffer(GL_COLOR_ATTACHMENT0_);
    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER_, fb);
    glDrawBuffer(GL_COLOR_ATTACHMENT0_);
    /* flipped vertically, so rows come out top first */
    G.BlitFramebuffer(0, 0, g_w, g_h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, w == g_w && h == g_h ? GL_NEAREST : GL_LINEAR);
    static void(APIENTRY *bind_buffer)(GLenum, GLuint);
    if (!bind_buffer) *(void **)&bind_buffer = proc("glBindBuffer");
    if (bind_buffer) bind_buffer(0x88EB, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, fb);
    glReadBuffer(GL_COLOR_ATTACHMENT0_);
    glReadPixels(0, 0, w, h, 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, buf);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (discard) glEnable(GL_RASTERIZER_DISCARD_);
    if (srgb) glEnable(GL_FRAMEBUFFER_SRGB_);
    G.BindRenderbuffer(GL_RENDERBUFFER_, (GLuint)rbind);
    G.BindFramebuffer(GL_READ_FRAMEBUFFER_, (GLuint)read_fb);
    glReadBuffer((GLenum)read_buf);
    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER_, (GLuint)draw_fb);
    glDrawBuffer((GLenum)draw_buf);
    glPixelStorei(GL_PACK_ALIGNMENT, align);
    if (bind_buffer) bind_buffer(0x88EB, (GLuint)pbo);
    return true;
}

/* ---- the game's view (System V wrappers) ---- */

static GLuint map_fb(GLuint fb) { return g_on && fb == 0 ? g_fb : fb; }

static bool bound(GLenum binding) {
    if (!g_on) return false;
    GLint b = 0;
    glGetIntegerv(binding, &b);
    return (GLuint)b == g_fb;
}
static GLenum binding_of(GLenum target) {
    return target == GL_READ_FRAMEBUFFER_ ? GL_READ_FRAMEBUFFER_BINDING_ : GL_DRAW_FRAMEBUFFER_BINDING_;
}

/* A window-framebuffer buffer or attachment name -> the virtual buffer's. */
static GLenum map_att(GLenum a) {
    switch (a) {
    case GL_FRONT_LEFT: case GL_FRONT_RIGHT: case GL_BACK_LEFT: case GL_BACK_RIGHT:
    case GL_FRONT: case GL_BACK: case GL_LEFT: case GL_RIGHT: case GL_FRONT_AND_BACK:
    case GL_COLOR_:
        return GL_COLOR_ATTACHMENT0_;
    case GL_DEPTH_: return GL_DEPTH_ATTACHMENT_;
    case GL_STENCIL_: return GL_STENCIL_ATTACHMENT_;
    default: return a;
    }
}

static SYSV void sh_glBindFramebuffer(GLenum t, GLuint fb) { G.BindFramebuffer(t, map_fb(fb)); }
static SYSV void sh_glBindFramebufferEXT(GLenum t, GLuint fb) {
    (G.BindFramebufferEXT ? G.BindFramebufferEXT : G.BindFramebuffer)(t, map_fb(fb));
}
static SYSV void sh_glDrawBuffer(GLenum m) {
    glDrawBuffer(m != GL_NONE && bound(GL_DRAW_FRAMEBUFFER_BINDING_) ? map_att(m) : m);
}
static SYSV void sh_glReadBuffer(GLenum m) {
    glReadBuffer(m != GL_NONE && bound(GL_READ_FRAMEBUFFER_BINDING_) ? map_att(m) : m);
}
static void draw_buffers(void(APIENTRY *fn)(GLsizei, const GLenum *), GLsizei n, const GLenum *b) {
    if (!fn) fn = G.DrawBuffers;
    if (!fn) return;
    if (n > 0 && n <= 16 && b && bound(GL_DRAW_FRAMEBUFFER_BINDING_)) {
        GLenum m[16];
        for (GLsizei i = 0; i < n; i++) m[i] = b[i] == GL_NONE ? GL_NONE : map_att(b[i]);
        fn(n, m);
    } else {
        fn(n, b);
    }
}
static SYSV void sh_glDrawBuffers(GLsizei n, const GLenum *b) { draw_buffers(G.DrawBuffers, n, b); }
static SYSV void sh_glDrawBuffersARB(GLsizei n, const GLenum *b) { draw_buffers(G.DrawBuffersARB, n, b); }

static SYSV void sh_glGetIntegerv(GLenum p, GLint *v) {
    glGetIntegerv(p, v);
    if (!g_on || !v) return;
    switch (p) {
    case GL_DRAW_FRAMEBUFFER_BINDING_:
    case GL_READ_FRAMEBUFFER_BINDING_:
        if ((GLuint)*v == g_fb) *v = 0;
        break;
    case GL_DRAW_BUFFER:
    case GL_DRAW_BUFFER0_:
        if (*v == GL_COLOR_ATTACHMENT0_ && bound(GL_DRAW_FRAMEBUFFER_BINDING_)) *v = GL_BACK;
        break;
    case GL_READ_BUFFER:
        if (*v == GL_COLOR_ATTACHMENT0_ && bound(GL_READ_FRAMEBUFFER_BINDING_)) *v = GL_BACK;
        break;
    }
}

/* The rest exist only in newer drivers; without the driver's function they do nothing. */
static SYSV void sh_glGetFramebufferAttachmentParameteriv(GLenum t, GLenum a, GLenum p, GLint *v) {
    if (!G.GetFramebufferAttachmentParameteriv) return;
    G.GetFramebufferAttachmentParameteriv(t, bound(binding_of(t)) ? map_att(a) : a, p, v);
}
static void map_atts(GLenum t, GLsizei n, const GLenum *a, GLenum *out) {
    bool vfb = bound(binding_of(t));
    for (GLsizei i = 0; i < n; i++) out[i] = vfb ? map_att(a[i]) : a[i];
}
static SYSV void sh_glInvalidateFramebuffer(GLenum t, GLsizei n, const GLenum *a) {
    if (!G.InvalidateFramebuffer) return;
    if (n <= 0 || n > 16 || !a) { G.InvalidateFramebuffer(t, n, a); return; }
    GLenum m[16];
    map_atts(t, n, a, m);
    G.InvalidateFramebuffer(t, n, m);
}
static SYSV void sh_glInvalidateSubFramebuffer(GLenum t, GLsizei n, const GLenum *a, GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!G.InvalidateSubFramebuffer) return;
    if (n <= 0 || n > 16 || !a) { G.InvalidateSubFramebuffer(t, n, a, x, y, w, h); return; }
    GLenum m[16];
    map_atts(t, n, a, m);
    G.InvalidateSubFramebuffer(t, n, m, x, y, w, h);
}

static const shim_entry k_vfb[] = {
    SHIM(glBindFramebuffer), SHIM(glBindFramebufferEXT), SHIM(glDrawBuffer), SHIM(glReadBuffer),
    SHIM(glDrawBuffers), SHIM(glDrawBuffersARB), SHIM(glGetIntegerv), SHIM(glGetFramebufferAttachmentParameteriv),
    SHIM(glInvalidateFramebuffer), SHIM(glInvalidateSubFramebuffer),
};

void vfb_register(void) { REGISTER_TABLE(k_vfb); }
