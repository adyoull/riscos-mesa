/*
 * V3DM$CallTime (included by riscos_mesa_gpu.c): how much of a program's
 * time goes inside the GPU library's GL functions, for the busiest ones
 * (draws, uniforms, binds, state, uploads). For deciding whether running
 * Mesa's work on another core (glthread) can pay: 0 A.D., Dec 2026.
 *
 * Only when the variable is set when the program starts: the library's
 * list of functions is then given to libOSMesa with these replaced by
 * wrappers that count every call and time one in 16 (two clock reads cost
 * about as much as a cheap GL call, so timing every one would distort what
 * it measures). Every 5 s, at a frame's end, one line per function called:
 *   V3DM$CallTime: glDrawElements 9880 calls, 6.1 us each, 12.0 ms a frame
 * then the total over the timed functions and the frames counted. "ms a
 * frame" is calls x the sampled average / frames.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

struct ct_fn {
    const char *name;
    void (**real)(void);
    void (*wrap)(void);
    int readback;                       /* gives a value back (glthread would wait) */
    unsigned long calls, sampled;
    unsigned long long ns;              /* in the sampled calls */
};

static long long ct_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long) t.tv_sec * 1000000000 + t.tv_nsec;
}

/* one wrapper per function: count, and time one call in 16 */
#define CT_BODY(slot, call)                                             \
    {                                                                   \
        struct ct_fn *ct_f = &ct_table[slot];                           \
        if ((ct_f->calls++ & 15) == 0) {                                \
            long long ct_t0 = ct_now();                                 \
            call;                                                       \
            ct_f->ns += (unsigned long long) (ct_now() - ct_t0);           \
            ct_f->sampled++;                                            \
        } else {                                                        \
            call;                                                       \
        }                                                               \
    }

typedef unsigned GLe;                   /* GLenum, GLbitfield, GLuint */
typedef unsigned char GLb;              /* GLboolean */

#define CT_COUNT 70
static struct ct_fn ct_table[CT_COUNT];

#define V0(i, n, P, A) static void (*real_##n) P; static void wrap_##n P CT_BODY(i, real_##n A)

V0(0,  glDrawElements, (GLe m, int c, GLe t, const void *p), (m, c, t, p))
V0(1,  glDrawArrays, (GLe m, int f, int c), (m, f, c))
V0(2,  glDrawRangeElements, (GLe m, GLe s, GLe e, int c, GLe t, const void *p), (m, s, e, c, t, p))
V0(3,  glUniform1f, (int l, float a), (l, a))
V0(4,  glUniform2f, (int l, float a, float b), (l, a, b))
V0(5,  glUniform3f, (int l, float a, float b, float c), (l, a, b, c))
V0(6,  glUniform4f, (int l, float a, float b, float c, float d), (l, a, b, c, d))
V0(7,  glUniform1i, (int l, int a), (l, a))
V0(8,  glUniform1fv, (int l, int n, const float *v), (l, n, v))
V0(9,  glUniform2fv, (int l, int n, const float *v), (l, n, v))
V0(10, glUniform3fv, (int l, int n, const float *v), (l, n, v))
V0(11, glUniform4fv, (int l, int n, const float *v), (l, n, v))
V0(12, glUniformMatrix3fv, (int l, int n, GLb t, const float *v), (l, n, t, v))
V0(13, glUniformMatrix4fv, (int l, int n, GLb t, const float *v), (l, n, t, v))
V0(14, glBindBuffer, (GLe t, GLe b), (t, b))
V0(15, glBindTexture, (GLe t, GLe x), (t, x))
V0(16, glActiveTexture, (GLe t), (t))
V0(17, glUseProgram, (GLe p), (p))
V0(18, glVertexAttribPointer, (GLe i, int s, GLe t, GLb n, int st, const void *p), (i, s, t, n, st, p))
V0(19, glEnableVertexAttribArray, (GLe i), (i))
V0(20, glDisableVertexAttribArray, (GLe i), (i))
V0(21, glBufferData, (GLe t, ptrdiff_t s, const void *d, GLe u), (t, s, d, u))
V0(22, glBufferSubData, (GLe t, ptrdiff_t o, ptrdiff_t s, const void *d), (t, o, s, d))
V0(23, glEnable, (GLe c), (c))
V0(24, glDisable, (GLe c), (c))
V0(25, glBlendFunc, (GLe s, GLe d), (s, d))
V0(26, glDepthMask, (GLb f), (f))
V0(27, glDepthFunc, (GLe f), (f))
V0(28, glColorMask, (GLb r, GLb g, GLb b, GLb a), (r, g, b, a))
V0(29, glCullFace, (GLe m), (m))
V0(30, glBindFramebuffer, (GLe t, GLe f), (t, f))
V0(31, glBindFramebufferEXT, (GLe t, GLe f), (t, f))
V0(32, glClear, (GLe m), (m))
V0(33, glViewport, (int x, int y, int w, int h), (x, y, w, h))
V0(34, glScissor, (int x, int y, int w, int h), (x, y, w, h))
V0(35, glTexParameteri, (GLe t, GLe p, int v), (t, p, v))
V0(36, glTexImage2D, (GLe t, int l, int i, int w, int h, int b, GLe f, GLe ty, const void *p),
       (t, l, i, w, h, b, f, ty, p))
