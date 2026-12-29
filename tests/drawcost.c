/*
 * drawcost.c - what a draw costs the processor, and shadows (20.3.5-39, for
 * the i.MX6's GC2000).
 *
 *   drawcost [-n draws a frame (2000)] [-f frames (20)] [-o file]
 *
 * Tiny triangles, so that the GPU isn't what's waited for, drawn in the
 * ways a game's draws differ: nothing changed; one uniform; the uniforms of
 * both shaders; another texture; another part of a buffer; indices; the
 * same buffer filled again with glBufferData, or glBufferSubData, before
 * each draw. Then a shadow map (a depth texture with a comparison), drawn
 * twice in a row with nothing changed between: both must have the shadow.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/osmesa.h>

static FILE *outf;
static int checks, failures;

static void out(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    if (outf) { va_start(a, fmt); vfprintf(outf, fmt, a); va_end(a); fflush(outf); }
    fflush(stdout);
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static GLuint program(const char *vs, const char *fs)
{
    GLuint p = glCreateProgram(), s;
    GLint ok;
    char log[500];
    s = glCreateShader(GL_VERTEX_SHADER); glShaderSource(s, 1, &vs, NULL); glCompileShader(s); glAttachShader(p, s);
    s = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(s, 1, &fs, NULL); glCompileShader(s); glAttachShader(p, s);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        out("FAIL  program: %s\n", log);
        failures++;
    }
    return p;
}

static void check(int ok, const char *what)
{
    checks++;
    failures += !ok;
    out("%s  %s\n", ok ? "ok  " : "FAIL", what);
}

enum { SAME, UNIFORM, BOTH, TEXTURE, OFFSET, INDEXED, INDEXED2, DATA, SUBDATA, CASES };
static const char *const names[CASES] = {
    "nothing changed", "a vertex uniform", "both shaders' uniforms", "another texture",
    "another part of a buffer", "indexed, the same", "indexed, another part",
    "glBufferData of 4 KB each time", "glBufferSubData of 4 KB each time" };

int main(int argc, char **argv)
{
    int draws = 2000, frames = 20, i, f, c, w = 64, h = 64;
    unsigned char *pic = calloc(1, 64 * 64 * 4), px[4], px2[4];
    OSMesaContext ctx = OSMesaCreateContextExt(OSMESA_RGBA, 24, 8, 0, NULL);
    GLuint p, vb, db, ib, tex[2], fb, depth, colour;
    GLint um, uc;
    static float v[1024], big[6 * 512];
    static GLushort idx[3 * 512];

    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-n")) draws = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-f")) frames = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-o")) outf = fopen(argv[i + 1], "w");
    }
    if (!pic || !ctx || !OSMesaMakeCurrent(ctx, pic, GL_UNSIGNED_BYTE, w, h)) {
        out("no context\n");
        return 1;
    }
    out("%s, %s\n", (const char *) glGetString(GL_RENDERER), (const char *) glGetString(GL_VERSION));

    p = program("attribute vec2 p; uniform vec4 m; varying vec2 t;\n"
                "void main() { t = p; gl_Position = vec4(p * m.xy + m.zw, 0.0, 1.0); }\n",
                "uniform sampler2D s; uniform vec4 c; varying vec2 t;\n"
                "void main() { gl_FragColor = texture2D(s, t) * c; }\n");
    glUseProgram(p);
    um = glGetUniformLocation(p, "m");
    uc = glGetUniformLocation(p, "c");
    for (i = 0; i < 512; i++) {
        static const float t[6] = { 0, 0, 0.05f, 0, 0, 0.05f };
        memcpy(big + i * 6, t, sizeof t);
        idx[i * 3] = i * 3; idx[i * 3 + 1] = i * 3 + 1; idx[i * 3 + 2] = i * 3 + 2;
    }
    memcpy(v, big, sizeof v);
    glGenBuffers(1, &vb); glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof big, big, GL_STATIC_DRAW);
    glGenBuffers(1, &db); glBindBuffer(GL_ARRAY_BUFFER, db);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &ib); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx, idx, GL_STATIC_DRAW);
    glGenTextures(2, tex);
    for (i = 0; i < 2; i++) {
        unsigned char t[16 * 16 * 4];
        memset(t, i ? 255 : 128, sizeof t);
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
    }
    glEnableVertexAttribArray(0);

    for (c = 0; c < CASES; c++) {
        double t = 0;
        int n = c >= DATA ? draws / 10 : draws;
        glBindBuffer(GL_ARRAY_BUFFER, c >= DATA ? db : vb);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
        glUniform4f(um, 1, 1, 0, 0);
        glUniform4f(uc, 1, 1, 1, 1);
        for (f = -2; f < frames; f++) {
            if (f == 0) {
                glFinish();
                t = now();
            }
            glClear(GL_COLOR_BUFFER_BIT);
            for (i = 0; i < n; i++) {
                float k = (i & 63) / 64.0f;
                switch (c) {
                case BOTH: glUniform4f(uc, k, 1, 1, 1); /* and */
                case UNIFORM: glUniform4f(um, 1, 1, k, 0); break;
                case TEXTURE: glBindTexture(GL_TEXTURE_2D, tex[i & 1]); break;
                case OFFSET: glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *) ((i & 255) * 24)); break;
                case DATA: v[0] = k; glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_DYNAMIC_DRAW); break;
                case SUBDATA: v[0] = k; glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v); break;
                }
                if (c == INDEXED || c == INDEXED2)
                    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT,
                                   (void *) (c == INDEXED2 ? (i & 511) * 6 : 0));
                else
                    glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            glFlush();
        }
        glFinish();
        t = now() - t;
        out("%-36s %7.1f us a draw\n", names[c], t * 1e6 / frames / n);
    }

    /* glBufferData between draws: each keeps its own vertices */
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindBuffer(GL_ARRAY_BUFFER, db);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glUniform4f(um, 1, 1, 0, 0);
    for (i = 0; i < 4; i++) {
        float x = i & 1 ? 0 : -1, y = i & 2 ? 0 : -1;
        float q[12] = { x, y, x + 1, y, x, y + 1, x + 1, y, x + 1, y + 1, x, y + 1 };
        memcpy(v, q, sizeof q);
        glUniform4f(uc, i & 1, i >> 1, 1, 1);
        glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_DYNAMIC_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    for (i = 0; i < 4; i++) {
        char what[80];
        glReadPixels(i & 1 ? 48 : 16, i & 2 ? 48 : 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        snprintf(what, sizeof what, "glBufferData between draws, quarter %d: %d,%d,%d", i, px[0], px[1], px[2]);
        check(px[0] == (i & 1) * 255 && px[1] == (i >> 1) * 255 && px[2] == 255, what);
    }

    /* the shadow: depth 0.25 in the left half, 1 in the right; compared
       with 0.5, so the left is in shadow (black) */
    glGenTextures(1, &depth); glGenTextures(1, &colour);
    glBindTexture(GL_TEXTURE_2D, colour);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindTexture(GL_TEXTURE_2D, depth);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, w, h, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colour, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        out("no depth texture framebuffer: the shadow isn't tried\n");
    else {
        glViewport(0, 0, w, h);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, w / 2, h); glClearDepth(0.25); glClear(GL_DEPTH_BUFFER_BIT);
        glScissor(w / 2, 0, w / 2, h); glClearDepth(1); glClear(GL_DEPTH_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, depth);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        p = program("attribute vec2 p; uniform vec4 m; varying vec2 t;\n"
                    "void main() { t = p * 0.5 + 0.5; gl_Position = vec4(p * m.xy + m.zw, 0.0, 1.0); }\n",
                    "uniform sampler2DShadow s; varying vec2 t;\n"
                    "void main() { gl_FragColor = vec4(shadow2D(s, vec3(t, 0.5)).rrr, 1.0); }\n");
        glUseProgram(p);
        um = glGetUniformLocation(p, "m");
        {
            static const float q[12] = { -1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1 };
            glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_STATIC_DRAW);
        }
        glClearColor(0.5f, 0.5f, 0.5f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        for (i = 0; i < 4; i++) {       /* in the four quarters */
            glUniform4f(um, 0.5f, 0.5f, i & 1 ? 0.5f : -0.5f, i & 2 ? 0.5f : -0.5f);
            glDrawArrays(GL_TRIANGLES, 0, 6);
        }
        for (i = 0; i < 4; i++) {
            char what[80];
            int x = i & 1 ? 32 : 0, y = i & 2 ? 48 : 16;
            glReadPixels(x + 6, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
            glReadPixels(x + 26, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px2);
            snprintf(what, sizeof what, "shadow, draw %d of 4: in shadow %d, lit %d", i + 1, px[0], px2[0]);
            check(px[0] == 0 && px2[0] == 255, what);
        }
    }
    check(glGetError() == GL_NO_ERROR, "no GL errors");
    out("%d checks, %d failures: %s\n", checks, failures, failures ? "FAIL" : "ALL PASS");
    OSMesaDestroyContext(ctx);
    return failures != 0;
}
