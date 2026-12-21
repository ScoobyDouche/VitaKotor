/* gl_patch.c -- wire the companion's real GLES2 imports to vitaGL.
 *
 * libandroid_port.so exposes android_port_gl* wrappers to the game, but the
 * wrappers themselves import the *real* gl* entry points (141 of them). This
 * table resolves them to vitaGL.
 *
 * Three groups:
 *   (1) direct     -- integer/pointer signatures map straight to vitaGL.
 *   (2) float shims -- functions taking GLfloat BY VALUE. The Android .so is
 *       softfp (floats in core regs r0-r3); vitaGL here is hardfp (floats in
 *       VFP). A hardfp function whose params are declared uint32_t receives the
 *       softfp bit patterns in core regs unchanged; we reinterpret to float and
 *       call vitaGL normally (hardfp->hardfp). Pointer variants (*fv, Matrix*fv)
 *       need no shim -- pointers pass in core regs in both ABIs.
 *   (3) gap stubs  -- 14 symbols vitaGL does not implement; safe bring-up
 *       defaults (no-ops / zero-fill) so shader/query paths don't wild-branch.
 */

#include <vitasdk.h>
#include <kubridge.h>
#include <vitaGL.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "so_util.h"
#include "config.h"
#include "main.h"
#include "gl_patch.h"
#include "glsl_prep.h"
#include "dynlib.h"
#include "audio_patch.h"
#include "bink_patch.h"
#include "sdl_patch.h"
#include "log.h"
#include "loadscreen.h"
#include "gxm_patcher.h"
#include "gameprof.h"
#include "srv_overlap.h"
#include "lzma_cache.h"
#include "snd_prefetch.h"
#include "obb_cache.h"
#include "gl_thread.h"

#ifndef SCE_KERNEL_MEMBLOCK_TYPE_USER_RX
#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RX 0x0C20D050
#endif
#if GL_CALL_CENSUS
static void glc_report(unsigned frames);
#endif
#if GL_THREAD
static const char *glq_name_of(uintptr_t fn);
#endif

static inline float u2f(uint32_t u) { union { uint32_t u; float f; } c; c.u = u; return c.f; }

/* Render-thread plumbing (GL_THREAD, gl_thread.c). Q() queues a vitaGL call
 * whose arguments are all integers or pointers to GL-owned state; QC() also
 * copies `bytes` of caller memory found at argument `pi`. With GL_THREAD off
 * both are the plain call. Wrappers built on these run on the game thread and
 * keep the shadow state below; every table entry that is not one of them
 * reaches vitaGL through an RPC thunk instead (gl_get_dynlib). */
#if GL_THREAD
#define GLQ_NARG(...) GLQ_NARG_(__VA_ARGS__, 6, 5, 4, 3, 2, 1, 0)
#define GLQ_NARG_(a, b, c, d, e, f, N, ...) N
#define GLQ_PAD(...) GLQ_PAD_(__VA_ARGS__, 0, 0, 0, 0, 0, 0)
#define GLQ_PAD_(a, b, c, d, e, f, ...) \
  (uint32_t)(a), (uint32_t)(b), (uint32_t)(c), (uint32_t)(d), (uint32_t)(e), (uint32_t)(f)
#define Q(f, ...) glq_put_fast((const void *)(f), GLQ_NARG(__VA_ARGS__), GLQ_PAD(__VA_ARGS__))
#define Q0(f) glq_put((const void *)(f), 0, 0, 0, 0, 0, 0, 0)
#define QC(f, pi, bytes, ...) do { \
    const uint32_t a_[] = { GLQ_PAD(__VA_ARGS__) }; \
    glq_put_copy((const void *)(f), GLQ_NARG(__VA_ARGS__), a_, (pi), \
                 (const void *)a_[(pi)], (uint32_t)(bytes)); \
  } while (0)
#else
#define Q(f, ...) f(__VA_ARGS__)
#define Q0(f) f()
#define QC(f, pi, bytes, ...) f(__VA_ARGS__)
#endif

// Per-call GL trace budget lives in config.h (GL_TRACE_LIMIT) so it can be
// re-armed for bring-up without editing this file. Declared early so both
// glViewport_t and the GLLOG block below can gate on it.
static int g_gl_seq = 0;

/* -- (2) softfp->hardfp float-by-value shims -------------------------------- */
static void glClearColor_s(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
  glClearColor(u2f(r), u2f(g), u2f(b), u2f(a));
}
static void glClearDepthf_s(uint32_t d) { glClearDepthf(u2f(d)); }
static void glDepthRangef_s(uint32_t n, uint32_t f) { glDepthRangef(u2f(n), u2f(f)); }
static void glLineWidth_s(uint32_t w) { glLineWidth(u2f(w)); }
static void glPolygonOffset_s(uint32_t factor, uint32_t units) { glPolygonOffset(u2f(factor), u2f(units)); }
static void glTexParameterf_s(uint32_t target, uint32_t pname, uint32_t param) {
  glTexParameterf(target, pname, u2f(param));
}
static void glUniform1f_s(uint32_t loc, uint32_t v0) { glUniform1f(loc, u2f(v0)); }
static void glUniform2f_s(uint32_t loc, uint32_t v0, uint32_t v1) { glUniform2f(loc, u2f(v0), u2f(v1)); }
static void glUniform3f_s(uint32_t loc, uint32_t v0, uint32_t v1, uint32_t v2) {
  glUniform3f(loc, u2f(v0), u2f(v1), u2f(v2));
}
static void glUniform4f_s(uint32_t loc, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3) {
  glUniform4f(loc, u2f(v0), u2f(v1), u2f(v2), u2f(v3));
}
static void glVertexAttrib1f_s(uint32_t i, uint32_t v0) { glVertexAttrib1f(i, u2f(v0)); }
static void glVertexAttrib2f_s(uint32_t i, uint32_t v0, uint32_t v1) { glVertexAttrib2f(i, u2f(v0), u2f(v1)); }
static void glVertexAttrib3f_s(uint32_t i, uint32_t v0, uint32_t v1, uint32_t v2) {
  glVertexAttrib3f(i, u2f(v0), u2f(v1), u2f(v2));
}
static void glVertexAttrib4f_s(uint32_t i, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3) {
  glVertexAttrib4f(i, u2f(v0), u2f(v1), u2f(v2), u2f(v3));
}

/* Shadow of the state the game reads back every frame, so those reads need
 * not wait for the render thread. Kept by the wrappers below whether or not
 * the queue is on, seeded from vitaGL when it starts and re-read after every
 * RPC (glq_reseed), when anything vitaGL did behind our back is settled. The
 * getters list which pnames the game asks for (from libandroid_port.so's
 * call sites); everything else is an RPC. */
static GLint    s_viewport[4];
static GLint    s_fb;                    /* GL_FRAMEBUFFER_BINDING            */
static GLint    s_blend_src = GL_ONE, s_blend_dst = GL_ZERO;
static GLint    s_prog;                  /* GL_CURRENT_PROGRAM (unfiltered)   */
static GLint    s_elembuf;               /* GL_ELEMENT_ARRAY_BUFFER_BINDING   */
#if GL_THREAD
static GLint    s_max_tex;
#endif
static GLboolean s_blend, s_scissor;
static GLint    s_scissor_box[4];
static uint32_t s_clear[4];              /* GL_COLOR_CLEAR_VALUE, float bits  */
static uint32_t s_attr_en;               /* enabled vertex attribute arrays   */
#if GL_FILTER_REDUNDANT_STATE
static int      s_depth_mask = -1, s_color_mask = -1;  /* -1: not known yet */
static int64_t  s_stencil_mask = -1;
#endif
static unsigned g_state_skipped_win = 0;  /* repeated state calls not queued */
static uint32_t s_attr_client;           /* ... whose pointer is client memory */
#define GLQ_ATTRS 16
static struct { GLint size; GLenum type; GLboolean norm; GLsizei stride; const void *ptr; }
  s_attr[GLQ_ATTRS];                     /* last glVertexAttribPointer per index */

/* (2q) the float shims, queued: the render thread runs the _s shim. */
static void glClearColor_q(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
  s_clear[0] = r; s_clear[1] = g; s_clear[2] = b; s_clear[3] = a;
  Q(glClearColor_s, r, g, b, a);
}
static void glClearDepthf_q(uint32_t d) { Q(glClearDepthf_s, d); }
static void glDepthRangef_q(uint32_t n, uint32_t f) { Q(glDepthRangef_s, n, f); }
static void glLineWidth_q(uint32_t w) { Q(glLineWidth_s, w); }
static void glPolygonOffset_q(uint32_t f, uint32_t u) { Q(glPolygonOffset_s, f, u); }
static void glTexParameterf_q(uint32_t t, uint32_t p, uint32_t v) { Q(glTexParameterf_s, t, p, v); }
static void glUniform1f_q(uint32_t l, uint32_t a) { Q(glUniform1f_s, l, a); }
static void glUniform2f_q(uint32_t l, uint32_t a, uint32_t b) { Q(glUniform2f_s, l, a, b); }
static void glUniform3f_q(uint32_t l, uint32_t a, uint32_t b, uint32_t c) { Q(glUniform3f_s, l, a, b, c); }
static void glUniform4f_q(uint32_t l, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  Q(glUniform4f_s, l, a, b, c, d);
}
static void glVertexAttrib1f_q(uint32_t i, uint32_t a) { Q(glVertexAttrib1f_s, i, a); }
static void glVertexAttrib2f_q(uint32_t i, uint32_t a, uint32_t b) { Q(glVertexAttrib2f_s, i, a, b); }
static void glVertexAttrib3f_q(uint32_t i, uint32_t a, uint32_t b, uint32_t c) {
  Q(glVertexAttrib3f_s, i, a, b, c);
}
static void glVertexAttrib4f_q(uint32_t i, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  Q(glVertexAttrib4f_s, i, a, b, c, d);
}

/* Highest 16-bit index each element buffer holds, noted as the game uploads
 * it. A client-vertex draw whose indices live in a VBO needs to know how many
 * vertices to copy, and the buffer's own memory is vitaGL's; the loading
 * screen draws ~1800 of these per window. An upper bound is all it takes, so
 * sub-uploads only ever raise the figure. */
#define IDXMAX_SLOTS 512
static struct { GLuint buf; uint32_t max; } g_idxmax[IDXMAX_SLOTS];
static int idxmax_slot(GLuint b, int add) {
  if (!b) return -1;
  unsigned h = ((uint32_t)b >> 4) * 2654435761u >> 23;   /* 9 bits */
  for (unsigned k = 0; k < IDXMAX_SLOTS; k++) {
    unsigned i = (h + k) & (IDXMAX_SLOTS - 1);
    if (g_idxmax[i].buf == b) return (int)i;
    if (!g_idxmax[i].buf) {
      if (!add) return -1;
      g_idxmax[i].buf = b;
      g_idxmax[i].max = 0;
      return (int)i;
    }
  }
  return -1;
}
static void idxmax_note(GLuint b, const void *d, GLsizeiptr sz, int replace) {
  int i = idxmax_slot(b, 1);
  if (i < 0) return;
  uint32_t mx = replace ? 0 : g_idxmax[i].max;
  if (!d) mx = 0xFFFFu;                        /* contents unknown: worst case */
  else {
    const uint16_t *p = d;
    for (GLsizeiptr k = 0; k < sz / 2; k++) if (p[k] > mx) mx = p[k];
  }
  g_idxmax[i].max = mx;
}

/* (1q) direct maps that are hot enough to queue. Array arguments are copied. */
/* GL_FILTER_REDUNDANT_STATE: the game re-sends attribute enables, the active
 * unit and the write masks around every draw whether or not they changed. */
static void glEnableVertexAttribArray_q(GLuint i) {
#if GL_FILTER_REDUNDANT_STATE
  if (i < 32 && (s_attr_en & (1u << i))) { g_state_skipped_win++; return; }
#endif
  if (i < 32) s_attr_en |= 1u << i;
  Q(glEnableVertexAttribArray, i);
}
static void glDisableVertexAttribArray_q(GLuint i) {
#if GL_FILTER_REDUNDANT_STATE
  if (i < 32 && !(s_attr_en & (1u << i))) { g_state_skipped_win++; return; }
#endif
  if (i < 32) s_attr_en &= ~(1u << i);
  Q(glDisableVertexAttribArray, i);
}
static void glBlendFuncSeparate_q(GLenum sr, GLenum dr, GLenum sa, GLenum da) {
  s_blend_src = sr; s_blend_dst = dr;
  Q(glBlendFuncSeparate, sr, dr, sa, da);
}
static void glBlendEquation_q(GLenum m) { Q(glBlendEquation, m); }
static void glBlendEquationSeparate_q(GLenum a, GLenum b) { Q(glBlendEquationSeparate, a, b); }
static void glStencilFunc_q(GLenum f, GLint r, GLuint m) { Q(glStencilFunc, f, r, m); }
static void glStencilFuncSeparate_q(GLenum fc, GLenum f, GLint r, GLuint m) { Q(glStencilFuncSeparate, fc, f, r, m); }
static void glStencilMask_q(GLuint m) {
#if GL_FILTER_REDUNDANT_STATE
  if (s_stencil_mask == (int64_t)m) { g_state_skipped_win++; return; }
  s_stencil_mask = m;
#endif
  Q(glStencilMask, m);
}
static void glStencilMaskSeparate_q(GLenum fc, GLuint m) {
#if GL_FILTER_REDUNDANT_STATE
  s_stencil_mask = fc == GL_FRONT_AND_BACK ? (int64_t)m : -1;
#endif
  Q(glStencilMaskSeparate, fc, m);
}
static void glStencilOp_q(GLenum a, GLenum b, GLenum c) { Q(glStencilOp, a, b, c); }
static void glStencilOpSeparate_q(GLenum fc, GLenum a, GLenum b, GLenum c) { Q(glStencilOpSeparate, fc, a, b, c); }
static void glUniform2i_q(GLint l, GLint a, GLint b) { Q(glUniform2i, l, a, b); }
static void glUniform3i_q(GLint l, GLint a, GLint b, GLint c) { Q(glUniform3i, l, a, b, c); }
static void glUniform4i_q(GLint l, GLint a, GLint b, GLint c, GLint d) { Q(glUniform4i, l, a, b, c, d); }
static void glBufferSubData_q(GLenum t, GLintptr o, GLsizeiptr sz, const void *d) {
  if (t == GL_ELEMENT_ARRAY_BUFFER && sz > 0) idxmax_note((GLuint)s_elembuf, d, sz, 0);
  QC(glBufferSubData, 3, sz > 0 ? sz : 0, t, o, sz, d);
}
#define UNIFORM_V_Q(name, T, k) \
  static void name##_q(GLint l, GLsizei n, const T *v) { QC(name, 2, (n > 0 ? n : 0) * (k) * 4, l, n, v); }
UNIFORM_V_Q(glUniform1fv, GLfloat, 1)
UNIFORM_V_Q(glUniform2fv, GLfloat, 2)
UNIFORM_V_Q(glUniform3fv, GLfloat, 3)
UNIFORM_V_Q(glUniform4fv, GLfloat, 4)
UNIFORM_V_Q(glUniform1iv, GLint, 1)
UNIFORM_V_Q(glUniform2iv, GLint, 2)
UNIFORM_V_Q(glUniform3iv, GLint, 3)
UNIFORM_V_Q(glUniform4iv, GLint, 4)
#define UNIFORM_M_Q(name, k) \
  static void name##_q(GLint l, GLsizei n, GLboolean tr, const GLfloat *v) { \
    QC(name, 3, (n > 0 ? n : 0) * (k) * (k) * 4, l, n, tr, v); \
  }
UNIFORM_M_Q(glUniformMatrix2fv, 2)
UNIFORM_M_Q(glUniformMatrix3fv, 3)
UNIFORM_M_Q(glUniformMatrix4fv, 4)
#define ATTRIB_V_Q(name, k) \
  static void name##_q(GLuint i, const GLfloat *v) { QC(name, 1, (k) * 4, i, v); }
ATTRIB_V_Q(glVertexAttrib1fv, 1)
ATTRIB_V_Q(glVertexAttrib2fv, 2)
ATTRIB_V_Q(glVertexAttrib3fv, 3)
ATTRIB_V_Q(glVertexAttrib4fv, 4)

