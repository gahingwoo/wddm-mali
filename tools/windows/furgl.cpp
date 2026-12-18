// SPDX-License-Identifier: GPL-2.0
//
// furgl: a fur-like geometry load, the same as the Linux test it was
// written beside (EGL there, WGL here), so that the G610's tiler heap and
// incremental rendering can be compared on both systems with one load.
// A torus of SEG x SEG quads is drawn as SHELLS shells, each pushed out
// along the normal, blended, into a W x H framebuffer object; one pixel is
// read back each frame, so one frame is in flight at a time.
//
//   furgl.exe [W H SHELLS SEG SECONDS [present|present-nodepth]]
//             defaults 1024 640 40 400 30
//
// present: draw into a W x H window's back buffer and SwapBuffers each
// frame (swap interval 0) instead of the framebuffer object, as a game
// does; still one pixel read back before the swap. present-nodepth: the
// same with a pixel format without depth and no depth test.
//
// Prints the renderer, then fps every 5 s and the average at the end.
// Exit code: 0 done; 2 no context; 3 a shader did not compile or link.
//
#include <windows.h>
#include <GL/gl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "opengl32.lib")

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef unsigned char GLubyte;
typedef unsigned int GLbitfield;
typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
typedef unsigned char GLboolean;

#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_TRIANGLES 0x0004
#define GL_FLOAT 0x1406
#define GL_UNSIGNED_INT 0x1405
#define GL_RGBA 0x1908
#define GL_RGBA8 0x8058
#define GL_DEPTH_COMPONENT24 0x81A6
#define GL_UNSIGNED_BYTE 0x1401
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_STATIC_DRAW 0x88E4
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_DEPTH_TEST 0x0B71
#define GL_BLEND 0x0BE2
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_FALSE 0

#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB 0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x00000001

#define F(ret, name, args) typedef ret(APIENTRY *PFN_##name) args; static PFN_##name name##_;
F(void, glGenFramebuffers, (GLsizei, GLuint *))
F(void, glBindFramebuffer, (GLenum, GLuint))
F(void, glGenRenderbuffers, (GLsizei, GLuint *))
F(void, glBindRenderbuffer, (GLenum, GLuint))
F(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei))
F(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint))
F(void, glGenBuffers, (GLsizei, GLuint *))
F(void, glBindBuffer, (GLenum, GLuint))
F(void, glBufferData, (GLenum, GLsizeiptr, const void *, GLenum))
F(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))
F(void, glEnableVertexAttribArray, (GLuint))
F(void, glGenVertexArrays, (GLsizei, GLuint *))
F(void, glBindVertexArray, (GLuint))
F(GLuint, glCreateShader, (GLenum))
F(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *))
F(void, glCompileShader, (GLuint))
F(void, glGetShaderiv, (GLuint, GLenum, GLint *))
F(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))
F(GLuint, glCreateProgram, (void))
F(void, glAttachShader, (GLuint, GLuint))
F(void, glBindAttribLocation, (GLuint, GLuint, const GLchar *))
F(void, glLinkProgram, (GLuint))
F(void, glGetProgramiv, (GLuint, GLenum, GLint *))
F(void, glUseProgram, (GLuint))
F(GLint, glGetUniformLocation, (GLuint, const GLchar *))
F(void, glUniform1f, (GLint, GLfloat))
F(void, glDepthMask, (GLboolean))
F(void, glBlendFunc, (GLenum, GLenum))
typedef HGLRC(WINAPI *PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int *);

static void *glproc(const char *name)
{
    void *p = (void *)wglGetProcAddress(name);
    if (p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1)
        p = NULL;
    if (!p)
        p = (void *)GetProcAddress(GetModuleHandleA("opengl32.dll"), name);
    return p;
}

static const char *vs =
    "#version 140\nin vec3 p; in vec3 n;\n"
    "uniform float s; uniform float t; out vec3 c;\n"
    "void main(){ vec3 q=p+n*s*0.004; float a=t*0.5; mat3 r=mat3(cos(a),0.,sin(a),0.,1.,0.,-sin(a),0.,cos(a));\n"
    " q=r*q; gl_Position=vec4(q.x*0.6,q.y*0.95,q.z*0.1+0.5,1.); c=abs(n)*(0.3+s/64.);}\n";
static const char *fs = "#version 140\nin vec3 c; out vec4 o; void main(){o=vec4(c,0.3);}\n";