V0(37, glTexSubImage2D, (GLe t, int l, int x, int y, int w, int h, GLe f, GLe ty, const void *p),
       (t, l, x, y, w, h, f, ty, p))
V0(38, glVertexPointer, (int s, GLe t, int st, const void *p), (s, t, st, p))
V0(39, glTexCoordPointer, (int s, GLe t, int st, const void *p), (s, t, st, p))
V0(40, glColorPointer, (int s, GLe t, int st, const void *p), (s, t, st, p))
V0(41, glEnableClientState, (GLe a), (a))
V0(42, glDisableClientState, (GLe a), (a))
V0(43, glStencilFunc, (GLe f, int r, GLe m), (f, r, m))
V0(44, glStencilOp, (GLe a, GLe b, GLe c), (a, b, c))
V0(45, glPolygonOffset, (float f, float u), (f, u))
V0(46, glFlush, (void), ())

/* functions that give a value back: counted and timed, as under glthread
   each would make the program's thread wait */
static GLe (*real_glGetError)(void);
static GLe wrap_glGetError(void)
{
    GLe r = 0;
    CT_BODY(47, r = real_glGetError())
    return r;
}
V0(48, glGetIntegerv, (GLe p, int *v), (p, v))
V0(49, glGetFloatv, (GLe p, float *v), (p, v))
V0(50, glGetBooleanv, (GLe p, GLb *v), (p, v))
static int (*real_glGetUniformLocation)(GLe p, const char *n);
static int wrap_glGetUniformLocation(GLe p, const char *n)
{
    int r = 0;
    CT_BODY(51, r = real_glGetUniformLocation(p, n))
    return r;
}
static int (*real_glGetAttribLocation)(GLe p, const char *n);
static int wrap_glGetAttribLocation(GLe p, const char *n)
{
    int r = 0;
    CT_BODY(52, r = real_glGetAttribLocation(p, n))
    return r;
}
static GLe (*real_glCheckFramebufferStatus)(GLe t);
static GLe wrap_glCheckFramebufferStatus(GLe t)
{
    GLe r = 0;
    CT_BODY(53, r = real_glCheckFramebufferStatus(t))
    return r;
}
static GLb (*real_glIsEnabled)(GLe c);
static GLb wrap_glIsEnabled(GLe c)
{
    GLb r = 0;
    CT_BODY(54, r = real_glIsEnabled(c))
    return r;
}
static void *(*real_glMapBuffer)(GLe t, GLe a);
static void *wrap_glMapBuffer(GLe t, GLe a)
{
    void *r = NULL;
    CT_BODY(55, r = real_glMapBuffer(t, a))
    return r;
}
static GLb (*real_glUnmapBuffer)(GLe t);
static GLb wrap_glUnmapBuffer(GLe t)
{
    GLb r = 0;
    CT_BODY(56, r = real_glUnmapBuffer(t))
    return r;
}