/* -- (3) gap stubs: not implemented by vitaGL ------------------------------- */
static void glBlendColor_g(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { (void)r;(void)g;(void)b;(void)a; }
static void glCompressedTexSubImage2D_g(GLenum t, GLint l, GLint xo, GLint yo, GLsizei w, GLsizei h,
                                        GLenum fmt, GLsizei sz, const void *d) {
  (void)t;(void)l;(void)xo;(void)yo;(void)w;(void)h;(void)fmt;(void)sz;(void)d;
}
static void glDetachShader_g(GLuint p, GLuint s) { (void)p;(void)s; }
static void glGetRenderbufferParameteriv_g(GLenum t, GLenum p, GLint *params) { (void)t;(void)p; if (params) params[0] = 0; }
static void glGetShaderPrecisionFormat_g(GLenum st, GLenum pt, GLint *range, GLint *precision) {
  (void)st;(void)pt;
  if (range) { range[0] = 127; range[1] = 127; }
  if (precision) *precision = 23;  /* highp float */
}
static void glGetTexParameterfv_g(GLenum t, GLenum p, GLfloat *params) { (void)t;(void)p; if (params) params[0] = 0.0f; }
static void glGetTexParameteriv_g(GLenum t, GLenum p, GLint *params) { (void)t;(void)p; if (params) params[0] = 0; }
static void glGetUniformfv_g(GLuint prog, GLint loc, GLfloat *params) { (void)prog;(void)loc; if (params) params[0] = 0.0f; }
static void glGetUniformiv_g(GLuint prog, GLint loc, GLint *params) { (void)prog;(void)loc; if (params) params[0] = 0; }
static GLboolean glIsBuffer_g(GLuint b) { return b ? GL_TRUE : GL_FALSE; }
static GLboolean glIsShader_g(GLuint s) { return s ? GL_TRUE : GL_FALSE; }
static void glSampleCoverage_g(uint32_t value, GLboolean invert) { (void)value;(void)invert; }
static void glTexParameterfv_g(GLenum target, GLenum pname, const GLfloat *params) {
  if (params) glTexParameteri(target, pname, (GLint)params[0]);
}
static void glValidateProgram_g(GLuint p) { (void)p; }


/* -- GL lifecycle tracing ---------------------------------------------------
 * The game's GL init is otherwise invisible in the log. These wrappers trace
 * the shape of bring-up (capability queries, shader pipeline, first frame) so a
 * silent hang/abort in the GL region is localised. Shader compile/link failures
 * dump the vitaGL/vitashark info log -- the usual suspect for a stall here.
 */
static const GLubyte *glGetString_t(GLenum name) {
  log_printf("[GL] glGetString(0x%x) ...", (unsigned)name);
  const GLubyte *s = glGetString(name);
  log_printf("[GL] glGetString(0x%x) -> \"%s\"", (unsigned)name, s ? (const char *)s : "(null)");
  return s;
}
static GLuint glCreateShader_t(GLenum type) {
  log_printf("[GL] glCreateShader(0x%x) ...", (unsigned)type);   // log BEFORE: first
  GLuint id = glCreateShader(type);                              // call may lazily
  log_printf("[GL] glCreateShader(0x%x) -> %u", (unsigned)type, (unsigned)id);  // init vitashark
  return id;
}

static void glShaderSource_t(GLuint sh, GLsizei count, const GLchar *const *str, const GLint *len) {
  // vitaGL finds varying declarations by text-scanning for the keyword, with no
  // preprocessor evaluation at all -- so it reserves a GXM TEXCOORD slot for
  // every declaration in the ubershader, including the ~18 that the #if guards
  // discard and any that merely appear in a comment. That overflows
  // MAX_CG_TEXCOORD_ID (10), force-binds the excess to TEXCOORD9 and faults
  // inside the shader compiler at glLinkProgram. Do the dead-declaration
  // elimination here, on a concatenated copy, before vitaGL ever sees it.
  size_t total = 1;
  for (int s = 0; s < count && str; s++)
    total += (len && len[s] >= 0) ? (size_t)len[s] : (str[s] ? strlen(str[s]) : 0);

  char *joined = (char *)malloc(total);
  if (joined) {
    size_t off = 0;
    for (int s = 0; s < count && str; s++) {
      if (!str[s]) continue;
      size_t l = (len && len[s] >= 0) ? (size_t)len[s] : strlen(str[s]);
      memcpy(joined + off, str[s], l);
      off += l;
    }
    joined[off] = '\0';

    int raw = 0, live = 0;
    if (glsl_prep_strip_dead_varyings(joined, &raw, &live)) {
      log_printf("[GL] glShaderSource(sh=%u): varyings %d seen by vitaGL -> %d live",
                 (unsigned)sh, raw, live);
      if (live > 10)
        log_printf("[GL] WARNING sh=%u: %d live varyings still exceeds the 10-slot "
                   "TEXCOORD budget -- link will overflow", (unsigned)sh, live);
      const GLchar *one = joined;
      glShaderSource(sh, 1, &one, NULL);
      free(joined);
      return;
    }
    log_printf("[GL] glShaderSource(sh=%u): varying pre-pass declined this source, "
               "passing it through unmodified", (unsigned)sh);
    free(joined);
  }

  glShaderSource(sh, count, str, len);
}
static void glCompileShader_t(GLuint sh) {
  log_printf("[GL] glCompileShader(%u) ...", (unsigned)sh);
  glCompileShader(sh);
  GLint ok = 0;
  glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char info[512]; info[0] = '\0';
    glGetShaderInfoLog(sh, sizeof(info), NULL, info);
    log_printf("[GL] !!! shader %u COMPILE FAILED: %s", (unsigned)sh, info);
  } else {
    log_printf("[GL] shader %u compiled OK", (unsigned)sh);
  }
}
// vitaGL's glReleaseShaderCompiler calls shark_end(), which tears the runtime
// shader compiler down for good. That is a reasonable thing to honour on a
// desktop driver, but vitaGL is in VGL_MODE_POSTPONED here: GLSL is translated
// and compiled lazily inside *every* glLinkProgram. Once shark is ended,
// shark_compile_shader_extended returns NULL on its first instruction -- without
// invoking the compiler, so it emits no diagnostics at all -- vitaGL leaves
// shader->prog NULL, and glLinkProgram's set_default_attrib_binding() hands that
// NULL to sceGxmProgramGetParameterCount, which faults at FAR=0x24 inside
// SceGxm. libandroid_port.so imports this entry point, so the game can pull the
// rug out from under every shader it has not compiled yet. Refuse to do it: we
// keep the compiler alive for the life of the process.
static void glReleaseShaderCompiler_t(void) {
  extern GLboolean is_shark_online;
  log_printf("[GL] glReleaseShaderCompiler() IGNORED (would shark_end() and make "
             "every later shader compile fail silently; shark_online=%d)",
             (int)is_shark_online);
}
static GLuint   g_cur_prog = 0;           /* redundant program-switch shadow */
static unsigned g_prog_skipped_win = 0;
static unsigned g_links_frame = 0;
static uint64_t g_link_us_frame = 0;

static void glLinkProgram_t(GLuint p) {
  extern GLboolean is_shark_online;
  log_printf("[GL] glLinkProgram(%u) ... shark_online=%d", (unsigned)p,
             (int)is_shark_online);
  uint64_t link_start = sceKernelGetProcessTimeWide();
  glLinkProgram(p);
  g_link_us_frame += sceKernelGetProcessTimeWide() - link_start;
  g_links_frame++;
  g_cur_prog = 0;             /* relinking can change what this id draws with */
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char info[512]; info[0] = '\0';
    glGetProgramInfoLog(p, sizeof(info), NULL, info);
    log_printf("[GL] !!! program %u LINK FAILED: %s", (unsigned)p, info);
  } else {
    log_printf("[GL] program %u linked OK", (unsigned)p);
  }
}
static void glViewport_t(GLint x, GLint y, GLsizei w, GLsizei h) {
  if (g_gl_seq < GL_TRACE_LIMIT)  // silence with the rest of the per-call trace
    log_printf("[GL] glViewport(%d, %d, %d, %d)", x, y, (int)w, (int)h);
  s_viewport[0] = x; s_viewport[1] = y; s_viewport[2] = w; s_viewport[3] = h;
  Q(glViewport, x, y, w, h);
  if (g_gl_gui_viewport_scope) {
    s_scissor_box[0] = x; s_scissor_box[1] = y; s_scissor_box[2] = w; s_scissor_box[3] = h;
    Q(glScissor, x, y, w, h);
    Q(glEnable, GL_SCISSOR_TEST);
    s_scissor = GL_TRUE;
  }
}
// Draw/clear accounting. The first few of each are logged in full; after that we
// only count, and gl_patch_on_swap() prints a per-frame-window summary. Both the
// "since last summary" and lifetime totals are tracked so a stuck render loop
// (identical draw count every window) is distinguishable from an advancing one.
int g_gl_gui_viewport_scope = 0;
static int g_clear_n = 0, g_draw_n = 0;
static unsigned g_arrays_win = 0, g_elements_win = 0, g_clears_win = 0;
static unsigned g_arrays_tot = 0, g_elements_tot = 0;
static unsigned g_clears_frame = 0;
static void glClear_t(GLbitfield mask) {
  if (g_clear_n < 5) log_printf("[GL] glClear(0x%x) #%d", (unsigned)mask, g_clear_n);
  g_clear_n++;
  g_clears_win++; g_clears_frame++;
  Q(glClear, mask);
}
// g_cur_tex mirrors the GL_TEXTURE_2D binding.
static unsigned g_cur_tex = 0;


/* Per-draw CPU cost is the remaining stutter lever: log119 hit ~745 draw calls a
 * frame at 13 fps (~103 us/draw), which is far too slow to be GPU fill. The two
 * usual causes are (a) client-side vertex arrays, which vitaGL must copy into the
 * circular pool on EVERY draw, and (b) redundant state changes. Count both so the
 * next tuning step is chosen from data rather than guessed. */
static unsigned g_draw_client_win = 0, g_draw_vbo_win = 0;
static unsigned g_prog_win = 0, g_texbind_win = 0, g_bufdata_win = 0;
static unsigned g_arrays_frame = 0, g_elements_frame = 0;
static unsigned g_draw_client_frame = 0, g_draw_vbo_frame = 0;
static unsigned g_prog_frame = 0, g_prog_skipped_frame = 0;
static unsigned g_texbind_frame = 0, g_bind_skipped_frame = 0;
static unsigned g_bufdata_frame = 0, g_texupload_frame = 0;
static uint64_t g_bufdata_bytes_frame = 0, g_texupload_bytes_frame = 0;
/* Attribute-offset high-water mark, for the geometry corruption. vitaGL used
 * shader attribute zero as a packed VBO's base even when another active
 * attribute started earlier in the vertex. KOTOR's skinned layout exposes it:
 * weights are shader attribute 0 at +0x20, while position is attribute 2 at
 * +0x00. Position-base underflow then lands in GXM's 16-bit attribute offset;
 * large absolute offsets also truncate in that field. The vitaGL patch uses the
 * lowest active memory offset as the stream base, leaving only 0x00..0x30 in
 * the attribute descriptors. Keep the high-water counters as a regression
 * witness for packed models above 64 KiB. */
static uintptr_t g_vap_max_off = 0;
static unsigned  g_vap_over64k = 0;
static unsigned g_bind_skipped_win = 0;   /* redundant binds we suppressed */
static unsigned g_nontex2d_binds = 0;     /* cube/3D binds -- the envmap path */

/* Live-texture census; the tallies live up here because the per-window stats
 * line below reports them. TEXKIND_MAX and the maintenance helpers are further
 * down with the rest of the texture-id bookkeeping. */
#define TEXKIND_MAX  4096
static uint32_t g_tex_bytes[TEXKIND_MAX];       /* per id, all mip levels */
static uint64_t g_tex_live = 0, g_tex_peak = 0; /* bytes currently uploaded */
static uint64_t g_tex_up = 0, g_tex_down = 0;   /* lifetime added / released */
static unsigned g_tex_n_live = 0, g_tex_untracked = 0;

/* 16-bit conversion state; up here because the stats line and the delete hook
 * both read it. The packer itself lives with the upload path further down. */
#define TEX16_NONE 0
#define TEX16_4444 1
#define TEX16_565  2
static uint8_t  g_tex16[TEXKIND_MAX];
static unsigned g_tex16_n = 0;
static uint64_t g_tex16_saved = 0;          /* bytes NOT spent, lifetime */

/* Per-unit 2D binding shadow, owned by the redundant-bind filter. */
#define GL_MAX_TEXUNITS 8
static unsigned g_active_unit = 0;
static GLuint   g_bound2d[GL_MAX_TEXUNITS];
/* What each unit really has bound to GL_TEXTURE_2D, so g_cur_tex can follow
 * glActiveTexture. g_bound2d is the filter's shadow and is cleared whenever
 * it might be stale, which makes it unfit to name the texture an upload hits. */
static GLuint   g_unit2d[GL_MAX_TEXUNITS];


static GLuint   g_cur_arraybuf = 0;      /* last glBindBuffer(GL_ARRAY_BUFFER) */

/* glDraw time is sampled on one draw in eight and scaled: two clock reads a
 * draw cost ~0.8 ms a frame in the Upper City (0.68 us a read, log
 * 2026-10-22), for a figure that only needs to be right on average. */
static unsigned g_draw_sample;

static inline void draw_note_source(void) {
  if (g_cur_arraybuf) { g_draw_vbo_win++; g_draw_vbo_frame++; }
  else { g_draw_client_win++; g_draw_client_frame++; }
}

/* The draws themselves, timed; these run wherever the call executes, which is
 * the render thread once the queue is on. */
static void draw_arrays_x(GLenum mode, GLint first, GLsizei count) {
  if (++g_draw_sample & 7) { glDrawArrays(mode, first, count); return; }
  uint64_t t0 = sceKernelGetProcessTimeWide();
  glDrawArrays(mode, first, count);
  g_prof_draw_us += (sceKernelGetProcessTimeWide() - t0) * 8;
}
static void draw_elements_x(GLenum mode, GLsizei count, GLenum type, const void *idx) {
  if (++g_draw_sample & 7) { glDrawElements(mode, count, type, idx); return; }
  uint64_t t0 = sceKernelGetProcessTimeWide();
  glDrawElements(mode, count, type, idx);
  g_prof_draw_us += (sceKernelGetProcessTimeWide() - t0) * 8;
}

#if GL_THREAD
static int g_glq_begun = 0;
static void glq_begin(void);
#define GLQ_BEGUN g_glq_begun

/* A draw from client-memory vertices (the odd 2D element, ~1 a frame) reads
 * them during the draw. Rather than make the game wait, copy each enabled
 * client attribute's vertices [0, nverts) into the ring and queue a
 * glVertexAttribPointer at the copy ahead of the draw. Only when no VBO is
 * bound, so vitaGL takes the new pointer as an address, not a VBO offset.
 * The shadow keeps the game's own pointer, so the next client draw re-points
 * again. Returns 0 -> caller falls back to an RPC. */
static unsigned glq_type_bytes(GLenum t) {
  switch (t) {
  case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
  case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT_OES: case 0x140B: return 2;
  default: return 4;
  }
}
/* Why a client draw still went through an RPC, for the [glq] line. */
enum { CF_OFF, CF_ELEMBUF, CF_VERTS, CF_ATTR, CF_BIG, CF_N };
static unsigned g_cf[CF_N];
static uint32_t g_cf_big_max;             /* largest refused copy this window */
static int glq_copy_client_attribs(uint32_t nverts) {
  uint32_t m = s_attr_en & s_attr_client, total = 0, bytes[GLQ_ATTRS];
  if (!g_glq_on) { g_cf[CF_OFF]++; return 0; }
  if (!nverts || nverts > 0x10000u) { g_cf[CF_VERTS]++; return 0; }
  for (unsigned i = 0; i < 32; i++) {
    if (!(m & (1u << i))) continue;
    if (i >= GLQ_ATTRS || !s_attr[i].ptr || s_attr[i].size < 1 || s_attr[i].size > 4) {
      g_cf[CF_ATTR]++;
      return 0;
    }
    uint32_t elem = (uint32_t)s_attr[i].size * glq_type_bytes(s_attr[i].type);
    uint32_t st = s_attr[i].stride ? (uint32_t)s_attr[i].stride : elem;
    bytes[i] = (nverts - 1u) * st + elem;
    total += bytes[i];
  }
  if (total > GL_THREAD_CLIENT_COPY_MAX) {
    g_cf[CF_BIG]++;
    if (total > g_cf_big_max) g_cf_big_max = total;
    return 0;
  }
  /* vitaGL takes a pointer as a VBO offset if a VBO is bound when it is set
   * (as GL does), so set the copies with none bound and put it back after.
   * The draw itself only reads the pointers captured here. */
  if (g_cur_arraybuf) Q(glBindBuffer, GL_ARRAY_BUFFER, 0);
  for (unsigned i = 0; i < GLQ_ATTRS; i++)
    if (m & (1u << i))
      QC(glVertexAttribPointer, 5, bytes[i], i, s_attr[i].size, s_attr[i].type,
         s_attr[i].norm, s_attr[i].stride, s_attr[i].ptr);
  if (g_cur_arraybuf) Q(glBindBuffer, GL_ARRAY_BUFFER, g_cur_arraybuf);
  return 1;
}
static uint32_t glq_max_index(const void *idx, GLsizei count, GLenum type) {
  uint32_t mx = 0;
  if (type == GL_UNSIGNED_BYTE) {
    const uint8_t *p = idx; for (GLsizei i = 0; i < count; i++) if (p[i] > mx) mx = p[i];
  } else if (type == GL_UNSIGNED_INT) {
    const uint32_t *p = idx; for (GLsizei i = 0; i < count; i++) if (p[i] > mx) mx = p[i];
  } else {
    const uint16_t *p = idx; for (GLsizei i = 0; i < count; i++) if (p[i] > mx) mx = p[i];
  }
  return mx;
}
#else
#define GLQ_BEGUN 0
#endif

