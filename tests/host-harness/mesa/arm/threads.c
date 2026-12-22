/*
 * threads.c - software contexts drawing in several threads at once, each
 * thread with its own (run by run-arm.sh; needs threads_shim.c, as shim.c's
 * mutexes do nothing). Every thread draws one picture alone first, then
 * both draw at the same time and each frame must be the same as that one.
 *   1. depth-tested textured triangles (the depth-first textured spans)
 *   2. fragment programs through the shader JIT, with more programs than
 *      its cache holds, so that it is emptied while the threads draw
 * Found by a review (22 Dec 2026): 1. had nearly half its pixels wrong.
 * Part of riscos-mesa, MIT licence.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/osmesa.h>

#define W 160
#define H 120
#define PROGS 24        /* a thread; the JIT keeps 32 */

static int shaders, frames;
static pthread_barrier_t turn;
static unsigned int ref[2][W * H], buf[2][W * H];
static int wrong[2];

#define P(t, n) t n = (t) OSMesaGetProcAddress(#n)

static GLuint program(int k)
{
    P(PFNGLCREATESHADERPROC, glCreateShader);
    P(PFNGLSHADERSOURCEPROC, glShaderSource);
    P(PFNGLCOMPILESHADERPROC, glCompileShader);
    P(PFNGLCREATEPROGRAMPROC, glCreateProgram);
    P(PFNGLATTACHSHADERPROC, glAttachShader);
    P(PFNGLLINKPROGRAMPROC, glLinkProgram);
    const char *vs = "varying vec2 v; void main() { v = gl_MultiTexCoord0.xy; gl_Position = ftransform(); }";
    char src[800];
    const char *s = src;
    GLuint a = glCreateShader(GL_VERTEX_SHADER), b = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    int i, n;
    n = sprintf(src, "varying vec2 v; void main() { float a = v.x * %d.5 + v.y; float b = a * a + v.y * 0.25;"
                     " vec3 c = vec3(a, b, a * b) * 0.3;", k % 7 + 1);
    for (i = 0; i <= k % PROGS; i++)            /* (each a different program) */
        n += sprintf(src + n, " c.%s = c.%s * 0.9 + 0.1;", i & 1 ? "xy" : "yz", i & 1 ? "yx" : "zy");
    strcpy(src + n, " gl_FragColor = vec4(fract(c), 1.0); }");
    glShaderSource(a, 1, &vs, NULL);
    glCompileShader(a);
    glShaderSource(b, 1, &s, NULL);
    glCompileShader(b);
    glAttachShader(p, a);
    glAttachShader(p, b);
    glLinkProgram(p);
    return p;
}

static void draw(const GLuint *pr)
{
    P(PFNGLUSEPROGRAMPROC, glUseProgram);
    int i;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    for (i = 0; i < PROGS; i++) {
        const float z = 0.9f - (i * 7 % 24) * 0.07f, o = (i % 5) * 0.1f;
        if (shaders)
            glUseProgram(pr[i]);
        glColor3f(1 - i * 0.03f, 0.4f + i * 0.02f, 1);
        glBegin(GL_TRIANGLES);
        glTexCoord2f(0, 0); glVertex3f(-1 + o, -1, z);
        glTexCoord2f(2, 0); glVertex3f(1, -1 + o, z);
        glTexCoord2f(0, 2); glVertex3f(-0.8f, 1 - o, z);
        glEnd();
    }
    glFinish();
}

static void *thread(void *arg)
{
    const int id = (int) (long) arg;
    const int at[] = { OSMESA_FORMAT, OSMESA_RGBA, OSMESA_DEPTH_BITS, 24, OSMESA_SOFTWARE_RISCOS, 1, 0 };
    static unsigned int tex[64 * 64];
    GLuint t, pr[PROGS];
    OSMesaContext c;
    int i;

    if (id)
        pthread_barrier_wait(&turn);            /* one thread alone first, then the other */
    c = OSMesaCreateContextAttribs(at, NULL);
    OSMesaMakeCurrent(c, buf[id], GL_UNSIGNED_BYTE, W, H);
    glEnable(GL_DEPTH_TEST);
    for (i = 0; i < 4096; i++)
        tex[i] = 0xFF000000u | (i * 2654435761u >> 8);
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    if (shaders)
        for (i = 0; i < PROGS; i++)
            pr[i] = program(i + id * PROGS);
    else
        glEnable(GL_TEXTURE_2D);
    for (i = 0; i < 4; i++)
        draw(pr);
    memcpy(ref[id], buf[id], sizeof ref[id]);
    if (!id)
        pthread_barrier_wait(&turn);
    pthread_barrier_wait(&turn);
    for (i = 0; i < frames; i++) {
        draw(pr);
        wrong[id] += memcmp(buf[id], ref[id], sizeof ref[id]) != 0;
    }
    OSMesaMakeCurrent(NULL, NULL, 0, 0, 0);
    OSMesaDestroyContext(c);
    return NULL;
}

int main(int argc, char **argv)
{
    pthread_attr_t attr;
    pthread_t t[2];
    int bad = 0, i;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8 << 20);
    for (shaders = 0; shaders < 2; shaders++) {
        frames = argc > 1 ? atoi(argv[1]) : shaders ? 40 : 60;
        wrong[0] = wrong[1] = 0;
        pthread_barrier_init(&turn, NULL, 2);
        for (i = 0; i < 2; i++)
            pthread_create(&t[i], &attr, thread, (void *) (long) i);
        for (i = 0; i < 2; i++)
            pthread_join(t[i], NULL);
        printf("%s: %d and %d wrong frames of %d in each of two threads\n",
               shaders ? "shaders" : "textured", wrong[0], wrong[1], frames);
        bad += wrong[0] + wrong[1];
    }
    printf("%s\n", bad ? "FAIL" : "ok");
    return bad != 0;
}