V0(57, glDrawElementsInstanced, (GLe m, int c, GLe t, const void *p, int n), (m, c, t, p, n))
V0(58, glDrawArraysInstanced, (GLe m, int f, int c, int n), (m, f, c, n))
V0(59, glVertexAttribDivisor, (GLe i, GLe d), (i, d))
V0(60, glNormalPointer, (GLe t, int st, const void *p), (t, st, p))
V0(61, glClientActiveTexture, (GLe t), (t))
V0(62, glBlendFuncSeparate, (GLe a, GLe b, GLe c, GLe d), (a, b, c, d))
V0(63, glBlendEquationSeparate, (GLe a, GLe b), (a, b))
V0(64, glBlendColor, (float r, float g, float b, float a), (r, g, b, a))
V0(65, glStencilFuncSeparate, (GLe fc, GLe f, int r, GLe m), (fc, f, r, m))
V0(66, glStencilOpSeparate, (GLe fc, GLe a, GLe b, GLe c), (fc, a, b, c))
V0(67, glStencilMask, (GLe m), (m))
V0(68, glFrontFace, (GLe m), (m))
V0(69, glPolygonMode, (GLe f, GLe m), (f, m))

#define E(n, rb) { #n, (void (**)(void)) &real_##n, (void (*)(void)) wrap_##n, rb, 0, 0, 0 }
static struct ct_fn ct_table[CT_COUNT] = {
    E(glDrawElements, 0), E(glDrawArrays, 0), E(glDrawRangeElements, 0),
    E(glUniform1f, 0), E(glUniform2f, 0), E(glUniform3f, 0), E(glUniform4f, 0), E(glUniform1i, 0),
    E(glUniform1fv, 0), E(glUniform2fv, 0), E(glUniform3fv, 0), E(glUniform4fv, 0),
    E(glUniformMatrix3fv, 0), E(glUniformMatrix4fv, 0),
    E(glBindBuffer, 0), E(glBindTexture, 0), E(glActiveTexture, 0), E(glUseProgram, 0),
    E(glVertexAttribPointer, 0), E(glEnableVertexAttribArray, 0), E(glDisableVertexAttribArray, 0),
    E(glBufferData, 0), E(glBufferSubData, 0),
    E(glEnable, 0), E(glDisable, 0), E(glBlendFunc, 0), E(glDepthMask, 0), E(glDepthFunc, 0),
    E(glColorMask, 0), E(glCullFace, 0), E(glBindFramebuffer, 0), E(glBindFramebufferEXT, 0),
    E(glClear, 0), E(glViewport, 0), E(glScissor, 0), E(glTexParameteri, 0),
    E(glTexImage2D, 0), E(glTexSubImage2D, 0),
    E(glVertexPointer, 0), E(glTexCoordPointer, 0), E(glColorPointer, 0),
    E(glEnableClientState, 0), E(glDisableClientState, 0),
    E(glStencilFunc, 0), E(glStencilOp, 0), E(glPolygonOffset, 0), E(glFlush, 0),
    E(glGetError, 1), E(glGetIntegerv, 1), E(glGetFloatv, 1), E(glGetBooleanv, 1),
    E(glGetUniformLocation, 1), E(glGetAttribLocation, 1), E(glCheckFramebufferStatus, 1),
    E(glIsEnabled, 1), E(glMapBuffer, 1), E(glUnmapBuffer, 1),
    E(glDrawElementsInstanced, 0), E(glDrawArraysInstanced, 0), E(glVertexAttribDivisor, 0),
    E(glNormalPointer, 0), E(glClientActiveTexture, 0), E(glBlendFuncSeparate, 0),
    E(glBlendEquationSeparate, 0), E(glBlendColor, 0), E(glStencilFuncSeparate, 0),
    E(glStencilOpSeparate, 0), E(glStencilMask, 0), E(glFrontFace, 0), E(glPolygonMode, 0),
};
#undef E
#define CT_N ((int) (sizeof ct_table / sizeof ct_table[0]))

static unsigned long ct_frames;
static long long ct_since;