static void glDrawArrays_t(GLenum mode, GLint first, GLsizei count) {
  if (loadscreen_active()) loadscreen_end();   /* first real frame: hand over */
#if GL_THREAD
  if (!g_glq_begun) glq_begin();               /* ...and from here on, queue */
#endif
  if (g_draw_n < 20) log_printf("[GL] glDrawArrays(mode=0x%x, first=%d, count=%d) #%d",
                               (unsigned)mode, first, (int)count, g_draw_n);
  g_draw_n++; g_arrays_win++; g_arrays_frame++; g_arrays_tot++; draw_note_source();
#if GL_THREAD
  /* Client-memory vertices are read during the draw, and their extent is the
   * shader's business: let the game wait rather than guess what to copy. */
  if (s_attr_en & s_attr_client) {
    if (first >= 0 && count > 0 && glq_copy_client_attribs((uint32_t)first + (uint32_t)count)) {
      Q(draw_arrays_x, mode, first, count);
      return;
    }
    const uint32_t a[9] = { mode, (uint32_t)first, (uint32_t)count };
    glq_rpc((const void *)draw_arrays_x, a);
    return;
  }
#endif
  Q(draw_arrays_x, mode, first, count);
}

static void glDrawElements_t(GLenum mode, GLsizei count, GLenum type, const void *idx) {
  if (loadscreen_active()) loadscreen_end();   /* first real frame: hand over */
#if GL_THREAD
  if (!g_glq_begun) glq_begin();
#endif
  if (g_draw_n < 20) log_printf("[GL] glDrawElements(mode=0x%x, count=%d, type=0x%x) #%d",
                               (unsigned)mode, (int)count, (unsigned)type, g_draw_n);
  g_draw_n++; g_elements_win++; g_elements_frame++; g_elements_tot++; draw_note_source();
#if GL_THREAD
  unsigned isz = (type == GL_UNSIGNED_BYTE) ? 1u : (type == GL_UNSIGNED_INT) ? 4u : 2u;
  if (s_attr_en & s_attr_client) {
    int slot;
    if (s_elembuf) {                           /* indices in a VBO */
      /* A failed copy counts its own reason; only an unknown index range
       * counts here. */
      if (type == GL_UNSIGNED_SHORT && count > 0 &&
          (slot = idxmax_slot((GLuint)s_elembuf, 0)) >= 0) {
        if (glq_copy_client_attribs(g_idxmax[slot].max + 1u)) {
          Q(draw_elements_x, mode, count, type, idx);
          return;
        }
      } else g_cf[CF_ELEMBUF]++;
    } else if (!idx || count <= 0) g_cf[CF_ELEMBUF]++;
    else if (glq_copy_client_attribs(glq_max_index(idx, count, type) + 1u)) {
      QC(draw_elements_x, 3, (uint32_t)count * isz, mode, count, type, idx);
      return;
    }
    const uint32_t a[9] = { mode, (uint32_t)count, type, (uint32_t)idx };
    glq_rpc((const void *)draw_elements_x, a);
    return;
  }
  if (!s_elembuf && idx && count > 0) {        /* client index list: copy it */
    QC(draw_elements_x, 3, (uint32_t)count * isz, mode, count, type, idx);
    return;
  }
#endif
  Q(draw_elements_x, mode, count, type, idx);
}
volatile uint64_t g_last_swap_end_us;

void gl_patch_on_swap(uint64_t swap_begin_us, uint64_t swap_end_us) {
  static unsigned frame = 0;
  static uint64_t prev_swap_end = 0, timing_sum = 0, timing_max = 0;
  static unsigned timing_n = 0, over50 = 0, over80 = 0;
  static uint64_t last_hitch_log = 0;
  static unsigned hitch_suppressed = 0, hitch_suppressed_max = 0;
  static io_perf_t prev_io;
  static audio_perf_t prev_audio;
  static engine_perf_t prev_engine;
  static sdl_perf_t prev_sdl;
  static unsigned policy_seen = 0;
  static unsigned skip_groups[6];
  io_perf_t io;
  audio_perf_t audio;
  engine_perf_t engine;
  sdl_perf_t sdl;
  io_perf_snapshot(&io);
  audio_perf_snapshot(&audio);
  engine_perf_snapshot(&engine, swap_begin_us);
  sdl_perf_snapshot(&sdl);
  frame++;
  gxmp_on_swap();

  if (engine.policy_seq != policy_seen) {
    unsigned bucket = engine.selected_skip == 0 ? 0 : engine.selected_skip == 1 ? 1 :
                      engine.selected_skip == 3 ? 2 : engine.selected_skip == 6 ? 3 :
                      engine.selected_skip == 10 ? 4 : 5;
    skip_groups[bucket]++;
    policy_seen = engine.policy_seq;
  }

  if (prev_swap_end) {
    uint64_t work_us = swap_begin_us - prev_swap_end;
    uint64_t swap_us = swap_end_us - swap_begin_us;
    uint64_t total_us = swap_end_us - prev_swap_end;
    timing_sum += total_us;
    if (total_us > timing_max) timing_max = total_us;
    timing_n++;
    if (total_us >= 50000u) over50++;
    if (total_us >= 80000u) over80++;

#if FRAME_HITCH_TRACE_MS > 0
    if (total_us >= (uint64_t)FRAME_HITCH_TRACE_MS * 1000u) {
      if (!last_hitch_log || swap_end_us - last_hitch_log >=
                              (uint64_t)FRAME_HITCH_LOG_GAP_MS * 1000u) {
        unsigned feed_n = audio.feed_count - prev_audio.feed_count;
        uint64_t feed_us = audio.feed_us - prev_audio.feed_us;
        log_printf("[hitch] f=%u total=%u.%u ms (work=%u.%u swap=%u.%u) "
                   "draw A/E=%u/%u client/vbo=%u/%u clear=%u "
                   "tex=%u(%u KB) binds=%u/%u prog=%u/%u buf=%u(%u KB) "
                   "link=%u(%u ms) | OBB card=%u/%u KB in %u ms cache=%u seek=%u "
                     "open=%d | audio feed=%u/%llu us lifetimeMax=%u underrun=%u "
                    "| engine game=%u/%u ms screen=%u/%u ms "
                    "policy ai=%.1f skip=%u next=%.1f fps=%.1f movie=%d "
                     "delay=%u/%u/%u ms lifetimeMax=%u ms "
                    "rateLimited=%u(max %u.%u ms)",
                   frame, (unsigned)(total_us / 1000u), (unsigned)(total_us % 1000u) / 100u,
                   (unsigned)(work_us / 1000u), (unsigned)(work_us % 1000u) / 100u,
                   (unsigned)(swap_us / 1000u), (unsigned)(swap_us % 1000u) / 100u,
                   g_arrays_frame, g_elements_frame, g_draw_client_frame, g_draw_vbo_frame,
                   g_clears_frame, g_texupload_frame,
                   (unsigned)(g_texupload_bytes_frame >> 10), g_texbind_frame,
                   g_bind_skipped_frame, g_prog_frame, g_prog_skipped_frame,
                   g_bufdata_frame, (unsigned)(g_bufdata_bytes_frame >> 10),
                   g_links_frame, (unsigned)(g_link_us_frame / 1000u),
                   io.reads - prev_io.reads,
                   (unsigned)((io.card_bytes - prev_io.card_bytes) >> 10),
                   (unsigned)((io.card_us - prev_io.card_us) / 1000u),
                   io.hits - prev_io.hits, io.seeks - prev_io.seeks, io_open_count(),
                    feed_n, (unsigned long long)feed_us, audio.feed_max_us,
                   audio.underruns - prev_audio.underruns,
                   engine.game_calls - prev_engine.game_calls,
                   (unsigned)((engine.game_us - prev_engine.game_us) / 1000u),
                    engine.screen_calls - prev_engine.screen_calls,
                    (unsigned)((engine.screen_us - prev_engine.screen_us) / 1000u),
                    (double)engine.selector_ai_ms, engine.selected_skip,
                    (double)engine.next_ai_ms, (double)engine.display_fps, engine.movie_fps,
                    sdl.delay_calls - prev_sdl.delay_calls,
                    (unsigned)((sdl.delay_requested_us - prev_sdl.delay_requested_us) / 1000u),
                    (unsigned)((sdl.delay_actual_us - prev_sdl.delay_actual_us) / 1000u),
                    sdl.delay_max_us / 1000u,
                    hitch_suppressed,
                   hitch_suppressed_max / 1000u, (hitch_suppressed_max % 1000u) / 100u);
        if (engine.model_calls != prev_engine.model_calls ||
            engine.model_read_calls != prev_engine.model_read_calls)
          log_printf("[hitch]   models built=%u in %u ms, read from archive=%u in %u ms",
                     engine.model_calls - prev_engine.model_calls,
                     (unsigned)((engine.model_us - prev_engine.model_us) / 1000u),
                     engine.model_read_calls - prev_engine.model_read_calls,
                     (unsigned)((engine.model_read_us - prev_engine.model_read_us) / 1000u));
        gameprof_hitch_blame();
        last_hitch_log = swap_end_us;
        hitch_suppressed = hitch_suppressed_max = 0;
      } else {
        hitch_suppressed++;
        if (total_us > hitch_suppressed_max) hitch_suppressed_max = (unsigned)total_us;
      }
    }
#endif
    gameprof_frame_reset();
  }
  prev_swap_end = swap_end_us;
  g_last_swap_end_us = swap_end_us;
  prev_io = io;
  prev_audio = audio;
  prev_engine = engine;
  prev_sdl = sdl;
  engine_perf_presented();

  if (frame % 120 == 0) {  // ~ every couple seconds at 60fps
    log_printf("[GL] frame %u: this window drawArrays=%u drawElements=%u clears=%u"
               " | lifetime draws=%u | timing avg=%u.%u ms max=%u.%u ms >50=%u >80=%u",
               frame, g_arrays_win, g_elements_win, g_clears_win,
               g_arrays_tot + g_elements_tot,
               timing_n ? (unsigned)((timing_sum / timing_n) / 1000u) : 0,
               timing_n ? (unsigned)((timing_sum / timing_n) % 1000u) / 100u : 0,
               (unsigned)(timing_max / 1000u), (unsigned)(timing_max % 1000u) / 100u,
               over50, over80);
    log_printf("[GL]   per-window: clientArrayDraws=%u vboDraws=%u  texBinds=%u "
               "(skipped %u = %u%%) progSwitches=%u (skipped %u = %u%%) "
               "bufferUploads=%u nonTex2DBinds=%u maxAttrOff=0x%x over64k=%u "
               "repeatedStateDropped=%u\n"
               "[GL]   textures live: %u KB in %u ids (peak %u KB); "
               "lifetime %u KB up / %u KB released, %u untracked ids; "
               "16-bit: %u ids, %u KB saved",
               g_draw_client_win, g_draw_vbo_win, g_texbind_win, g_bind_skipped_win,
               g_texbind_win ? (g_bind_skipped_win * 100 / g_texbind_win) : 0,
               g_prog_win, g_prog_skipped_win,
               g_prog_win ? (g_prog_skipped_win * 100 / g_prog_win) : 0,
               g_bufdata_win, g_nontex2d_binds,
               (unsigned)g_vap_max_off, g_vap_over64k, g_state_skipped_win,
               (unsigned)(g_tex_live >> 10), g_tex_n_live, (unsigned)(g_tex_peak >> 10),
               (unsigned)(g_tex_up >> 10), (unsigned)(g_tex_down >> 10), g_tex_untracked,
                g_tex16_n, (unsigned)(g_tex16_saved >> 10));
    gxmp_window_report();
#if GL_CALL_CENSUS
    glc_report(120);
#endif
#if GL_THREAD
    gl_thread_report(120, glq_name_of);
    if (g_cf[CF_OFF] + g_cf[CF_ELEMBUF] + g_cf[CF_VERTS] + g_cf[CF_ATTR] + g_cf[CF_BIG])
      log_printf("[glq]   client draws not copied: off=%u indexVBO=%u verts=%u attr=%u big=%u (max %u KB)",
                 g_cf[CF_OFF], g_cf[CF_ELEMBUF], g_cf[CF_VERTS], g_cf[CF_ATTR], g_cf[CF_BIG],
                 (unsigned)(g_cf_big_max >> 10));
    memset(g_cf, 0, sizeof g_cf);
    g_cf_big_max = 0;
#endif
    gameprof_window_report();
    srv_overlap_window_report();
    lzma_cache_report();
    snd_prefetch_report();
    obb_cache_report();
    sdl_miss_cache_report();
    log_printf("[GL]   policy groups skip 0/1/3/6/10/other=%u/%u/%u/%u/%u/%u "
               "latest ai=%.1f->%u next=%.1f displayFPS=%.1f movieFPS=%d; "
               "SDL_Delay lifetime=%u requested=%u ms actual=%u ms lifetimeMax=%u ms",
               skip_groups[0], skip_groups[1], skip_groups[2], skip_groups[3],
               skip_groups[4], skip_groups[5], (double)engine.selector_ai_ms,
               engine.selected_skip, (double)engine.next_ai_ms,
               (double)engine.display_fps, engine.movie_fps, sdl.delay_calls,
               (unsigned)(sdl.delay_requested_us / 1000u),
               (unsigned)(sdl.delay_actual_us / 1000u), sdl.delay_max_us / 1000u);
    memset(skip_groups, 0, sizeof skip_groups);
    g_bind_skipped_win = g_prog_skipped_win = g_state_skipped_win = 0;
    g_arrays_win = g_elements_win = g_clears_win = 0;
    g_draw_client_win = g_draw_vbo_win = 0;
    g_texbind_win = g_prog_win = g_bufdata_win = 0;
    timing_sum = timing_max = 0;
    timing_n = over50 = over80 = 0;
  }
  g_arrays_frame = g_elements_frame = g_clears_frame = 0;
  g_draw_client_frame = g_draw_vbo_frame = 0;
  g_prog_frame = g_prog_skipped_frame = 0;
  g_texbind_frame = g_bind_skipped_frame = 0;
  g_bufdata_frame = g_texupload_frame = g_links_frame = 0;
  g_bufdata_bytes_frame = g_texupload_bytes_frame = g_link_us_frame = 0;
}
/* Capability-query getters. The companion's OpenGLES20Implementation::init()
 * fires ~18 of these before any other GL call, and feeds one straight into a
 * malloc size. If vitaGL doesn't handle an enum it leaves *params UNWRITTEN
 * (uninitialised) -> garbage count -> huge malloc / bad loop. The sentinel
 * pre-fill detects exactly that, and prints the value so we see the last query
 * before a hang. */
// log97: in-game, these getters alone emitted 6864 of the log's 19086 lines --
// the game polls GL_TEXTURE_BINDING_2D (0x8069) every few draws. Each line is a
// separate open/write/close on the memory card, so this was a large slice of the
// low frame rate. The *diagnostic* value is all in init (~18 cap queries) and the
// UNWRITTEN case; steady-state values are noise. Budget the normal case, and keep
// UNWRITTEN unconditional since it always signals a real vitaGL gap.
/* GLGET_TRACE_LIMIT lives in config.h so it can be re-armed without editing
 * this file. 0 disables the budgeted case; UNWRITTEN stays unconditional. */
static int g_glget_n = 0;
#define GLGETLOG(...) do { \
    if (g_glget_n < GLGET_TRACE_LIMIT) { \
      log_printf(__VA_ARGS__); \
      if (++g_glget_n == GLGET_TRACE_LIMIT) \
        log_printf("[GL] getter trace silenced after %d calls (steady state)", \
                   GLGET_TRACE_LIMIT); \
    } \
  } while (0)

