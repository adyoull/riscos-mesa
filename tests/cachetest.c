/*
 * cachetest.c - the shader disk cache: compiles and links a set of GLSL
 * programs, draws once with each and checks its colour, and times each
 * step. Run it twice: the second run should find every program in the
 * cache (<Choices$Write>.MesaLibs.ShaderCache, or MESA_SHADER_CACHE_DIR)
 * and be quicker. *Set MESA_SHADER_CACHE_DISABLE true turns the cache off,
 * for the uncached times. With MESA_SHADER_CACHE_SHOW_STATS set, Mesa
 * reports hits and misses at the end.
 *
 * An off-screen OSMesa context, 64x64, on the GPU when the GPU library
 * is there (software with *Set LIBGL_ALWAYS_SOFTWARE 1).
 *
 *   cachetest [-n programs (40)] [-k first (0)] [-o file]
 *
 * -k picks another set of programs (so a set the cache has never seen).
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/osmesa.h>
#include "hrtime.h"

#define SIZE 64

static FILE *outf;

static void out(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    if (outf) { va_start(a, fmt); vfprintf(outf, fmt, a); va_end(a); fflush(outf); }
    fflush(stdout);
}

/* A vertex and a fragment shader of the size a game's lighting shaders
 * are, made different by K. The fragment shader's colour is fract(K * ...)
 * exactly: the rest is multiplied by u.z, a uniform set to 0, so the
 * compiler can't take it out. */
static const char vs_fmt[] =
    "#version 120\n"
    "const float K = %d.0;\n"
    "uniform mat4 mvp;\n"
    "uniform vec4 u;\n"
    "attribute vec2 pos;\n"
    "varying vec2 v;\n"
    "varying vec3 n;\n"
    "void main() {\n"
    "    v = pos * 0.5 + 0.5;\n"
    "    n = normalize(vec3(pos * u.x, K * 0.01 + 1.0));\n"
    "    gl_Position = mvp * vec4(pos, 0.0, 1.0);\n"
    "}\n";

static const char fs_fmt[] =
    "#version 120\n"
    "const float K = %d.0;\n"
    "uniform vec4 u;\n"
    "varying vec2 v;\n"
    "varying vec3 n;\n"
    "vec3 light(vec3 nn, vec3 l, vec3 col, float shine) {\n"
    "    float d = max(dot(nn, normalize(l)), 0.0);\n"
    "    vec3 h = normalize(l + vec3(0.0, 0.0, 1.0));\n"
    "    float s = pow(max(dot(nn, h), 0.0), shine);\n"
    "    return col * d + vec3(s);\n"
    "}\n"
    "float fog(float z) { return exp2(-z * z * u.w * 1.442695); }\n"
    "void main() {\n"
    "    vec3 nn = normalize(n);\n"
    "    vec3 c = vec3(0.0);\n"
    "    for (int k = 0; k < 6; k++) {\n"
    "        float fk = float(k + 1);\n"
    "        c += light(nn, vec3(sin(fk + K), cos(fk * 1.7), 1.0), vec3(0.2, 0.3, 0.4) * fk, 8.0 + fk);\n"
    "        c += sin(vec3(v, K) * fk * u.x) * u.y;\n"
    "    }\n"
    "    c = mix(c, vec3(0.5), 1.0 - fog(length(v)));\n"
    "    vec3 want = vec3(fract(K * 0.137), fract(K * 0.311), fract(K * 0.533));\n"
    "    gl_FragColor = vec4(want + c * u.z, 1.0);\n"
    "}\n";

static double frac(double x) { return x - floor(x); }

/* Registered before the GPU library's own exit handler, so it runs after
 * it: the time the library takes at exit (the cache's writes, if it hasn't
 * written them when the context went). */
static double t_end;
static void at_exit(void)
{
    if (t_end > 0)
        out("exit handlers took %.0f ms\n", 1e3 * (hr_seconds() - t_end));
    if (outf)
        fclose(outf);
}

static GLuint shader(GLenum type, const char *fmt, int k, double *t)
{
    char src[2048];
    GLint ok = 0;
    snprintf(src, sizeof src, fmt, k);
    const char *p = src;
    double t0 = hr_seconds();
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &p, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    *t += hr_seconds() - t0;
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        out("shader %d didn't compile: %s\n", k, log);
        return 0;
    }
    return s;
}