/* the library's list, with the timed functions wrapped (NULL: not set) */
static const struct riscos_mesa_gpu_function *
calltime_functions(const struct riscos_mesa_gpu_function *list)
{
    struct riscos_mesa_gpu_function *copy;
    int n, i, k, wrapped = 0;
    for (n = 0; list[n].name; n++)
        ;
    copy = (struct riscos_mesa_gpu_function *) malloc((size_t) (n + 1) * sizeof *copy);
    if (!copy)
        return NULL;
    memcpy(copy, list, (size_t) (n + 1) * sizeof *copy);
    /* by name, and by the ARB/EXT/OES/KHR names of the same function:
       libOSMesa's dispatch has one slot for a function and its aliases,
       filled from this list in name order, so an alias left unwrapped
       (glBindTextureEXT after glBindTexture) would replace the wrapper
       (28test1 missed glDrawRangeElements, glBindTexture, the uniforms) */
    for (i = 0; i < n; i++) {
        int found = -1;
        /* (20.3.5-30) EXT_vertex_array's pointer functions take a count as
           well: not the same function as the core one, so never wrapped
           as it (the count would be passed on as the pointer) */
        static const char *const not_aliases[] = {
            "glColorPointerEXT", "glVertexPointerEXT", "glTexCoordPointerEXT", "glNormalPointerEXT",
            "glIndexPointerEXT", "glEdgeFlagPointerEXT", NULL
        };
        if (!copy[i].fn)
            continue;
        for (k = 0; not_aliases[k] && strcmp(copy[i].name, not_aliases[k]); k++)
            ;
        if (not_aliases[k])
            continue;
        for (k = 0; k < CT_N && found < 0; k++)
            if (!strcmp(copy[i].name, ct_table[k].name))
                found = k;
        for (k = 0; k < CT_N && found < 0; k++) {
            size_t l = strlen(ct_table[k].name);
            const char *rest = copy[i].name + l;
            if (!strncmp(copy[i].name, ct_table[k].name, l) &&
                (!strcmp(rest, "ARB") || !strcmp(rest, "EXT") || !strcmp(rest, "OES") || !strcmp(rest, "KHR")))
                found = k;
        }
        if (found < 0)
            continue;
        if (!*ct_table[found].real || !strcmp(copy[i].name, ct_table[found].name))
            *ct_table[found].real = copy[i].fn;     /* (the function itself, else an alias) */
        copy[i].fn = ct_table[found].wrap;
        wrapped++;
    }
    fprintf(stderr, "V3DM$CallTime: timing %d GL entry points (%d functions, with their ARB/EXT names; one call in 16 timed), a line each every 5 s\n",
            wrapped, CT_N);
    ct_since = ct_now();
    return copy;
}

/* a frame ended (the program's swap): every 5 s, the lines */
static void calltime_frame(void)
{
    long long now = ct_now();
    double frames, total = 0, total_rb = 0;
    unsigned long calls = 0, calls_rb = 0;
    int k;
    ct_frames++;
    if (now - ct_since < 5000000000LL)
        return;
    frames = ct_frames ? (double) ct_frames : 1;
    for (k = 0; k < CT_N; k++) {
        struct ct_fn *f = &ct_table[k];
        double each, per_frame;
        if (!f->calls)
            continue;
        each = f->sampled ? (double) f->ns / f->sampled / 1000.0 : 0;      /* us */
        per_frame = each * f->calls / frames / 1000.0;                     /* ms */
        fprintf(stderr, "V3DM$CallTime: %s %lu calls (%.0f a frame), %.1f us each, %.2f ms a frame\n",
                f->name, f->calls, f->calls / frames, each, per_frame);
        if (f->readback) {
            total_rb += per_frame;
            calls_rb += f->calls;
        } else {
            total += per_frame;
            calls += f->calls;
        }
        f->calls = f->sampled = 0;
        f->ns = 0;
    }
    fprintf(stderr, "V3DM$CallTime: %.1f s, %lu frames (%.1f a second): the timed functions %.2f ms a frame "
            "(%.0f calls), and the ones that give a value back %.2f ms a frame (%.0f calls)\n",
            (now - ct_since) / 1e9, ct_frames, ct_frames / ((now - ct_since) / 1e9), total, calls / frames,
            total_rb, calls_rb / frames);
    ct_frames = 0;
    ct_since = now;
}