static void glGetIntegerv_real(GLenum pname, GLint *params) {
  const GLint SENT = 0x0BADF00D;
  if (params) *params = SENT;
  glGetIntegerv(pname, params);
  if (params && *params == SENT)
    log_printf("[GL] glGetIntegerv(0x%x) -> UNWRITTEN (vitaGL ignored enum)", (unsigned)pname);
  else
    GLGETLOG("[GL] glGetIntegerv(0x%x) -> %d", (unsigned)pname, params ? *params : 0);
}

#if GL_THREAD
/* A getter the shadow cannot answer costs the game a wait for the render
 * thread. Name each kind once so the next log says what to shadow. */
static void glq_miss(const char *fn, GLenum pname) {
  static uint32_t seen[32];
  static unsigned n = 0;
  uint32_t key = (uint32_t)pname ^ ((uint32_t)fn[5] << 24);
  for (unsigned i = 0; i < n; i++) if (seen[i] == key) return;
  if (n < 32) seen[n++] = key;
  log_printf("[glq] %s(0x%x) is not shadowed: the game waits for the render thread",
             fn, (unsigned)pname);
}
#endif

static void glGetIntegerv_t(GLenum pname, GLint *params) {
#if GL_THREAD
  if (g_glq_on && params) {
    switch (pname) {
    case GL_VIEWPORT:            memcpy(params, s_viewport, sizeof s_viewport); return;
    case GL_SCISSOR_BOX:         memcpy(params, s_scissor_box, sizeof s_scissor_box); return;
    case GL_FRAMEBUFFER_BINDING: *params = s_fb; return;
    case GL_TEXTURE_BINDING_2D:
      if (g_active_unit < GL_MAX_TEXUNITS) { *params = (GLint)g_unit2d[g_active_unit]; return; }
      break;
    case GL_BLEND_SRC: case GL_BLEND_SRC_RGB: *params = s_blend_src; return;
    case GL_BLEND_DST: case GL_BLEND_DST_RGB: *params = s_blend_dst; return;
    case GL_MAX_TEXTURE_SIZE:    *params = s_max_tex; return;
    case GL_ARRAY_BUFFER_BINDING: *params = (GLint)g_cur_arraybuf; return;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING: *params = s_elembuf; return;
    case GL_CURRENT_PROGRAM:     *params = s_prog; return;
    }
    glq_miss("glGetIntegerv", pname);
    const uint32_t a[9] = { pname, (uint32_t)params };
    glq_rpc((const void *)glGetIntegerv_real, a);
    return;
  }
#endif
  glGetIntegerv_real(pname, params);
}
static void glGetBooleanv_t(GLenum pname, GLboolean *params) {
  const GLboolean SENT = 0x5A;
  if (params) *params = SENT;
  glGetBooleanv(pname, params);
  if (params && *params == SENT)
    log_printf("[GL] glGetBooleanv(0x%x) -> UNWRITTEN", (unsigned)pname);
  else
    GLGETLOG("[GL] glGetBooleanv(0x%x) -> %d", (unsigned)pname, params ? *params : 0);
}
static void glGetFloatv_real(GLenum pname, GLfloat *params);
static void glGetFloatv_t(GLenum pname, GLfloat *params) {
#if GL_THREAD
  if (g_glq_on && params) {
    if (pname == GL_COLOR_CLEAR_VALUE) { memcpy(params, s_clear, sizeof s_clear); return; }
    glq_miss("glGetFloatv", pname);
    const uint32_t a[9] = { pname, (uint32_t)params };
    glq_rpc((const void *)glGetFloatv_real, a);
    return;
  }
#endif
  glGetFloatv_real(pname, params);
}
static GLboolean glIsEnabled_q(GLenum cap) {
#if GL_THREAD
  if (g_glq_on) {
    if (cap == GL_BLEND) return s_blend;
    if (cap == GL_SCISSOR_TEST) return s_scissor;
    glq_miss("glIsEnabled", cap);
    const uint32_t a[9] = { cap };
    return (GLboolean)glq_rpc((const void *)glIsEnabled, a);
  }
#endif
  return glIsEnabled(cap);
}
static void glGetFloatv_real(GLenum pname, GLfloat *params) {
  union { uint32_t u; float f; } sent = { .u = 0x0BADF00D };
  if (params) *params = sent.f;
  glGetFloatv(pname, params);
  union { uint32_t u; float f; } got = { .f = params ? *params : 0.0f };
  if (params && got.u == sent.u)
    log_printf("[GL] glGetFloatv(0x%x) -> UNWRITTEN", (unsigned)pname);
  else
    GLGETLOG("[GL] glGetFloatv(0x%x) -> bits 0x%x", (unsigned)pname, (unsigned)got.u);
}

/* -- entry tracing for post-init setup calls --------------------------------
 * init() completes; the hang is the first GXM-touching GL call after it, which
 * is otherwise unlogged. These wrappers log on ENTRY (before calling through),
 * with a global sequence number, so the LAST line in the log is the call that
 * blocked -- even if it never returns. Restricted to the state/object-setup
 * surface a GL engine touches right after capability query. */
// log.c flushes every line to the SD card with its own open/write/close (~15ms).
// Tracing every GL call (~50/frame) therefore throttled the whole game to ~1 fps
// and starved its frame timers. Trace only the first GL_TRACE_LIMIT calls (see
// declaration above u2f) -- that covers init and the first frames, where every
// historical hang lived -- then auto-silence so steady state runs at native
// speed. Frame summaries, shader, link, and crash logging are unaffected.
#define GLLOG(fmt, ...) do { \
    int _s = g_gl_seq++; \
    if (_s < GL_TRACE_LIMIT) log_printf("[GL#%d] " fmt, _s, ##__VA_ARGS__); \
    else if (_s == GL_TRACE_LIMIT) \
      log_printf("[GL] per-call GL trace silenced after %d calls (steady state; " \
                 "frame/shader/link/crash logs continue)", GL_TRACE_LIMIT); \
    if (!GLQ_BEGUN) loadscreen_note_gl();  /* the loadscreen is over by then */ \
  } while (0)
static void glEnable_e(GLenum cap) {
  GLLOG("glEnable(0x%x)", (unsigned)cap);
  if (cap == GL_BLEND) s_blend = GL_TRUE;
  else if (cap == GL_SCISSOR_TEST) s_scissor = GL_TRUE;
  Q(glEnable, cap);
}
static void glDisable_e(GLenum cap) {
  GLLOG("glDisable(0x%x)", (unsigned)cap);
  if (cap == GL_BLEND) s_blend = GL_FALSE;
  else if (cap == GL_SCISSOR_TEST) s_scissor = GL_FALSE;
  Q(glDisable, cap);
}
/* Redundant-bind filter.
 *
 * log120: texBinds=1562368 against vboDraws=1549697 -- the game rebinds a texture
 * before essentially EVERY draw, and vitaGL's glBindTexture does real state work
 * each time. Skipping binds that do not change anything is free and safe, as long
 * as the shadow state is exact:
 *   - tracked PER TEXTURE UNIT (glBindTexture affects the active unit only)
 *   - GL_TEXTURE_2D only; every other target passes straight through
 *   - the whole shadow is dropped on glDeleteTextures, because ids get recycled
 *     and a stale entry would silently draw with the wrong texture
 *   - and binding ANY other target to a unit clears that unit's entry. Desktop
 *     GL keeps one binding per target per unit, so a cube bind would leave the
 *     2D binding intact and skipping the next 2D bind would be correct -- but
 *     GXM has a single texture per sampler slot and vitaGL is not obliged to
 *     model GL's per-target state. The shadow must not assume it does: kotor.vert
 *     samples u_texture2Sampler as a real GL_SAMPLER_CUBE for the environment
 *     map, so exactly the shiny-armour materials bind a cube to a unit that
 *     otherwise carries a 2D texture. Forgetting the entry costs one redundant
 *     bind on the rare cube path and cannot draw the wrong texture.
 * Set GL_FILTER_REDUNDANT_BINDS to 0 in config.h to rule this out. */

/* Sampler-unit assignments. glUniform1i is how every sampler in kotor.frag is
 * pointed at a texture unit, and it has been forwarded unwrapped all along --
 * so nothing in any log so far says which unit u_texture2Sampler actually
 * reads. If the cube sampler resolves to a unit carrying an ordinary 2D
 * texture, textureCube() returns that room texture and every USE_CUBEMAP
 * material -- armour, vibroblades, anything shiny -- takes on the colour of
 * the room, with no GL error and no MISMATCH. Log each distinct
 * (program, location, unit) once; there are only a handful. */
static struct { GLuint prog; GLint loc; GLint val; } g_u1i[32];
static unsigned g_u1i_n = 0;
static void glUniform1i_e(GLint location, GLint v) {
  if (v >= 0 && v < GL_MAX_TEXUNITS) {          /* plausible sampler unit */
    unsigned i;
    for (i = 0; i < g_u1i_n; i++)
      if (g_u1i[i].prog == g_cur_prog && g_u1i[i].loc == location && g_u1i[i].val == v) break;
    if (i == g_u1i_n && g_u1i_n < 32) {
      g_u1i[g_u1i_n].prog = g_cur_prog; g_u1i[g_u1i_n].loc = location;
      g_u1i[g_u1i_n].val = v; g_u1i_n++;
      log_printf("[GL] sampler: prog=%u loc=%d -> texture unit %d",
                 (unsigned)g_cur_prog, (int)location, (int)v);
    }
  }
  Q(glUniform1i, location, v);
}


static void glActiveTexture_e(GLenum t) {
  GLLOG("glActiveTexture(0x%x)", (unsigned)t);
  unsigned u = (unsigned)t - 0x84C0u;               /* GL_TEXTURE0 */
  /* A unit past the shadow table is left untracked (GL_MAX_TEXUNITS) rather
   * than folded onto unit 0, which would let unit 0's filter skip a bind it
   * never saw. */
#if GL_FILTER_REDUNDANT_STATE
  if (u < GL_MAX_TEXUNITS && u == g_active_unit) { g_state_skipped_win++; return; }
#endif
  g_active_unit = (u < GL_MAX_TEXUNITS) ? u : GL_MAX_TEXUNITS;
  /* Uploads go to the active unit's binding, not to the last one bound. */
  g_cur_tex = (u < GL_MAX_TEXUNITS) ? g_unit2d[u] : 0;
  Q(glActiveTexture, t);
}

/* Cube-texture lifetime, for the armour.
 *
 * log151 settled that the envmap itself is fine: all six faces arrive with full
 * mip chains at t=25s (faces seen 0x3f) and the cube is bound ~19k times across
 * the session. Yet the armour is correct at boot, correct in the Upper City, and
 * wrong again after returning to the Lower City -- so what breaks is tied to an
 * AREA TRANSITION, and the cube is only ever uploaded that one time.
 *
 * The obvious way that goes wrong: an area unload deletes textures, the cube's
 * id is freed, and a later glGenTextures hands the SAME id back for an ordinary
 * 2D texture. The game keeps sampling u_texture2Sampler through that id and gets
 * whatever 2D image now owns it -- which is exactly "smeared with a reflection
 * of the room". Nothing in GL complains, because the id is perfectly valid.
 *
 * Remember which ids were uploaded as cubes and say so, loudly, when one is
 * deleted or turns up bound as GL_TEXTURE_2D. Either line names the bug. */
/* Track what each texture id CURRENTLY is, not what it once was.
 *
 * The first version of this kept a list of ids that had ever been uploaded as a
 * cube and never forgot them, so once id 32 was recycled every later mention of
 * 32 fired again -- log152 has 50 such lines and only the first pair means
 * anything. Recycling an id is legal GL and by itself proves nothing.
 *
 * What would be a real fault is a MISMATCH: the game binding GL_TEXTURE_CUBE_MAP
 * to an id whose most recent upload was 2D. That is the one that puts a flat
 * image behind u_texture2Sampler and smears a character in reflections. So keep
 * one byte per id, set it on upload, clear it on delete, and only shout when a
 * bind disagrees with it. */
#define TEXKIND_MAX  4096
#define TEXKIND_NONE 0
#define TEXKIND_2D   1
#define TEXKIND_CUBE 2
static uint8_t  g_tex_kind[TEXKIND_MAX];
/* A normalization cube (see GL_NORMCUBE_SUBSTITUTE) recognised from its +X
 * face, overwritten once its last face is in. */
static GLuint   g_normcube_pending = 0;

/* Issue #11, reflections that follow the area. GLRender::EnableFragmentShaders
 * remembers the texture id it last bound on units 0-3 (a static it alone reads
 * and writes) and skips a bind when the id matches. Other render paths bind
 * textures without telling it, so a sword -- CM_Baremetal in every sword TXI --
 * kept sampling whatever cube an area mesh had left on unit 2: gold in the
 * Vulkar base, green in the cantina. Any bind made outside that function, and
 * the delete of an id it holds, marks the slot stale so its next bind goes
 * through. main.c finds the static and brackets the function with g_in_efs. */
volatile uint32_t *g_efs_bind_cache = NULL;
int g_in_efs = 0;

/* ---- live texture census ---------------------------------------------------
 * vitaGL's free pools fall from 79 MB vram / 87 MB ram at boot to single-digit
 * vram and 57 MB ram after 49 minutes (log155), and the geometry corruption
 * shows up late in exactly those long sessions. But vram is NOT a one-way
 * drain -- it oscillates (1.3 MB free at t=185, 13.7 at t=547, 0.6 at t=2175,
 * 7.0 at t=2717), so memory is genuinely being recycled and the pool is simply
 * running at its ceiling. The ram pool is the one with a real trend, about
 * 30 MB gone over the session.
 *
 * "The pool is full" and "we are leaking" look identical from a free-bytes
 * counter, and they need opposite fixes. So count what is actually LIVE: bytes
 * of texture we have uploaded and not yet seen deleted. If live bytes track the
 * pool drain, the game is holding more and more texture and the fix is upstream
 * eviction. If live bytes sit flat while the pools keep falling, vitaGL is not
 * reclaiming what we delete and the fix is in the allocator.
 *
 * Keyed by texture id, which is exactly what glDeleteTextures gives back. A
 * level-0 upload replaces the id's contents, so it resets the tally first and
 * the mip levels that follow add onto it. Padded widths are charged at what is
 * really allocated, not what the game asked for. */

static unsigned fmt_bpp(GLenum f) { return (f == GL_RGBA) ? 4u : (f == GL_RGB) ? 3u : 2u; }

static void tex_charge(GLuint t, GLenum target, GLint level, GLsizei w, GLsizei h, unsigned bpp) {
  if (!t || t >= TEXKIND_MAX) { g_tex_untracked++; return; }
  /* A cube uploads six faces at the same id and level; only a 2D base level
   * means "this id now holds a different image". */
  if (target != GL_TEXTURE_2D) level = 1;
  uint32_t add = (uint32_t)((w > 0 ? w : 0)) * (uint32_t)((h > 0 ? h : 0)) * bpp;
  if (level == 0) {                       /* new base image: drop the old tally */
    if (g_tex_bytes[t]) { g_tex_live -= g_tex_bytes[t]; g_tex_down += g_tex_bytes[t]; }
    else                { g_tex_n_live++; }
    g_tex_bytes[t] = 0;
  }
  g_tex_bytes[t] += add;
  g_tex_live     += add;
  g_tex_up       += add;
  if (g_tex_live > g_tex_peak) g_tex_peak = g_tex_live;
}

static void tex_release(GLuint t) {
  if (!t || t >= TEXKIND_MAX || !g_tex_bytes[t]) return;
  g_tex_live -= g_tex_bytes[t];
  g_tex_down += g_tex_bytes[t];
  g_tex_bytes[t] = 0;
  if (g_tex_n_live) g_tex_n_live--;
}
static GLuint   g_cur_cubetex = 0;

static void tex_kind_set(GLuint t, uint8_t k) {
  if (t && t < TEXKIND_MAX) {
    if (g_tex_kind[t] && g_tex_kind[t] != k)
      log_printf("[GL] texture %u changes kind %s -> %s", (unsigned)t,
                 g_tex_kind[t] == TEXKIND_CUBE ? "CUBE" : "2D",
                 k == TEXKIND_CUBE ? "CUBE" : "2D");
    g_tex_kind[t] = k;
  }
}
static uint8_t tex_kind_get(GLuint t) {
  return (t && t < TEXKIND_MAX) ? g_tex_kind[t] : TEXKIND_NONE;
}