static double now(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

int main(int argc, char **argv)
{
    int W = argc > 1 ? atoi(argv[1]) : 1024, H = argc > 2 ? atoi(argv[2]) : 640;
    int SH = argc > 3 ? atoi(argv[3]) : 40, SEG = argc > 4 ? atoi(argv[4]) : 400;
    double DUR = argc > 5 ? atof(argv[5]) : 30;
    int present = argc > 6 && !strncmp(argv[6], "present", 7);
    int nodepth = argc > 6 && !strcmp(argv[6], "present-nodepth");

    WNDCLASSA wc = {};
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "furgl";
    RegisterClassA(&wc);
    RECT wr = {0, 0, present ? W : 64, present ? H : 64};
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
    HWND w = CreateWindowA("furgl", "furgl", WS_OVERLAPPEDWINDOW | (present ? WS_VISIBLE : 0), 0, 0,
                           wr.right - wr.left, wr.bottom - wr.top, NULL, NULL, wc.hInstance, NULL);
    HDC dc = GetDC(w);
    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = nodepth ? 0 : 24;
    int pf = ChoosePixelFormat(dc, &pfd);
    if (!pf || !SetPixelFormat(dc, pf, &pfd)) {
        printf("no pixel format\n");
        return 2;
    }
    HGLRC rc = wglCreateContext(dc);
    if (!rc || !wglMakeCurrent(dc, rc)) {
        printf("no context\n");
        return 2;
    }
    PFN_wglCreateContextAttribsARB cca = (PFN_wglCreateContextAttribsARB)glproc("wglCreateContextAttribsARB");
    if (cca) {
        static const int at[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 1, 0};
        HGLRC rc2 = cca(dc, NULL, at);
        if (rc2 && wglMakeCurrent(dc, rc2)) {
            wglDeleteContext(rc);
            rc = rc2;
        }
    }
    printf("%s, %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
#define L(name) name##_ = (PFN_##name)glproc(#name); if (!name##_) { printf("no %s\n", #name); return 2; }
    L(glGenFramebuffers) L(glBindFramebuffer) L(glGenRenderbuffers) L(glBindRenderbuffer)
    L(glRenderbufferStorage) L(glFramebufferRenderbuffer) L(glGenBuffers) L(glBindBuffer)
    L(glBufferData) L(glVertexAttribPointer) L(glEnableVertexAttribArray) L(glGenVertexArrays)
    L(glBindVertexArray) L(glCreateShader) L(glShaderSource) L(glCompileShader) L(glGetShaderiv)
    L(glGetShaderInfoLog) L(glCreateProgram) L(glAttachShader) L(glBindAttribLocation)
    L(glLinkProgram) L(glGetProgramiv) L(glUseProgram) L(glGetUniformLocation) L(glUniform1f)
    L(glDepthMask) L(glBlendFunc)

    GLuint fb, rb[2], vao;
    glGenFramebuffers_(1, &fb);
    glBindFramebuffer_(GL_FRAMEBUFFER, fb);
    glGenRenderbuffers_(2, rb);
    glBindRenderbuffer_(GL_RENDERBUFFER, rb[0]);
    glRenderbufferStorage_(GL_RENDERBUFFER, GL_RGBA8, W, H);
    glFramebufferRenderbuffer_(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
    glBindRenderbuffer_(GL_RENDERBUFFER, rb[1]);
    glRenderbufferStorage_(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    glFramebufferRenderbuffer_(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
    if (present) {
        typedef BOOL(WINAPI * PFN_swapint)(int);
        PFN_swapint si = (PFN_swapint)glproc("wglSwapIntervalEXT");
        glBindFramebuffer_(GL_FRAMEBUFFER, 0);
        if (si)
            si(0);
    }
    glGenVertexArrays_(1, &vao);
    glBindVertexArray_(vao);

    int nv = SEG * SEG;
    float *v = (float *)malloc((size_t)nv * 6 * 4);
    for (int i = 0; i < SEG; i++)
        for (int j = 0; j < SEG; j++) {
            float u = i * 6.2831853f / SEG, ww = j * 6.2831853f / SEG;
            float *o = v + (i * SEG + j) * 6;
            o[3] = cosf(ww) * cosf(u); o[4] = sinf(ww); o[5] = cosf(ww) * sinf(u);
            o[0] = (1 + 0.4f * cosf(ww)) * cosf(u); o[1] = 0.4f * sinf(ww); o[2] = (1 + 0.4f * cosf(ww)) * sinf(u);
        }
    int ni = SEG * SEG * 6;
    unsigned *ix = (unsigned *)malloc((size_t)ni * 4), k = 0;
    for (int i = 0; i < SEG; i++)
        for (int j = 0; j < SEG; j++) {
            unsigned a = i * SEG + j, b = ((i + 1) % SEG) * SEG + j;
            unsigned c = ((i + 1) % SEG) * SEG + (j + 1) % SEG, d = i * SEG + (j + 1) % SEG;
            ix[k++] = a; ix[k++] = b; ix[k++] = c; ix[k++] = a; ix[k++] = c; ix[k++] = d;
        }
    GLuint vb, ib;
    glGenBuffers_(1, &vb);
    glBindBuffer_(GL_ARRAY_BUFFER, vb);
    glBufferData_(GL_ARRAY_BUFFER, (GLsizeiptr)nv * 24, v, GL_STATIC_DRAW);
    glGenBuffers_(1, &ib);
    glBindBuffer_(GL_ELEMENT_ARRAY_BUFFER, ib);
    glBufferData_(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)ni * 4, ix, GL_STATIC_DRAW);
    glEnableVertexAttribArray_(0);
    glVertexAttribPointer_(0, 3, GL_FLOAT, 0, 24, 0);
    glEnableVertexAttribArray_(1);
    glVertexAttribPointer_(1, 3, GL_FLOAT, 0, 24, (void *)12);

    GLuint p = glCreateProgram_();
    const char *src[2] = {vs, fs};
    GLenum ty[2] = {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER};
    for (int i = 0; i < 2; i++) {
        GLuint s = glCreateShader_(ty[i]);
        GLint ok = 0;
        glShaderSource_(s, 1, &src[i], NULL);
        glCompileShader_(s);
        glGetShaderiv_(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char l[512];
            glGetShaderInfoLog_(s, 512, NULL, l);
            printf("shader: %s\n", l);
            return 3;
        }
        glAttachShader_(p, s);
    }
    glBindAttribLocation_(p, 0, "p");
    glBindAttribLocation_(p, 1, "n");
    glLinkProgram_(p);
    GLint lk = 0;
    glGetProgramiv_(p, GL_LINK_STATUS, &lk);
    if (!lk) {
        printf("link failed\n");
        return 3;
    }
    glUseProgram_(p);
    GLint us = glGetUniformLocation_(p, "s"), ut = glGetUniformLocation_(p, "t");
    glViewport(0, 0, W, H);
    if (!nodepth)
        glEnable(GL_DEPTH_TEST);
    glDepthMask_(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc_(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    printf("%dx%d shells %d tris/shell %d total tris/frame %.1fM%s\n", W, H, SH, SEG * SEG * 2, SH * SEG * SEG * 2 / 1e6,
           present ? (nodepth ? ", presented, no depth buffer" : ", presented") : "");
    fflush(stdout);

    double t0 = now(), tl = t0, worst = 0, last = t0;
    int fr = 0, frl = 0;
    unsigned char px[4];
    while (now() - t0 < DUR) {
        glClearColor(0, 0, 0, 1);
        glDepthMask_(1);    /* a depth clear is masked by the depth mask */
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glDepthMask_(GL_FALSE);
        glUniform1f_(ut, (float)(now() - t0));
        for (int s = 0; s < SH; s++) {
            glUniform1f_(us, (float)s);
            glDrawElements(GL_TRIANGLES, ni, GL_UNSIGNED_INT, 0);
        }
        glReadPixels(W / 2, H / 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        if (present) {
            MSG m;
            SwapBuffers(dc);
            while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE))
                DispatchMessageA(&m);
        }
        fr++;
        double t = now();
        if (t - last > worst)
            worst = t - last;
        last = t;
        if (t - tl > 5) {
            printf("fps %.1f worst frame %.0f ms px %d,%d,%d\n", (fr - frl) / (t - tl), worst * 1000, px[0], px[1], px[2]);
            fflush(stdout);
            tl = t;
            frl = fr;
            worst = 0;
        }
    }
    printf("frames %d avg fps %.2f\n", fr, fr / (now() - t0));
    return 0;
}