int main(int argc, char **argv)
{
    int count = 40, first = 0, i, bad = 0, failed = 0;
    double tc = 0, tl = 0, td = 0, t0, tall;
    unsigned char *buf = malloc(SIZE * SIZE * 4), px[4];
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static const float ident[] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) count = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-k") && i + 1 < argc) first = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) outf = fopen(argv[++i], "w");
    }
    if (!buf)
        return 1;
    atexit(at_exit);
    t0 = hr_seconds();
    OSMesaContext ctx = OSMesaCreateContextExt(OSMESA_RGBA, 0, 0, 0, NULL);
    if (!ctx || !OSMesaMakeCurrent(ctx, buf, GL_UNSIGNED_BYTE, SIZE, SIZE)) {
        out("no context\n");
        return 1;
    }
    double tctx = hr_seconds() - t0;
    const char *ext = (const char *) glGetString(GL_EXTENSIONS);
    const char *dir = getenv("MESA_SHADER_CACHE_DIR");
    const char *off = getenv("MESA_SHADER_CACHE_DISABLE");
    out("cachetest: %s / %s\n", (const char *) glGetString(GL_RENDERER), (const char *) glGetString(GL_VERSION));
    int is_off = off && strcmp(off, "false") && strcmp(off, "0");
    out("programs %d to %d; cache %s%s; GL_ARB_get_program_binary %s; context %.1f ms\n",
        first, first + count - 1, is_off ? "off (MESA_SHADER_CACHE_DISABLE)" : "in ",
        is_off ? "" : dir ? dir : "<Choices$Write>.MesaLibs.ShaderCache",
        ext && strstr(ext, "GL_ARB_get_program_binary") ? "yes" : "no", 1e3 * tctx);

    glViewport(0, 0, SIZE, SIZE);
    glEnableClientState(GL_VERTEX_ARRAY);
    tall = hr_seconds();
    for (i = first; i < first + count; i++) {
        GLuint vs = shader(GL_VERTEX_SHADER, vs_fmt, i, &tc);
        GLuint fs = shader(GL_FRAGMENT_SHADER, fs_fmt, i, &tc);
        GLint ok = 0;
        if (!vs || !fs) { failed++; continue; }
        t0 = hr_seconds();
        GLuint p = glCreateProgram();
        glAttachShader(p, vs);
        glAttachShader(p, fs);
        glBindAttribLocation(p, 0, "pos");
        glLinkProgram(p);
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        tl += hr_seconds() - t0;
        if (!ok) {
            char log[1024];
            glGetProgramInfoLog(p, sizeof log, NULL, log);
            out("program %d didn't link: %s\n", i, log);
            failed++;
            continue;
        }
        /* the first draw: the GPU's own compile (or the cache's copy) */
        t0 = hr_seconds();
        glUseProgram(p);
        glUniformMatrix4fv(glGetUniformLocation(p, "mvp"), 1, GL_FALSE, ident);
        glUniform4f(glGetUniformLocation(p, "u"), 1.0f, 0.5f, 0.0f, 0.25f);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glReadPixels(SIZE / 2, SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        td += hr_seconds() - t0;
        int want[3] = { (int) (frac(i * 0.137) * 255 + 0.5), (int) (frac(i * 0.311) * 255 + 0.5),
                        (int) (frac(i * 0.533) * 255 + 0.5) };
        int c;
        /* fract() of a product the GPU works out in single precision can
         * land just under a whole number where the double here is exactly
         * on it (3000 * 0.137): 255 against 0, which counts as right */
        for (c = 0; c < 3; c++) {
            int d = abs(px[c] - want[c]);
            if (d > 2 && 256 - d > 2)
                break;
        }
        if (c < 3) {
            if (bad++ < 5)
                out("program %d drew %d,%d,%d, expected %d,%d,%d\n", i, px[0], px[1], px[2], want[0], want[1], want[2]);
        }
        glUseProgram(0);
        glDeleteProgram(p);
        glDeleteShader(vs);
        glDeleteShader(fs);
    }
    tall = hr_seconds() - tall;
    int n = count - failed;
    if (n > 0)
        out("compile %.2f ms, link %.2f ms, first draw %.2f ms a program; %d programs in %.0f ms\n",
            1e3 * tc / n, 1e3 * tl / n, 1e3 * td / n, n, 1e3 * tall);
    out(bad || failed ? "cachetest: %d wrong colours, %d not built: FAILED\n" : "cachetest: all %d colours right\n",
        bad || failed ? bad : n, failed);
    t0 = hr_seconds();
    OSMesaDestroyContext(ctx);
    out("context destroyed in %.1f ms\n", 1e3 * (hr_seconds() - t0));
    t_end = hr_seconds();
    return bad || failed;
}