static void glDeleteTextures_e(GLsizei n, const GLuint *tex) {
  /* ids are recycled, so any cached binding may now mean a different texture */
  if (tex)
    for (GLsizei i = 0; i < n; i++) {
      if (tex_kind_get(tex[i]) == TEXKIND_CUBE)
        log_printf("[GL] cube texture %u deleted", (unsigned)tex[i]);
      if (tex[i] && tex[i] < TEXKIND_MAX) g_tex_kind[tex[i]] = TEXKIND_NONE;
      for (unsigned u = 0; g_efs_bind_cache && u < 4; u++)
        if (tex[i] && g_efs_bind_cache[u] == tex[i]) g_efs_bind_cache[u] = 0xFFFFFFFFu;
      tex_release(tex[i]);
      for (unsigned u = 0; u < GL_MAX_TEXUNITS; u++)
        if (tex[i] && g_unit2d[u] == tex[i]) g_unit2d[u] = 0;
      if (tex[i] && g_cur_tex == tex[i]) g_cur_tex = 0;
      if (tex[i] < TEXKIND_MAX && g_tex16[tex[i]] != TEX16_NONE) {
        g_tex16[tex[i]] = TEX16_NONE;      /* ids recycle; do not inherit a format */
        if (g_tex16_n) g_tex16_n--;
      }
    }
  memset(g_bound2d, 0, sizeof g_bound2d);
  glDeleteTextures(n, tex);
}
static GLint g_unpack_align = 4;          /* GL_UNPACK_ALIGNMENT, for the queued sub-upload */
static void glPixelStorei_e(GLenum p, GLint v) {
  GLLOG("glPixelStorei(0x%x,%d)", (unsigned)p, v);
  if (p == GL_UNPACK_ALIGNMENT && (v == 1 || v == 2 || v == 4 || v == 8)) g_unpack_align = v;
  Q(glPixelStorei, p, v);
}
static void glGenTextures_e(GLsizei n, GLuint *t) { GLLOG("glGenTextures(%d)", (int)n); glGenTextures(n, t); }
static void glBindTexture_e(GLenum tg, GLuint t) {
  GLLOG("glBindTexture(0x%x,%u)", (unsigned)tg, (unsigned)t);
  g_texbind_win++; g_texbind_frame++;
  if (g_efs_bind_cache && !g_in_efs && g_active_unit < 4)
    g_efs_bind_cache[g_active_unit] = 0xFFFFFFFFu;
  if (tg == GL_TEXTURE_CUBE_MAP) {
    g_cur_cubetex = t;
    if (tex_kind_get(t) == TEXKIND_2D) {          /* THE fault, if it happens */
      static unsigned w1 = 0;
      if (w1 < 16)
        log_printf("[GL] *** MISMATCH: binding CUBE_MAP to id %u whose last upload "
                   "was 2D -- the envmap is sampling a flat texture", (unsigned)t);
      w1++;
    }
  } else if (tg == GL_TEXTURE_2D && tex_kind_get(t) == TEXKIND_CUBE) {
    static unsigned w2 = 0;
    if (w2 < 16)
      log_printf("[GL] *** MISMATCH: binding 2D to id %u whose last upload was a "
                 "CUBE", (unsigned)t);
    w2++;
  }
#if GL_FILTER_REDUNDANT_BINDS
  if (g_active_unit >= GL_MAX_TEXUNITS) {
    /* untracked unit: always forward */
  } else if (tg == GL_TEXTURE_2D) {
    if (g_bound2d[g_active_unit] == t) {
      g_bind_skipped_win++; g_bind_skipped_frame++; g_cur_tex = t; g_unit2d[g_active_unit] = t; return;
    }
    g_bound2d[g_active_unit] = t;
  } else {
    g_bound2d[g_active_unit] = 0;        /* unit may no longer hold that 2D texture */
    g_nontex2d_binds++;
  }
#endif
  if (tg == GL_TEXTURE_2D) {
    g_cur_tex = t;
    if (g_active_unit < GL_MAX_TEXUNITS) g_unit2d[g_active_unit] = t;
  }
  Q(glBindTexture, tg, t);
}
/* Attribute-offset witness (see g_vap_max_off). Only meaningful when a VBO is
 * bound: with no buffer, `pointer` is a real client address and comparing it
 * to 0xFFFF is nonsense. log151 reported maxAttrOff=0x985daa2c -- an address
 * inside libKOTOR -- and counted 2.35M "over 64 KB", which measured nothing. */
static void glVertexAttribPointer_e(GLuint index, GLint size, GLenum type, GLboolean normalized,
                                    GLsizei stride, const void *pointer) {
  if (g_cur_arraybuf) {
    if ((uintptr_t)pointer > g_vap_max_off) g_vap_max_off = (uintptr_t)pointer;
    if ((uintptr_t)pointer > 0xFFFFu) g_vap_over64k++;
  }
  if (index < 32) {
    if (g_cur_arraybuf) s_attr_client &= ~(1u << index);
    else s_attr_client |= 1u << index;
  }
  if (index < GLQ_ATTRS) {
    s_attr[index].size = size; s_attr[index].type = type; s_attr[index].norm = normalized;
    s_attr[index].stride = stride; s_attr[index].ptr = pointer;
  }
  Q(glVertexAttribPointer, index, size, type, normalized, stride, pointer);
}

/* Sampler name->location, so the texture unit glUniform1i_e logs can be tied
 * to a name; u_texture2Sampler is the cube map. */
static GLint glGetUniformLocation_e(GLuint prog, const GLchar *name) {
  GLint l = glGetUniformLocation(prog, name);
  if (name && strstr(name, "Sampler"))
    log_printf("[vtx] uniformLoc prog=%u \"%s\" -> %d", (unsigned)prog, name, (int)l);
  return l;
}

static GLsizei gl_rt_align_w(GLsizei w) { return (w > 0 && (w & 7)) ? ((w + 7) & ~7) : w; }

/* ---- 16-bit texture conversion --------------------------------------------
 * See GL_TEX16_CONVERT in config.h. Halves the texture working set so it fits
 * the Vita's fixed 96 MB of CDRAM instead of thrashing against it.
 *
 * Ordered 4x4 Bayer dithering is not decoration: at four bits a channel a plain
 * truncation posterises every gradient into visible steps, and a sky or a
 * saber glow is nothing but gradient. Dithering trades those steps for noise
 * the eye ignores at this screen size.
 *
 * Which ids were converted is remembered, because glTexSubImage2D goes straight
 * through to vitaGL: a byte-typed sub-upload into a 4444 texture would be read
 * as though it were already 4444, and corrupt it. */

static const uint8_t k_bayer4[16] = { 0, 8, 2,10, 12, 4,14, 6,  3,11, 1, 9, 15, 7,13, 5 };

/* Writes w*h uint16 into dst. src is tightly packed 8-bit RGB(A). */
static void tex16_pack(uint16_t *dst, const unsigned char *src, int w, int h, int kind,
                       unsigned *mean_a_out) {
  uint64_t asum = 0;
  for (int y = 0; y < h; y++) {
    const unsigned char *sp = src + (size_t)y * w * (kind == TEX16_4444 ? 4 : 3);
    uint16_t *d = dst + (size_t)y * w;
    for (int x = 0; x < w; x++) {
      unsigned dth = k_bayer4[((y & 3) << 2) | (x & 3)];
      if (kind == TEX16_4444) {
        unsigned r4 = (sp[0] + dth) >> 4; if (r4 > 15) r4 = 15;
        unsigned g4 = (sp[1] + dth) >> 4; if (g4 > 15) g4 = 15;
        unsigned b4 = (sp[2] + dth) >> 4; if (b4 > 15) b4 = 15;
        unsigned a4 = (sp[3] + dth) >> 4; if (a4 > 15) a4 = 15;
        asum += sp[3];
        d[x] = (uint16_t)((r4 << 12) | (g4 << 8) | (b4 << 4) | a4);
        sp += 4;
      } else {
        unsigned r5 = (sp[0] + (dth >> 1)) >> 3; if (r5 > 31) r5 = 31;
        unsigned g6 = (sp[1] + (dth >> 2)) >> 2; if (g6 > 63) g6 = 63;
        unsigned b5 = (sp[2] + (dth >> 1)) >> 3; if (b5 > 31) b5 = 31;
        d[x] = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
        sp += 3;
      }
    }
  }
  if (mean_a_out)
    *mean_a_out = (kind == TEX16_4444 && w && h)
                    ? (unsigned)(asum / ((uint64_t)w * h)) : 255u;
}

/* The one 2D upload path: convert when we can, charge what was really spent,
 * hand it to vitaGL. Always uploads exactly once. */
int g_gl_tex16 = GL_TEX16_CONVERT;   /* swkotor.ini [Vita Options] TextureBits */

/* Record what a level-0 upload left the bound id holding. Every level-0 path
 * must call this, converted or not: an id re-specified at full precision while
 * still marked 16-bit would have its next glTexSubImage2D packed to 16 bits
 * into a 32-bit texture. */
static void tex16_mark(GLint l, int kind) {
  if (l != 0 || !g_cur_tex || g_cur_tex >= TEXKIND_MAX) return;
  if (g_tex16[g_cur_tex] == TEX16_NONE && kind != TEX16_NONE) g_tex16_n++;
  else if (g_tex16[g_cur_tex] != TEX16_NONE && kind == TEX16_NONE && g_tex16_n) g_tex16_n--;
  g_tex16[g_cur_tex] = (uint8_t)kind;
}

static void tex_upload2d(GLenum tg, GLint l, GLint ifmt, GLsizei w, GLsizei h,
                         GLint b, GLenum f, GLenum ty, const void *px) {
  int kind = !g_gl_tex16  ? TEX16_NONE
           : (f == GL_RGBA) ? TEX16_4444 : (f == GL_RGB) ? TEX16_565 : TEX16_NONE;
  if (px && kind != TEX16_NONE && ty == GL_UNSIGNED_BYTE && w > 0 && h > 0) {
    uint16_t *cv = (uint16_t *)malloc((size_t)w * h * 2);
    if (cv) {
      tex16_pack(cv, (const unsigned char *)px, w, h, kind, NULL);
      GLenum ty16 = (kind == TEX16_4444) ? GL_UNSIGNED_SHORT_4_4_4_4
                                         : GL_UNSIGNED_SHORT_5_6_5;
      tex16_mark(l, kind);
      g_tex16_saved += (uint64_t)w * h * (fmt_bpp(f) - 2u);
      tex_charge(g_cur_tex, tg, l, w, h, 2u);
      glTexImage2D(tg, l, ifmt, w, h, b, f, ty16, cv);
      free(cv);
      return;
    }
  }
  tex16_mark(l, TEX16_NONE);
  tex_charge(g_cur_tex, tg, l, w, h, fmt_bpp(f));
  glTexImage2D(tg, l, ifmt, w, h, b, f, ty, px);
}

/* Issue #11: metal that changes colour after a reload or a trip to another area.
 *
 * vitaGL counts the faces a cube texture has received and allocates its memory
 * on the first one. Only glGenTextures resets that count, and the game never
 * calls it for these: it picks the ids itself and uses them again once deleted.
 * A second cube under the same id then starts at face 7, vitaGL takes its memory
 * as already allocated, finds none, and drops all six faces without an error.
 * The armour goes on sampling the address the old cube had.
 * log-2026-12-21-cubeslot: 12 of 36 cube uploads were lost this way ("faces=7
 * data=0"), and every one held once the count was cleared.
 *
 * So clear it when a cube upload finds no memory. The slot layout is that of the
 * vitaGL commit SETUP.md pins; the data pointer is compared with vitaGL's own
 * getter on the first good upload, and the fix turns itself off if they differ. */
enum { VGL_SLOT_GXM = 12, VGL_SLOT_FACES = 7, VGL_SLOT_DATA = 28 };
static int g_cube_slot_ok = 1;
static uint8_t *cube_slot(void) {
  uint8_t *g = (uint8_t *)vglGetGxmTexture(GL_TEXTURE_CUBE_MAP);
  return g ? g - VGL_SLOT_GXM : NULL;
}
static void cube_upload_begin(GLuint id) {
  static unsigned n;
  uint8_t *t = g_cube_slot_ok ? cube_slot() : NULL;
  if (!t || vglGetTexDataPointer(GL_TEXTURE_CUBE_MAP) || !t[VGL_SLOT_FACES]) return;
  if (n++ < 40)
    log_printf("[GL] cube tex=%u reuses an old id (face count %u, no memory): count cleared",
               (unsigned)id, t[VGL_SLOT_FACES]);
  t[VGL_SLOT_FACES] = 0;
}
static void cube_upload_end(void) {
  static int checked;
  void *d = vglGetTexDataPointer(GL_TEXTURE_CUBE_MAP);
  uint8_t *t = cube_slot();
  if (checked || !d || !t) return;
  checked = 1;
  g_cube_slot_ok = *(void **)(t + VGL_SLOT_DATA) == d;
  if (!g_cube_slot_ok)
    log_printf("[GL] cube slot layout is not the one expected -- another vitaGL build? "
               "Reused cube ids will not be repaired");
}

static void glTexImage2D_body(GLenum tg, GLint l, GLint ifmt, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, const void *px) {
  GLLOG("glTexImage2D(0x%x, l=%d, %dx%d, fmt=0x%x)", (unsigned)tg, l, (int)w, (int)h, (unsigned)f);
  g_texupload_frame++;
  if (w > 0 && h > 0) g_texupload_bytes_frame += (uint64_t)w * h * fmt_bpp(f);
  if (f == GL_LUMINANCE && ty == GL_UNSIGNED_BYTE && w > 0 && h > 0)
    bink_patch_note_texture_upload((unsigned)w, (unsigned)h);
  // The environment map is a real cube: kotor.vert declares u_texture2Sampler as
  // GL_SAMPLER_CUBE and the shiny-armour material is the USE_CUBEMAP variant.
  // Nothing in any log so far shows a single cube face being uploaded, so before
  // theorising about why armour renders flat white, record whether the faces
  // arrive at all -- and how many of the six.
  if (tg >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && tg <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) {
    static unsigned nc = 0, faces = 0;
    tex_kind_set(g_cur_cubetex, TEXKIND_CUBE);
    faces |= 1u << (tg - GL_TEXTURE_CUBE_MAP_POSITIVE_X);
    /* Only level 0 past the first cap: log151 spent all 48 lines on ONE cube's
     * mip chain and went blind afterwards, so a re-upload after an area change
     * -- the thing actually in question -- could not have been seen. */
    /* Areas bring their own small RGBA cubes (64x64, 32x32) on top of chrome1,
     * and the Sith soldier's armour turns neon green in some areas (log213).
     * The average colour of each face says whether that green is IN a cube or
     * comes from how it is sampled; face 0's mip chain says whether the cube is
     * complete. */
    unsigned face = (unsigned)(tg - GL_TEXTURE_CUBE_MAP_POSITIVE_X);
    if (nc < 48 || ((l == 0 || face == 0) && nc < 4096)) {
      char avg[48] = "";
      int ch = (f == GL_RGBA) ? 4 : (f == GL_RGB) ? 3 : 0;
      if (l == 0 && px && ch && ty == GL_UNSIGNED_BYTE && w > 0 && h > 0) {
        const unsigned char *q = (const unsigned char *)px;
        unsigned long long sum[4] = { 0, 0, 0, 0 };
        unsigned n = (unsigned)w * (unsigned)h;
        for (unsigned i = 0; i < n; i++, q += ch)
          for (int c = 0; c < ch; c++) sum[c] += q[c];
        snprintf(avg, sizeof(avg), " avg=(%u,%u,%u,%u)", (unsigned)(sum[0] / n),
                 (unsigned)(sum[1] / n), (unsigned)(sum[2] / n),
                 ch == 4 ? (unsigned)(sum[3] / n) : 255u);
      }
      log_printf("[GL] cube face %u: tex=%u l=%d %dx%d ifmt=0x%x fmt=0x%x type=0x%x data=%s%s "
                 "(faces seen 0x%02x)",
                 face, (unsigned)g_cur_cubetex, l, (int)w, (int)h, (unsigned)ifmt,
                 (unsigned)f, (unsigned)ty, px ? "yes" : "NULL", avg, faces);
    }
    nc++;
#if GL_NORMCUBE_SUBSTITUTE
    /* A normalization cube stores each texel's direction as colour: on +X (face
     * 0) red is 200-255 while green and blue range ~55-200; on -X (face 1) red
     * is 0-55. Sample 64 texels of each rather than trust an average. */
    if (l == 0 && face <= 1 && px && f == GL_RGB && ty == GL_UNSIGNED_BYTE &&
        w >= 16 && h >= 16 && g_cur_cubetex && g_cur_cubetex < TEXKIND_MAX) {
      const unsigned char *q = (const unsigned char *)px;
      unsigned hits = 0, n = (unsigned)w * (unsigned)h;
      for (unsigned k = 0; k < 64; k++) {
        const unsigned char *t3 = q + (size_t)((k * 2654435761u) % n) * 3;
        int r_ok = face == 0 ? t3[0] >= 180 : t3[0] <= 75;
        if (r_ok && t3[1] >= 40 && t3[1] <= 215 && t3[2] >= 40 && t3[2] <= 215) hits++;
      }
      if (face == 0)
        g_normcube_pending = (hits >= 60) ? g_cur_cubetex : 0;
      else if (g_normcube_pending == g_cur_cubetex && hits < 60)
        g_normcube_pending = 0;            /* reddish +X, but -X is not cyan */
      else if (g_normcube_pending == g_cur_cubetex)
        log_printf("[GL] cube tex=%u is a normalization cube -- "
                   "will not be used as a reflection", (unsigned)g_cur_cubetex);
    }
    /* Arm it only once its last face is in: a substitution while the faces are
     * still arriving would send them into the reflection cube instead. vitaGL
     * ignores cube mip levels above 0, so later levels do not matter. */
    int overwrite = 0;
    if (l == 0 && face == 5 && g_normcube_pending && g_cur_cubetex == g_normcube_pending) {
      g_normcube_pending = 0;
      overwrite = 1;
    }
#endif
    tex_charge(g_cur_cubetex, tg, l, w, h, fmt_bpp(f));   /* cubes bind their own id */
    if (l == 0) cube_upload_begin(g_cur_cubetex);
    glTexImage2D(tg, l, ifmt, w, h, b, f, ty, px);
    if (l == 0) cube_upload_end();
#if GL_NORMCUBE_SUBSTITUTE
    /* The bind-time swap never fired on hardware (log 2026-10-25: 18 detections,
     * 0 swaps) -- the game binds the cube once, before its faces are in, and
     * never again, so the unit keeps the normalization cube. kotor.frag never
     * reads one for bump mapping (that path is commented out), so its contents
     * are only ever seen as a reflection: replace them outright with a plain
     * silver cube. vitaGL only uses level 0 of a cube. */
    if (overwrite) {
      unsigned char *grey = malloc((size_t)w * h * 3);
      if (grey) {
        for (size_t i = 0; i < (size_t)w * h; i++) {
          grey[i * 3 + 0] = 120; grey[i * 3 + 1] = 124; grey[i * 3 + 2] = 132;
        }
        for (GLenum fc = GL_TEXTURE_CUBE_MAP_POSITIVE_X; fc <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z; fc++)
          glTexImage2D(fc, 0, ifmt, w, h, b, GL_RGB, GL_UNSIGNED_BYTE, grey);
        free(grey);
        log_printf("[GL] cube tex=%u: normalization cube overwritten with silver",
                   (unsigned)g_cur_cubetex);
      }
    }
#endif
    return;                        // none of the 2D heuristics below apply
  }
  if (tg != GL_TEXTURE_2D) { tex_charge(g_cur_tex, tg, l, w, h, fmt_bpp(f));
                             glTexImage2D(tg, l, ifmt, w, h, b, f, ty, px); return; }
  if (l == 0) tex_kind_set(g_cur_tex, TEXKIND_2D);
  // NPOT WIDTH SHEAR TEST (log73). Backgrounds render progressively skewed while
  // every character/GUI surface is clean, and the split falls exactly on width
  // alignment -- tallying every upload in the log:
  //     w%8==0 : 8,16,32,64,128,256,512,1024 (12 sizes)  -- all render correctly
  //     w%8==7 : 847x480, 423x240  -- precisely the sheared backgrounds
  //     w%8==4 : 756x106, 4x4
  // vitaGL lays texture data out at VGL_ALIGN(w,8) stride (gpu_alloc_texture in
  // gpu_utils.c copies row-by-row into aligned_w*bpp) but then hands GXM the
  // UNALIGNED w via vglInitLinearTexture. If GXM does not re-align internally,
  // each row is read one-to-seven pixels early and the error accumulates down the
  // image -- which is exactly the diagonal banding on screen.
  // Rather than patch vitaGL blind, prove it here: for an odd width, upload a
  // padded copy whose width IS 8-aligned, replicating the last column into the
  // pad so edge sampling stays sane. If the shear disappears, the alignment
  // theory is right and the real fix belongs in vitaGL (strided texture init).
  // Cost is one staging buffer per NPOT upload; these are a handful of
  // backgrounds, not a per-frame path.
  int bpp = (f == GL_RGBA) ? 4 : (f == GL_RGB) ? 3 : 0;
  /* The pad makes the texture WIDER than the game asked for, and the game still
   * samples u across [0,1] -- so whatever sits in the pad columns is drawn as
   * part of the picture. Replicating the last column was fine for the 860x478
   * background this was written for (0.5% of one edge column) and ruinous for
   * everything small: log155 pads 2x2 -> 8x2 and 4x4 -> 8x4, where the real
   * image ends up squeezed into the left quarter and the remaining
   * three quarters are one flat colour. A soft gradient becomes a hard-edged
   * rectangle, which is exactly what the minimap frame and the fog panel on the
   * character and new-game screens look like.
   *
   * Resample the row onto the padded width instead of extending it. u in [0,1]
   * then spans the whole picture again at any size, subrect texcoords keep
   * pointing at the same texels, and vitaGL still gets the 8-aligned width its
   * stride assumes. The only cost is a horizontal resample of at most seven
   * columns' worth of ratio -- 0.5% on the background, exact-in-effect on the
   * tiny gradients, and no hard edge anywhere.
   *
   * Kept separate from the RENDER TARGET padding below, which is the actual fix
   * for the diagonal background shear and is not gated by this flag. */
#if GL_NPOT_WIDTH_PAD
  if (px && bpp && l == 0 && w > 0 && h > 0 && (w & 7)) {
    int aw = (w + 7) & ~7;
    unsigned char *pad = (unsigned char *)malloc((size_t)aw * h * bpp);
    if (pad) {
      const unsigned char *src = (const unsigned char *)px;
      /* 16.16 fixed point, sampling at column centres so the edges stay put. */
      const int step = (int)(((int64_t)w << 16) / aw);
      for (int y = 0; y < h; y++) {
        unsigned char *drow = pad + (size_t)y * aw * bpp;
        const unsigned char *srow = src + (size_t)y * w * bpp;
        int pos = step / 2 - 32768;
        for (int x = 0; x < aw; x++, pos += step) {
          int p  = pos < 0 ? 0 : pos;
          int x0 = p >> 16, fr = p & 0xFFFF;
          if (x0 >= w - 1) { x0 = w - 1; fr = 0; }
          int x1 = (x0 + 1 < w) ? x0 + 1 : x0;
          const unsigned char *a = srow + (size_t)x0 * bpp;
          const unsigned char *c = srow + (size_t)x1 * bpp;
          unsigned char *d = drow + (size_t)x * bpp;
          for (int k = 0; k < bpp; k++)
            d[k] = (unsigned char)((a[k] * (65536 - fr) + c[k] * fr) >> 16);
        }
      }
      tex_upload2d(tg, l, ifmt, aw, h, b, f, ty, pad);
      free(pad);
      return;
    }
  }
#endif
  // Storage-only allocation (data == NULL) is the FBO colour attachment; pad its
  // width to match the renderbuffer above so the two stay dimension-consistent.
  if (!px && l == 0) {
    GLsizei aw = gl_rt_align_w(w);
    if (aw != w)
      log_printf("[GL] RT pad: color tex %dx%d -> %dx%d", (int)w, (int)h, (int)aw, (int)h);
    tex16_mark(l, TEX16_NONE);
    tex_charge(g_cur_tex, tg, l, aw, h, fmt_bpp(f));
    glTexImage2D(tg, l, ifmt, aw, h, b, f, ty, px);
    return;
  }
  tex_upload2d(tg, l, ifmt, w, h, b, f, ty, px);
}
/* log-2026-10-31-overlap2: the game sub-uploads one texture every frame, and as
 * an RPC each one waited for the render thread to drain the whole frame queued
 * before it: 0.3 ms a frame when calm, 3 ms when the render thread was behind.
 * It is queued now. The header (the eight scalar arguments) and the pixels go
 * into one block that the ring copies; the render thread uploads from the copy. */
static void texsub_run(const uint32_t *b) {
  glTexSubImage2D((GLenum)b[0], (GLint)b[1], (GLint)b[2], (GLint)b[3], (GLsizei)b[4],
                  (GLsizei)b[5], (GLenum)b[6], (GLenum)b[7], (const void *)(b + 8));
}
/* Bytes GL reads for a w x h upload in this format/type, rows padded to the
 * unpack alignment except the last; 0 if the pair is one we do not size. */
static uint32_t texsub_bytes(GLsizei w, GLsizei h, GLenum f, GLenum ty, GLint align) {
  unsigned bpp;
  if (ty == GL_UNSIGNED_BYTE)
    bpp = f == GL_RGBA ? 4u : f == GL_RGB ? 3u : f == GL_LUMINANCE_ALPHA ? 2u :
          (f == GL_LUMINANCE || f == GL_ALPHA) ? 1u : 0u;
  else if (ty == GL_UNSIGNED_SHORT_4_4_4_4 || ty == GL_UNSIGNED_SHORT_5_5_5_1 ||
           ty == GL_UNSIGNED_SHORT_5_6_5)
    bpp = 2u;
  else
    bpp = 0u;
  if (!bpp || w <= 0 || h <= 0) return 0;
  uint32_t row = (uint32_t)w * bpp;
  uint32_t stride = (row + (uint32_t)align - 1u) & ~((uint32_t)align - 1u);
  return stride * (uint32_t)(h - 1) + row;
}
static uint32_t *g_texsub_buf;
static uint32_t g_texsub_cap;
/* A header-plus-pixels block of `bytes` pixel bytes, reused across calls (game
 * thread only); NULL if it cannot grow. */
static uint32_t *texsub_block(uint32_t bytes) {
  uint32_t need = 32u + bytes;
  if (need > g_texsub_cap) {
    uint32_t cap = need + (need >> 2);
    uint32_t *nb = (uint32_t *)realloc(g_texsub_buf, cap);
    if (!nb) return NULL;
    g_texsub_buf = nb;
    g_texsub_cap = cap;
  }
  return g_texsub_buf;
}
static void texsub_queue(GLenum tg, GLint l, GLint xo, GLint yo, GLsizei w, GLsizei h,
                         GLenum f, GLenum ty, uint32_t *blk, uint32_t bytes) {
  blk[0] = tg; blk[1] = (uint32_t)l; blk[2] = (uint32_t)xo; blk[3] = (uint32_t)yo;
  blk[4] = (uint32_t)w; blk[5] = (uint32_t)h; blk[6] = f; blk[7] = ty;
  QC(texsub_run, 0, 32u + bytes, blk);
}

/* Must convert exactly as the base upload did, or vitaGL reads byte data as
 * 16-bit and the texture turns to noise. */
static void glTexSubImage2D_body(GLenum tg, GLint l, GLint xo, GLint yo, GLsizei w, GLsizei h,
                                 GLenum f, GLenum ty, const void *px) {
  GLLOG("glTexSubImage2D(0x%x, l=%d, %dx%d)", (unsigned)tg, l, (int)w, (int)h);
  g_texupload_frame++;
  if (w > 0 && h > 0) g_texupload_bytes_frame += (uint64_t)w * h * fmt_bpp(f);
#if GL_TEX16_CONVERT
  uint8_t kind = (g_cur_tex && g_cur_tex < TEXKIND_MAX) ? g_tex16[g_cur_tex] : TEX16_NONE;
  if (px && kind != TEX16_NONE && ty == GL_UNSIGNED_BYTE && w > 0 && h > 0 &&
      ((kind == TEX16_4444 && f == GL_RGBA) || (kind == TEX16_565 && f == GL_RGB))) {
    uint32_t bytes = (uint32_t)w * (uint32_t)h * 2u;
    uint32_t *blk = texsub_block(bytes);
    if (blk) {
      /* A sub-upload covers part of the image, so its mean says nothing about
       * the whole texture -- take the conversion, discard the statistic. */
      tex16_pack((uint16_t *)(blk + 8), (const unsigned char *)px, w, h, kind, NULL);
      texsub_queue(tg, l, xo, yo, w, h, f,
                   (kind == TEX16_4444) ? GL_UNSIGNED_SHORT_4_4_4_4 : GL_UNSIGNED_SHORT_5_6_5,
                   blk, bytes);
      return;
    }
  }
#endif
  uint32_t bytes = px ? texsub_bytes(w, h, f, ty, g_unpack_align) : 0u;
  uint32_t *blk = bytes ? texsub_block(bytes) : NULL;
  if (blk) {
    memcpy(blk + 8, px, bytes);
    texsub_queue(tg, l, xo, yo, w, h, f, ty, blk, bytes);
    return;
  }
  /* unsized format or no memory: run it in order on the render thread */
  const uint32_t a[9] = { tg, (uint32_t)l, (uint32_t)xo, (uint32_t)yo, (uint32_t)w,
                          (uint32_t)h, f, ty, (uint32_t)(uintptr_t)px };
#if GL_THREAD
  glq_rpc((const void *)glTexSubImage2D, a);
#else
  glTexSubImage2D(tg, l, xo, yo, w, h, f, ty, px);
  (void)a;
#endif
}
/* log238: menu hitches re-create dozens of textures; time every upload path,
 * ours and vitaGL's together, for the hitch blame line. */
#define TEX_TIMED(call) do { uint64_t t0_ = sceKernelGetProcessTimeWide(); call; \
    g_prof_tex_frame_us += sceKernelGetProcessTimeWide() - t0_; g_prof_tex_frame_n++; } while (0)
static void glTexImage2D_e(GLenum tg, GLint l, GLint ifmt, GLsizei w, GLsizei h, GLint b,
                           GLenum f, GLenum ty, const void *px) {
  TEX_TIMED(glTexImage2D_body(tg, l, ifmt, w, h, b, f, ty, px));
}
static void glTexSubImage2D_e(GLenum tg, GLint l, GLint xo, GLint yo, GLsizei w, GLsizei h,
                              GLenum f, GLenum ty, const void *px) {
  TEX_TIMED(glTexSubImage2D_body(tg, l, xo, yo, w, h, f, ty, px));
}
static void glCompressedTexImage2D_e(GLenum tg, GLint l, GLenum ifmt, GLsizei w, GLsizei h,
                                     GLint b, GLsizei sz, const void *px) {
  if (tg == GL_TEXTURE_2D) tex16_mark(l, TEX16_NONE);
  TEX_TIMED(glCompressedTexImage2D(tg, l, ifmt, w, h, b, sz, px));
}
static void glGenerateMipmap_e(GLenum tg) {
  TEX_TIMED(glGenerateMipmap(tg));
}
static void glTexParameteri_e(GLenum tg, GLenum p, GLint v) {
  GLLOG("glTexParameteri(0x%x,0x%x,%d)", (unsigned)tg, (unsigned)p, v);
  /* A mipmapping min filter on a cube with only level 0 uploaded is incomplete,
   * and what an incomplete cube samples is undefined. */
  static unsigned ncp = 0;
  if (tg == GL_TEXTURE_CUBE_MAP && p == GL_TEXTURE_MIN_FILTER && ncp < 200) {
    ncp++;
    log_printf("[GL] cube tex=%u min filter 0x%x", (unsigned)g_cur_cubetex, (unsigned)v);
  }
  Q(glTexParameteri, tg, p, v);
}
static void glGenFramebuffers_e(GLsizei n, GLuint *f) { GLLOG("glGenFramebuffers(%d)", (int)n); glGenFramebuffers(n, f); }
static void glBindFramebuffer_e(GLenum tg, GLuint f) {
  GLLOG("glBindFramebuffer(0x%x,%u)", (unsigned)tg, (unsigned)f);
  if (tg == GL_FRAMEBUFFER || tg == GL_DRAW_FRAMEBUFFER) s_fb = (GLint)f;
  Q(glBindFramebuffer, tg, f);
}
static void glGenRenderbuffers_e(GLsizei n, GLuint *r) { GLLOG("glGenRenderbuffers(%d)", (int)n); glGenRenderbuffers(n, r); }
static void glBindRenderbuffer_e(GLenum tg, GLuint r) { GLLOG("glBindRenderbuffer(0x%x,%u)", (unsigned)tg, (unsigned)r); Q(glBindRenderbuffer, tg, r); }
// The scrambled chargen/menu backgrounds are RENDER TARGETS, not uploads: every
// `glTexImage2D(847x480, data=NULL)` is immediately followed by a matching
// glRenderbufferStorage for the depth attachment, i.e. the game renders its 3D
// scene off-screen and composites the result. Those sizes are 847x480 and
// 423x240 -- both width%8 == 7 -- while every surface that draws CORRECTLY is
// power-of-two. vitaGL allocates texture memory at VGL_ALIGN(w,8) stride, so a
// 847-wide target is backed by an 848-wide surface; if the render/sample paths
// disagree about which width is authoritative, every row slips by up to 7 pixels
// and the error accumulates down the image -- exactly the diagonal shear on screen.
// Round render-target dimensions up to a multiple of 8 so allocation, rendering
// and sampling all agree. Colour texture and depth renderbuffer must be padded
// TOGETHER or the FBO becomes dimension-incomplete. The game keeps its own
// viewport (847 wide) inside the slightly larger surface, so the only cost is
// ~0.1% of UV scale -- invisible next to the shear it replaces.

static void glRenderbufferStorage_e(GLenum tg, GLenum ifmt, GLsizei w, GLsizei h) {
  GLsizei aw = gl_rt_align_w(w);
  GLLOG("glRenderbufferStorage(0x%x,0x%x,%dx%d)", (unsigned)tg, (unsigned)ifmt, (int)w, (int)h);
  if (aw != w)
    log_printf("[GL] RT pad: renderbuffer %dx%d -> %dx%d", (int)w, (int)h, (int)aw, (int)h);
  glRenderbufferStorage(tg, ifmt, aw, h);
}
static void glFramebufferRenderbuffer_e(GLenum tg, GLenum at, GLenum rt, GLuint r) { GLLOG("glFramebufferRenderbuffer(at=0x%x)", (unsigned)at); glFramebufferRenderbuffer(tg, at, rt, r); }
static void glFramebufferTexture2D_e(GLenum tg, GLenum at, GLenum tt, GLuint t, GLint l) { GLLOG("glFramebufferTexture2D(at=0x%x,tex=%u)", (unsigned)at, (unsigned)t); glFramebufferTexture2D(tg, at, tt, t, l); }
static GLenum glCheckFramebufferStatus_e(GLenum tg) { GLLOG("glCheckFramebufferStatus(0x%x) ...", (unsigned)tg); GLenum s = glCheckFramebufferStatus(tg); log_printf("[GL]  -> status 0x%x", (unsigned)s); return s; }
static void glGenBuffers_e(GLsizei n, GLuint *b) { GLLOG("glGenBuffers(%d)", (int)n); glGenBuffers(n, b); }
static void glBindBuffer_e(GLenum tg, GLuint b) {
  GLLOG("glBindBuffer(0x%x,%u)", (unsigned)tg, (unsigned)b);
  if (tg == GL_ARRAY_BUFFER) g_cur_arraybuf = b;
  else if (tg == GL_ELEMENT_ARRAY_BUFFER) s_elembuf = (GLint)b;
  Q(glBindBuffer, tg, b);
}
/* GL resets a binding to 0 when the bound buffer is deleted. vitaGL 38d2f97
 * frees the buffer and keeps the binding (vertex_array_unit,
 * cur_vao->index_array_unit), so a later draw with client indices reads them
 * at freed->ptr + the pointer: VitaKotor2 crashed on exactly that loading an
 * area (their a0c5803). Unbind first, as GL would. This is not a native entry,
 * so with the render thread on it runs there through an RPC and the shadow is
 * reseeded from vitaGL afterwards; vitaGL's own answer is the binding here. */
static unsigned g_glbuf_unbinds = 0;
static void glDeleteBuffers_e(GLsizei n, const GLuint *buffers) {
  if (buffers && n > 0) {
    GLint ab = 0, eb = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &eb);
    int unbind_array = 0, unbind_elem = 0;
    for (GLsizei i = 0; i < n; i++) {
      if (!buffers[i]) continue;
      if ((GLuint)ab == buffers[i]) unbind_array = 1;
      if ((GLuint)eb == buffers[i]) unbind_elem = 1;
    }
    if (unbind_array) { glBindBuffer(GL_ARRAY_BUFFER, 0); g_cur_arraybuf = 0; }
    if (unbind_elem) { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0); s_elembuf = 0; }
    if ((unbind_array || unbind_elem) && (++g_glbuf_unbinds <= 4 || g_glbuf_unbinds % 256 == 0))
      log_printf("[glbuf] buffer deleted while bound (%s%s%s): unbound first (%u so far)",
                 unbind_array ? "vertex" : "", unbind_array && unbind_elem ? ", " : "",
                 unbind_elem ? "index" : "", g_glbuf_unbinds);
  }
  glDeleteBuffers(n, buffers);
}
static void glBufferData_e(GLenum tg, GLsizeiptr sz, const void *d, GLenum u) {
  GLLOG("glBufferData(0x%x, %d bytes)", (unsigned)tg, (int)sz);
  g_bufdata_win++; g_bufdata_frame++;
  if (sz > 0) g_bufdata_bytes_frame += (uint64_t)sz;
  if (tg == GL_ELEMENT_ARRAY_BUFFER) idxmax_note((GLuint)s_elembuf, d, sz > 0 ? sz : 0, 1);
  QC(glBufferData, 2, sz > 0 ? sz : 0, tg, sz, d, u);
}
static GLuint glCreateProgram_e(void) { GLLOG("glCreateProgram()"); GLuint p = glCreateProgram(); log_printf("[GL]  -> program %u", (unsigned)p); return p; }
/* Redundant program-switch filter.
 *
 * The Undercity issues ~480 draws and ~43 glUseProgram calls a frame at 5-8 fps,
 * against 140 draws at 30-40 fps in the streets above, and there are only ten
 * programs in the whole session -- so most of those switches re-select the
 * program that is already current.
 *
 * That is not free here the way it is on desktop GL. vitaGL's glUseProgram does
 * no GXM work at all; it sets cur_program and then marks EVERY uniform dirty
 * (dirty_vert_unifs = 0xFFFF, dirty_frag_unifs = 0xFFFFFFFF, custom_shaders.c
 * ~2462). The next draw therefore re-uploads the program's entire uniform set,
 * u_boneMatrices[51] and u_lightData[15] included, for a call that changed
 * nothing.
 *
 * Skipping it is safe, and checked against vitaGL rather than assumed:
 *   - uniforms are per-program state and persist across a re-select, so not
 *     re-marking them dirty cannot lose a value;
 *   - glUniform* flags its own slot via flag_dirty_vert_unif, so writes are
 *     still tracked while the filter is active;
 *   - gxm.c ~796 re-dirties everything at each frame end regardless ("just to be
 *     safe"), so the per-frame invalidation never depended on this call.
 * The shadow is dropped whenever a program is linked or deleted, since either
 * can change what an id means.
 * Set GL_FILTER_REDUNDANT_PROGS to 0 in config.h to rule this out. */

static void glUseProgram_e(GLuint p) {
  GLLOG("glUseProgram(%u)", (unsigned)p);
  g_prog_win++; g_prog_frame++;
  s_prog = (GLint)p;
#if GL_FILTER_REDUNDANT_PROGS
  if (p && p == g_cur_prog) { g_prog_skipped_win++; g_prog_skipped_frame++; return; }
  g_cur_prog = p;
#endif
  Q(glUseProgram, p);
}
static void glDeleteProgram_e(GLuint p) {
  g_cur_prog = 0;
  glDeleteProgram(p);
}
static void glScissor_e(GLint x, GLint y, GLsizei w, GLsizei h) {
  GLLOG("glScissor(%d,%d,%d,%d)", x, y, (int)w, (int)h);
  s_scissor_box[0] = x; s_scissor_box[1] = y; s_scissor_box[2] = w; s_scissor_box[3] = h;
  Q(glScissor, x, y, w, h);
}

/* For main.c's AurGUI viewport hooks, which save and restore the scissor
 * around each GUI viewport: through the shadow and the queue, never straight
 * into vitaGL from the game thread. */
void gl_patch_scissor_save(int *enabled, int box[4]) {
  *enabled = glIsEnabled_q(GL_SCISSOR_TEST);
  glGetIntegerv_t(GL_SCISSOR_BOX, box);
}
void gl_patch_scissor_restore(int enabled, const int box[4]) {
  glScissor_e(box[0], box[1], box[2], box[3]);
  if (enabled) glEnable_e(GL_SCISSOR_TEST);
  else         glDisable_e(GL_SCISSOR_TEST);
}
static void glClearStencil_e(GLint s) { GLLOG("glClearStencil(%d)", s); Q(glClearStencil, s); }
static GLenum glGetError_e(void) { GLenum e = glGetError(); GLLOG("glGetError() -> 0x%x", (unsigned)e); return e; }
static void glHint_e(GLenum t, GLenum m) { GLLOG("glHint(0x%x,0x%x)", (unsigned)t, (unsigned)m); Q(glHint, t, m); }
static void glFrontFace_e(GLenum m) { GLLOG("glFrontFace(0x%x)", (unsigned)m); Q(glFrontFace, m); }
static void glCullFace_e(GLenum m) { GLLOG("glCullFace(0x%x)", (unsigned)m); Q(glCullFace, m); }
static void glDepthFunc_e(GLenum f) { GLLOG("glDepthFunc(0x%x)", (unsigned)f); Q(glDepthFunc, f); }
static void glColorMask_e(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
  GLLOG("glColorMask(%d%d%d%d)", r, g, b, a);
#if GL_FILTER_REDUNDANT_STATE
  int m = (r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0);
  if (m == s_color_mask) { g_state_skipped_win++; return; }
  s_color_mask = m;
#endif
  Q(glColorMask, r, g, b, a);
}
static void glBlendFunc_e(GLenum s, GLenum d) {
  GLLOG("glBlendFunc(0x%x,0x%x)", (unsigned)s, (unsigned)d);
  s_blend_src = s; s_blend_dst = d;
  Q(glBlendFunc, s, d);
}
static void glDepthMask_e(GLboolean f) {
  GLLOG("glDepthMask(%d)", f);
#if GL_FILTER_REDUNDANT_STATE
  if ((f ? 1 : 0) == s_depth_mask) { g_state_skipped_win++; return; }
  s_depth_mask = f ? 1 : 0;
#endif
  Q(glDepthMask, f);
}

static const so_default_dynlib gl_dynlib[] = {
  /* (2) float-by-value shims */
  { "glClearColor",                      (uintptr_t)&glClearColor_q },
  { "glClearDepthf",                     (uintptr_t)&glClearDepthf_q },
  { "glDepthRangef",                     (uintptr_t)&glDepthRangef_q },
  { "glLineWidth",                       (uintptr_t)&glLineWidth_q },
  { "glPolygonOffset",                   (uintptr_t)&glPolygonOffset_q },
  { "glTexParameterf",                   (uintptr_t)&glTexParameterf_q },
  { "glUniform1f",                       (uintptr_t)&glUniform1f_q },
  { "glUniform2f",                       (uintptr_t)&glUniform2f_q },
  { "glUniform3f",                       (uintptr_t)&glUniform3f_q },
  { "glUniform4f",                       (uintptr_t)&glUniform4f_q },
  { "glVertexAttrib1f",                  (uintptr_t)&glVertexAttrib1f_q },
  { "glVertexAttrib2f",                  (uintptr_t)&glVertexAttrib2f_q },
  { "glVertexAttrib3f",                  (uintptr_t)&glVertexAttrib3f_q },
  { "glVertexAttrib4f",                  (uintptr_t)&glVertexAttrib4f_q },
  /* (3) gap stubs (not in vitaGL) */
  { "glBlendColor",                      (uintptr_t)&glBlendColor_g },
  { "glCompressedTexSubImage2D",         (uintptr_t)&glCompressedTexSubImage2D_g },
  { "glDetachShader",                    (uintptr_t)&glDetachShader_g },
  { "glGetRenderbufferParameteriv",      (uintptr_t)&glGetRenderbufferParameteriv_g },
  { "glGetShaderPrecisionFormat",        (uintptr_t)&glGetShaderPrecisionFormat_g },
  { "glGetTexParameterfv",               (uintptr_t)&glGetTexParameterfv_g },
  { "glGetTexParameteriv",               (uintptr_t)&glGetTexParameteriv_g },
  { "glGetUniformfv",                    (uintptr_t)&glGetUniformfv_g },
  { "glGetUniformiv",                    (uintptr_t)&glGetUniformiv_g },
  { "glIsBuffer",                        (uintptr_t)&glIsBuffer_g },
  { "glIsShader",                        (uintptr_t)&glIsShader_g },
  { "glSampleCoverage",                  (uintptr_t)&glSampleCoverage_g },
  { "glTexParameterfv",                  (uintptr_t)&glTexParameterfv_g },
  { "glValidateProgram",                 (uintptr_t)&glValidateProgram_g },
  /* (1t) traced lifecycle wrappers */
  { "glGetString",                       (uintptr_t)&glGetString_t },
  { "glCreateShader",                    (uintptr_t)&glCreateShader_t },
  { "glShaderSource",                    (uintptr_t)&glShaderSource_t },
  { "glCompileShader",                   (uintptr_t)&glCompileShader_t },
  { "glLinkProgram",                     (uintptr_t)&glLinkProgram_t },
  { "glViewport",                        (uintptr_t)&glViewport_t },
  { "glClear",                           (uintptr_t)&glClear_t },
  { "glDrawArrays",                      (uintptr_t)&glDrawArrays_t },
  { "glDrawElements",                    (uintptr_t)&glDrawElements_t },
  { "glGetIntegerv",                     (uintptr_t)&glGetIntegerv_t },
  { "glGetBooleanv",                     (uintptr_t)&glGetBooleanv_t },
  { "glGetFloatv",                       (uintptr_t)&glGetFloatv_t },
  /* (1e) entry-traced setup calls */
  { "glEnable",                          (uintptr_t)&glEnable_e },
  { "glDisable",                         (uintptr_t)&glDisable_e },
  { "glActiveTexture",                   (uintptr_t)&glActiveTexture_e },
  { "glPixelStorei",                     (uintptr_t)&glPixelStorei_e },
  { "glGenTextures",                     (uintptr_t)&glGenTextures_e },
  { "glBindTexture",                     (uintptr_t)&glBindTexture_e },
  { "glTexImage2D",                      (uintptr_t)&glTexImage2D_e },
  { "glTexParameteri",                   (uintptr_t)&glTexParameteri_e },
  { "glGenFramebuffers",                 (uintptr_t)&glGenFramebuffers_e },
  { "glBindFramebuffer",                 (uintptr_t)&glBindFramebuffer_e },
  { "glGenRenderbuffers",                (uintptr_t)&glGenRenderbuffers_e },
  { "glBindRenderbuffer",                (uintptr_t)&glBindRenderbuffer_e },
  { "glRenderbufferStorage",             (uintptr_t)&glRenderbufferStorage_e },
  { "glFramebufferRenderbuffer",         (uintptr_t)&glFramebufferRenderbuffer_e },
  { "glFramebufferTexture2D",            (uintptr_t)&glFramebufferTexture2D_e },
  { "glCheckFramebufferStatus",          (uintptr_t)&glCheckFramebufferStatus_e },
  { "glGenBuffers",                      (uintptr_t)&glGenBuffers_e },
  { "glBindBuffer",                      (uintptr_t)&glBindBuffer_e },
  { "glBufferData",                      (uintptr_t)&glBufferData_e },
  { "glCreateProgram",                   (uintptr_t)&glCreateProgram_e },
  { "glUseProgram",                      (uintptr_t)&glUseProgram_e },
  { "glScissor",                         (uintptr_t)&glScissor_e },
  { "glClearStencil",                    (uintptr_t)&glClearStencil_e },
  { "glGetError",                        (uintptr_t)&glGetError_e },
  { "glHint",                            (uintptr_t)&glHint_e },
  { "glFrontFace",                       (uintptr_t)&glFrontFace_e },
  { "glCullFace",                        (uintptr_t)&glCullFace_e },
  { "glDepthFunc",                       (uintptr_t)&glDepthFunc_e },
  { "glColorMask",                       (uintptr_t)&glColorMask_e },
  { "glBlendFunc",                       (uintptr_t)&glBlendFunc_e },
  { "glDepthMask",                       (uintptr_t)&glDepthMask_e },
  /* (1) direct maps to vitaGL */
  { "glAttachShader",                    (uintptr_t)&glAttachShader },
  { "glBindAttribLocation",              (uintptr_t)&glBindAttribLocation },
  { "glBlendEquation",                   (uintptr_t)&glBlendEquation_q },
  { "glBlendEquationSeparate",           (uintptr_t)&glBlendEquationSeparate_q },
  { "glBlendFuncSeparate",               (uintptr_t)&glBlendFuncSeparate_q },
  { "glBufferSubData",                   (uintptr_t)&glBufferSubData_q },
  // GLES OES buffer-mapping ext: identical signatures to vitaGL's core maps.
  { "glMapBufferOES",                    (uintptr_t)&glMapBuffer },
  { "glUnmapBufferOES",                  (uintptr_t)&glUnmapBuffer },
  { "glCompressedTexImage2D",            (uintptr_t)&glCompressedTexImage2D_e },
  { "glCopyTexImage2D",                  (uintptr_t)&glCopyTexImage2D },
  { "glCopyTexSubImage2D",               (uintptr_t)&glCopyTexSubImage2D },
  { "glDeleteBuffers",                   (uintptr_t)&glDeleteBuffers_e },
  { "glDeleteFramebuffers",              (uintptr_t)&glDeleteFramebuffers },
  { "glDeleteProgram",                   (uintptr_t)&glDeleteProgram_e },
  { "glDeleteRenderbuffers",             (uintptr_t)&glDeleteRenderbuffers },
  { "glDeleteShader",                    (uintptr_t)&glDeleteShader },
  { "glDeleteTextures",                  (uintptr_t)&glDeleteTextures_e },
  { "glDisableVertexAttribArray",        (uintptr_t)&glDisableVertexAttribArray_q },
  { "glEnableVertexAttribArray",         (uintptr_t)&glEnableVertexAttribArray_q },
  { "glFinish",                          (uintptr_t)&glFinish },
  { "glFlush",                           (uintptr_t)&glFlush },
  { "glGenerateMipmap",                  (uintptr_t)&glGenerateMipmap_e },
  { "glGetActiveAttrib",                 (uintptr_t)&glGetActiveAttrib },
  { "glGetActiveUniform",                (uintptr_t)&glGetActiveUniform },
  { "glGetAttachedShaders",              (uintptr_t)&glGetAttachedShaders },
  { "glGetAttribLocation",               (uintptr_t)&glGetAttribLocation },
  { "glGetBufferParameteriv",            (uintptr_t)&glGetBufferParameteriv },
  { "glGetFramebufferAttachmentParameteriv",   (uintptr_t)&glGetFramebufferAttachmentParameteriv },
  { "glGetProgramInfoLog",               (uintptr_t)&glGetProgramInfoLog },
  { "glGetProgramiv",                    (uintptr_t)&glGetProgramiv },
  { "glGetShaderInfoLog",                (uintptr_t)&glGetShaderInfoLog },
  { "glGetShaderiv",                     (uintptr_t)&glGetShaderiv },
  { "glGetShaderSource",                 (uintptr_t)&glGetShaderSource },
  { "glGetUniformLocation",              (uintptr_t)&glGetUniformLocation_e },
  { "glGetVertexAttribfv",               (uintptr_t)&glGetVertexAttribfv },
  { "glGetVertexAttribiv",               (uintptr_t)&glGetVertexAttribiv },
  { "glGetVertexAttribPointerv",         (uintptr_t)&glGetVertexAttribPointerv },
  { "glIsEnabled",                       (uintptr_t)&glIsEnabled_q },
  { "glIsFramebuffer",                   (uintptr_t)&glIsFramebuffer },
  { "glIsProgram",                       (uintptr_t)&glIsProgram },
  { "glIsRenderbuffer",                  (uintptr_t)&glIsRenderbuffer },
  { "glIsTexture",                       (uintptr_t)&glIsTexture },
  { "glReadPixels",                      (uintptr_t)&glReadPixels },
  { "glReleaseShaderCompiler",           (uintptr_t)&glReleaseShaderCompiler_t },
  { "glShaderBinary",                    (uintptr_t)&glShaderBinary },
  { "glStencilFunc",                     (uintptr_t)&glStencilFunc_q },
  { "glStencilFuncSeparate",             (uintptr_t)&glStencilFuncSeparate_q },
  { "glStencilMask",                     (uintptr_t)&glStencilMask_q },
  { "glStencilMaskSeparate",             (uintptr_t)&glStencilMaskSeparate_q },
  { "glStencilOp",                       (uintptr_t)&glStencilOp_q },
  { "glStencilOpSeparate",               (uintptr_t)&glStencilOpSeparate_q },
  { "glTexParameteriv",                  (uintptr_t)&glTexParameteriv },
  { "glTexSubImage2D",                   (uintptr_t)&glTexSubImage2D_e },
  { "glUniform1fv",                      (uintptr_t)&glUniform1fv_q },
  { "glUniform1i",                       (uintptr_t)&glUniform1i_e },
  { "glUniform1iv",                      (uintptr_t)&glUniform1iv_q },
  { "glUniform2fv",                      (uintptr_t)&glUniform2fv_q },
  { "glUniform2i",                       (uintptr_t)&glUniform2i_q },
  { "glUniform2iv",                      (uintptr_t)&glUniform2iv_q },
  { "glUniform3fv",                      (uintptr_t)&glUniform3fv_q },
  { "glUniform3i",                       (uintptr_t)&glUniform3i_q },
  { "glUniform3iv",                      (uintptr_t)&glUniform3iv_q },
  { "glUniform4fv",                      (uintptr_t)&glUniform4fv_q },
  { "glUniform4i",                       (uintptr_t)&glUniform4i_q },
  { "glUniform4iv",                      (uintptr_t)&glUniform4iv_q },
  { "glUniformMatrix2fv",                (uintptr_t)&glUniformMatrix2fv_q },
  { "glUniformMatrix3fv",                (uintptr_t)&glUniformMatrix3fv_q },
  { "glUniformMatrix4fv",                (uintptr_t)&glUniformMatrix4fv_q },
  { "glVertexAttrib1fv",                 (uintptr_t)&glVertexAttrib1fv_q },
  { "glVertexAttrib2fv",                 (uintptr_t)&glVertexAttrib2fv_q },
  { "glVertexAttrib3fv",                 (uintptr_t)&glVertexAttrib3fv_q },
  { "glVertexAttrib4fv",                 (uintptr_t)&glVertexAttrib4fv_q },
  { "glVertexAttribPointer",             (uintptr_t)&glVertexAttribPointer_e },
};

const int gl_dynlib_size = sizeof(gl_dynlib);

#if GL_CALL_CENSUS
/* Every GL entry point, counted. The census decides what a render thread has
 * to handle: calls that return something or read caller memory make the game
 * thread wait for it, and how often they come per frame is the whole question.
 * Each table entry is routed through a nine-word ARM thunk that bumps its
 * counter and jumps on with r0-r3, lr and the stack untouched, so it works for
 * any signature. Diagnostic only. */
#define GLC_N (sizeof gl_dynlib / sizeof gl_dynlib[0])
static so_default_dynlib g_glc_table[GLC_N];
static volatile uint32_t g_glc[GLC_N];

static const so_default_dynlib *glc_build(const so_default_dynlib *src) {
  static int built = 0;
  if (built) return built > 0 ? g_glc_table : src;
  built = -1;
  size_t sz = (GLC_N * 40 + 0xfff) & ~(size_t)0xfff;
  SceKernelAllocMemBlockKernelOpt opt;
  memset(&opt, 0, sizeof opt);
  opt.size = sizeof opt;
  SceUID blk = kuKernelAllocMemBlock("gl_census", SCE_KERNEL_MEMBLOCK_TYPE_USER_RX, sz, &opt);
  void *base = NULL;
  if (blk < 0 || sceKernelGetMemBlockBase(blk, &base) < 0 || !base) {
    log_printf("[glc] census thunks FAILED (0x%08x) -- running uncounted", (unsigned)blk);
    return src;
  }
  uint32_t *code = (uint32_t *)malloc(sz);
  if (!code) return src;
  memset(code, 0, sz);
  for (unsigned i = 0; i < GLC_N; i++) {
    uint32_t *t = code + i * 10;
    t[0] = 0xe52d0004;                         /* push {r0}                 */
    t[1] = 0xe59fc014;                         /* ldr  ip, [pc, #20] -> t[8] */
    t[2] = 0xe59c0000;                         /* ldr  r0, [ip]             */
    t[3] = 0xe2800001;                         /* add  r0, r0, #1           */
    t[4] = 0xe58c0000;                         /* str  r0, [ip]             */
    t[5] = 0xe49d0004;                         /* pop  {r0}                 */
    t[6] = 0xe51ff004;                         /* ldr  pc, [pc, #-4] -> t[7] */
    t[7] = (uint32_t)src[i].func;          /* target (Thumb bit kept)   */
    t[8] = (uint32_t)&g_glc[i];                /* counter                   */
    g_glc_table[i].symbol = src[i].symbol;
    g_glc_table[i].func = (uintptr_t)base + i * 40;   /* ARM entry */
  }
  kuKernelCpuUnrestrictedMemcpy(base, code, sz);
  kuKernelFlushCaches(base, sz);
  free(code);
  built = 1;
  log_printf("[glc] GL call census armed: %u entry points counted", (unsigned)GLC_N);
  return g_glc_table;
}

/* Per-frame averages over the window, busiest first. */
static void glc_report(unsigned frames) {
  static uint32_t prev[GLC_N];
  uint32_t d[GLC_N];
  unsigned idx[GLC_N], n = 0;
  uint64_t total = 0;
  for (unsigned i = 0; i < GLC_N; i++) {
    uint32_t c = g_glc[i];
    d[i] = c - prev[i];
    prev[i] = c;
    total += d[i];
    if (d[i]) idx[n++] = i;
  }
  for (unsigned a = 0; a < n; a++)              /* selection sort, n <= 144 */
    for (unsigned b = a + 1; b < n; b++)
      if (d[idx[b]] > d[idx[a]]) { unsigned t = idx[a]; idx[a] = idx[b]; idx[b] = t; }
  char line[480];
  int o = snprintf(line, sizeof line, "[glc] %u GL calls/frame:",
                   frames ? (unsigned)(total / frames) : 0u);
  for (unsigned k = 0; k < n; k++) {
    unsigned i = idx[k];
    if (o > (int)sizeof line - 48) {
      log_printf("%s", line);
      o = snprintf(line, sizeof line, "[glc]  ");
    }
    o += snprintf(line + o, sizeof line - o, " %s=%.1f", gl_dynlib[i].symbol + 2,
                  frames ? (double)d[i] / frames : 0.0);
  }
  log_printf("%s", line);
}
#endif

#if GL_THREAD
/* Which table entries may run on the game thread while the queue is on: the
 * wrappers above that keep the shadow and queue their vitaGL call. Every
 * other entry reaches vitaGL through an RPC thunk, so it runs on the render
 * thread in order, with the game waiting -- correct for any signature. */
static const char *const glq_native[] = {
  "glViewport", "glClear", "glDrawArrays", "glDrawElements", "glGetIntegerv",
  "glGetFloatv", "glIsEnabled", "glGetError",
  "glEnable", "glDisable", "glActiveTexture", "glPixelStorei", "glBindTexture",
  "glTexParameteri", "glBindFramebuffer", "glBindRenderbuffer", "glBindBuffer",
  "glBufferData", "glBufferSubData", "glUseProgram", "glScissor", "glClearStencil",
  "glHint", "glFrontFace", "glCullFace", "glDepthFunc", "glColorMask",
  "glBlendFunc", "glBlendFuncSeparate", "glBlendEquation", "glBlendEquationSeparate",
  "glDepthMask", "glUniform1i", "glUniform2i", "glUniform3i", "glUniform4i",
  "glUniform1f", "glUniform2f", "glUniform3f", "glUniform4f",
  "glUniform1fv", "glUniform2fv", "glUniform3fv", "glUniform4fv",
  "glUniform1iv", "glUniform2iv", "glUniform3iv", "glUniform4iv",
  "glUniformMatrix2fv", "glUniformMatrix3fv", "glUniformMatrix4fv",
  "glVertexAttribPointer", "glEnableVertexAttribArray", "glDisableVertexAttribArray",
  "glVertexAttrib1f", "glVertexAttrib2f", "glVertexAttrib3f", "glVertexAttrib4f",
  "glVertexAttrib1fv", "glVertexAttrib2fv", "glVertexAttrib3fv", "glVertexAttrib4fv",
  "glStencilFunc", "glStencilFuncSeparate", "glStencilMask", "glStencilMaskSeparate",
  "glStencilOp", "glStencilOpSeparate", "glClearColor", "glClearDepthf",
  "glDepthRangef", "glLineWidth", "glPolygonOffset", "glTexParameterf",
  "glTexSubImage2D",
};
#define GLQ_N (sizeof gl_dynlib / sizeof gl_dynlib[0])
static so_default_dynlib g_glq_table[GLQ_N];
static int g_glq_ok = 0;                 /* thunks built: safe to start */

static int glq_is_native(const char *sym) {
  for (unsigned k = 0; k < sizeof glq_native / sizeof glq_native[0]; k++)
    if (!strcmp(sym, glq_native[k])) return 1;
  return 0;
}

static const so_default_dynlib *glq_build(const so_default_dynlib *base) {
  static uintptr_t targets[GLQ_N], thunks[GLQ_N];
  static unsigned at[GLQ_N];
  static int built = 0;                  /* every module resolves this table */
  if (built) return g_glq_ok ? g_glq_table : base;
  built = 1;
  unsigned k = 0;
  for (unsigned i = 0; i < GLQ_N; i++) {
    g_glq_table[i] = base[i];
    if (!glq_is_native(base[i].symbol)) { at[k] = i; targets[k++] = base[i].func; }
  }
  if (!glq_make_rpc_thunks(targets, thunks, k)) {
    log_printf("[glq] no RPC thunks -- GL stays on the game thread");
    return base;
  }
  for (unsigned m = 0; m < k; m++) g_glq_table[at[m]].func = thunks[m];
  g_glq_ok = 1;
  log_printf("[glq] %u GL entry points queue, %u go through RPC", (unsigned)(GLQ_N - k), k);
  return g_glq_table;
}

/* Re-read what the shadow mirrors. Runs on the game thread with the render
 * thread idle: at queue start, and after every RPC. */
static void glq_reseed(void) {
  GLint v = 0;
  glGetIntegerv(GL_VIEWPORT, s_viewport);
  glGetIntegerv(GL_SCISSOR_BOX, s_scissor_box);
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &s_fb);
  glGetIntegerv(GL_BLEND_SRC, &s_blend_src);
  glGetIntegerv(GL_BLEND_DST, &s_blend_dst);
  glGetIntegerv(GL_CURRENT_PROGRAM, &s_prog);
  glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &s_elembuf);
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &v);
  g_cur_arraybuf = (GLuint)v;
  s_blend = glIsEnabled(GL_BLEND);
  s_scissor = glIsEnabled(GL_SCISSOR_TEST);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, (GLfloat *)s_clear);
  v = GL_TEXTURE0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &v);
  unsigned u = (unsigned)v - 0x84C0u;
  g_active_unit = (u < GL_MAX_TEXUNITS) ? u : GL_MAX_TEXUNITS;
  if (u < GL_MAX_TEXUNITS) {
    v = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &v);
    g_unit2d[u] = (GLuint)v;
    g_cur_tex = (GLuint)v;
  }
}

static void glq_begin(void) {
  g_glq_begun = 1;
  if (!g_glq_ok) return;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &s_max_tex);
  glq_reseed();
  g_glq_after_rpc = glq_reseed;
  gl_thread_start();
}

static const char *glq_name_of(uintptr_t fn) {
  if (fn == (uintptr_t)draw_arrays_x) return "drawArrays(client)";
  if (fn == (uintptr_t)draw_elements_x) return "drawElements(client)";
  if (fn == (uintptr_t)glGetIntegerv_real) return "glGetIntegerv";
  if (fn == (uintptr_t)glGetFloatv_real) return "glGetFloatv";
  if (fn == (uintptr_t)glIsEnabled) return "glIsEnabled";
  for (unsigned i = 0; i < GLQ_N; i++)
    if (gl_dynlib[i].func == fn) return gl_dynlib[i].symbol;
  return NULL;
}
#endif

const so_default_dynlib *gl_get_dynlib(void) {
  const so_default_dynlib *t = gl_dynlib;
#if GL_THREAD
  t = glq_build(t);
#endif
#if GL_CALL_CENSUS
  t = glc_build(t);
#endif
  return t;
}
