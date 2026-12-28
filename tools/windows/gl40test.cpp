// SPDX-License-Identifier: GPL-2.0
//
// gl40test: draws with each feature of OpenGL 3.2 to 4.0 and checks the
// result. The expected values are computed here, not taken from a picture.
//
//   Windows: gl40test.exe [system | <path to an opengl32.dll>] [--no-speed]
//            gl40test.exe [...] --info           version, limits, extensions
//            gl40test.exe [...] --demo [seconds] a tessellated ball in a window
//            gl40test.exe [...] --contexts 31|33|40 [--no-pixels]
//            What each way to ask for a context gets, when the driver's version
//            is that one. --no-pixels: nothing draws (CI's emulated GPU)
//            gl40test.exe [...] --dump-tess expected.txt
//            Each step of the tessellation with GEOM_DUMP=file set (u_geom.c),
//            then every step compared with the file another driver wrote.
//            gl40test.exe [...] --godot
//            The calls of Godot 4.8 up to its first frames
//            gl40test.exe [...] --long percent
//            Draws that take a GPU seconds, each with its time. 100: 20 million
//            triangles, a million points, 251 patches of level 64
//   Linux:   gl40test [--no-speed | --info | --dump-tess | --long]
//            (EGL, no window; CI runs this)
//
// One line for each test: PASS, FAIL with what was found, or SKIP when the
// context is too old. Then a few timings, in milliseconds a frame. Exit
// code: the number of failures, 100 without a context.
//
// Built with Mesa's include directory for GL/glcorearb.h.
#ifdef _WIN32
#include <windows.h>
#else
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <time.h>
#endif
#include <GL/glcorearb.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>

#define FUNCS(X)                                                               \
    X(GETSTRING, GetString) X(GETINTEGERV, GetIntegerv) X(GETERROR, GetError)  \
    X(FINISH, Finish) X(CLEARCOLOR, ClearColor) X(CLEAR, Clear)                \
    X(VIEWPORT, Viewport) X(READPIXELS, ReadPixels) X(ENABLE, Enable)          \
    X(DISABLE, Disable) X(BLENDFUNC, BlendFunc) X(BLENDFUNCI, BlendFunci)      \
    X(DRAWARRAYS, DrawArrays) X(DRAWARRAYSINSTANCED, DrawArraysInstanced)      \
    X(DRAWARRAYSINDIRECT, DrawArraysIndirect)                                  \
    X(CREATESHADER, CreateShader) X(SHADERSOURCE, ShaderSource)                \
    X(COMPILESHADER, CompileShader) X(GETSHADERIV, GetShaderiv)                \
    X(GETSHADERINFOLOG, GetShaderInfoLog) X(CREATEPROGRAM, CreateProgram)      \
    X(ATTACHSHADER, AttachShader) X(DELETESHADER, DeleteShader)                \
    X(LINKPROGRAM, LinkProgram) X(GETPROGRAMIV, GetProgramiv)                  \
    X(GETPROGRAMINFOLOG, GetProgramInfoLog) X(USEPROGRAM, UseProgram)          \
    X(GETUNIFORMLOCATION, GetUniformLocation) X(UNIFORM1I, Uniform1i)          \
    X(UNIFORM1D, Uniform1d)                                                    \
    X(TRANSFORMFEEDBACKVARYINGS, TransformFeedbackVaryings)                    \
    X(BEGINTRANSFORMFEEDBACK, BeginTransformFeedback)                          \
    X(ENDTRANSFORMFEEDBACK, EndTransformFeedback)                              \
    X(PAUSETRANSFORMFEEDBACK, PauseTransformFeedback)                          \
    X(RESUMETRANSFORMFEEDBACK, ResumeTransformFeedback)                        \
    X(GENTRANSFORMFEEDBACKS, GenTransformFeedbacks)                            \
    X(BINDTRANSFORMFEEDBACK, BindTransformFeedback)                            \
    X(DRAWTRANSFORMFEEDBACK, DrawTransformFeedback)                            \
    X(BINDBUFFERBASE, BindBufferBase) X(GENBUFFERS, GenBuffers)                \
    X(BINDBUFFER, BindBuffer) X(BUFFERDATA, BufferData)                        \
    X(GETBUFFERSUBDATA, GetBufferSubData)                                      \
    X(GENVERTEXARRAYS, GenVertexArrays) X(BINDVERTEXARRAY, BindVertexArray)    \
    X(VERTEXATTRIBPOINTER, VertexAttribPointer)                                \
    X(ENABLEVERTEXATTRIBARRAY, EnableVertexAttribArray)                        \
    X(DISABLEVERTEXATTRIBARRAY, DisableVertexAttribArray)                      \
    X(VERTEXATTRIBDIVISOR, VertexAttribDivisor)                                \
    X(GENQUERIES, GenQueries) X(BEGINQUERY, BeginQuery) X(ENDQUERY, EndQuery)  \
    X(BEGINQUERYINDEXED, BeginQueryIndexed)                                    \
    X(ENDQUERYINDEXED, EndQueryIndexed)                                        \
    X(GETQUERYOBJECTUIV, GetQueryObjectuiv)                                    \
    X(GETQUERYOBJECTUI64V, GetQueryObjectui64v)                                \
    X(GENTEXTURES, GenTextures) X(BINDTEXTURE, BindTexture)                    \
    X(TEXIMAGE2D, TexImage2D) X(TEXIMAGE3D, TexImage3D)                        \
    X(TEXIMAGE2DMULTISAMPLE, TexImage2DMultisample)                            \
    X(TEXPARAMETERI, TexParameteri) X(GENERATEMIPMAP, GenerateMipmap)          \
    X(GENFRAMEBUFFERS, GenFramebuffers) X(BINDFRAMEBUFFER, BindFramebuffer)    \
    X(FRAMEBUFFERTEXTURE, FramebufferTexture)                                  \
    X(FRAMEBUFFERTEXTURE2D, FramebufferTexture2D)                              \
    X(FRAMEBUFFERTEXTURELAYER, FramebufferTextureLayer)                        \
    X(DRAWBUFFERS, DrawBuffers)                                                \
    X(CHECKFRAMEBUFFERSTATUS, CheckFramebufferStatus)                          \
    X(PATCHPARAMETERI, PatchParameteri) X(MINSAMPLESHADING, MinSampleShading)  \
    X(GETSUBROUTINEINDEX, GetSubroutineIndex)                                  \
    X(UNIFORMSUBROUTINESUIV, UniformSubroutinesuiv)                            \
    X(PROVOKINGVERTEX, ProvokingVertex) X(POLYGONMODE, PolygonMode)            \
    X(CULLFACE, CullFace) X(VIEWPORTINDEXEDF, ViewportIndexedf)                \
    X(GETSTRINGI, GetStringi) X(GETFLOATV, GetFloatv) X(UNIFORM1F, Uniform1f)

#define DECLARE(T, n) static PFNGL##T##PROC gl##n;
FUNCS(DECLARE)

typedef void (*anyproc)(void);
static anyproc glproc(const char *name);
static bool speed = true;
static const char *dump_tess;
static int fails, passes, skips, version;

enum { S = 64 };
static GLuint fbo, fbotex, vao;
static uint8_t px[S * S * 4];

static double now_ms()
{
#ifdef _WIN32
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return 1000.0 * (double)t.QuadPart / (double)f.QuadPart;
#else
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
#endif
}

static char why[600];
static bool bad(const char *f, ...)
{
    va_list a;
    va_start(a, f);
    vsnprintf(why, sizeof why, f, a);
    va_end(a);
    return false;
}

// ---- Helpers --------------------------------------------------------------

struct Stage {
    GLenum type;
    const char *src;
};

static GLuint program(const char *glsl, std::initializer_list<Stage> stages,
                      const char *const *xfb = NULL, int nxfb = 0,
                      GLenum mode = GL_INTERLEAVED_ATTRIBS)
{
    GLuint p = glCreateProgram();
    for (const Stage &st : stages) {
        GLuint s = glCreateShader(st.type);
        const char *src[2] = {glsl, st.src};
        glShaderSource(s, 2, src, NULL);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[400] = "";
            glGetShaderInfoLog(s, sizeof log, NULL, log);
            bad("shader 0x%x does not compile: %s", st.type, log);
            return 0;
        }
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    if (nxfb)
        glTransformFeedbackVaryings(p, nxfb, xfb, mode);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[400] = "";
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        bad("the program does not link: %s", log);
        return 0;
    }
    glUseProgram(p);
    return p;
}

#define G150 "#version 150\n"
#define G330 "#version 330\n"
#define G400 "#version 400\n"
#define STAGES(...) {__VA_ARGS__}

static void target()
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, S, S);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void read()
{
    glReadPixels(0, 0, S, S, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

static bool is(int x, int y, int r, int g, int b, int tol = 2)
{
    const uint8_t *p = px + (y * S + x) * 4;
    if (abs(p[0] - r) <= tol && abs(p[1] - g) <= tol && abs(p[2] - b) <= tol)
        return true;
    return bad("pixel %d,%d is %d %d %d, expected %d %d %d", x, y, p[0], p[1], p[2], r, g, b);
}

static GLuint buffer(GLenum t, size_t size, const void *data)
{
    GLuint b;
    glGenBuffers(1, &b);
    glBindBuffer(t, b);
    glBufferData(t, (GLsizeiptr)size, data, GL_STATIC_DRAW);
    return b;
}

static GLuint query_result(GLuint q)
{
    GLuint v = 0;
    glGetQueryObjectuiv(q, GL_QUERY_RESULT, &v);
    return v;
}

// A triangle over the whole viewport from gl_VertexID, no vertex buffer.
static const char VS_FULL[] =
    "out vec2 uv; void main() { uv = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0;"
    " gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0); }";
static const char FS_COLOR[] = "in vec3 c; out vec4 o; void main() { o = vec4(c, 1.0); }";

static bool extension(const char *name)
{
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++)
        if (strcmp((const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i), name) == 0)
            return true;
    return false;
}

// The least that each version lets an implementation have, from the tables of
// the specifications of OpenGL 3.2, 3.3 and 4.0.
static const struct {
    int version;
    GLenum what;
    const char *name;
    int least;
} limits[] = {
#define L(v, n, l) {v, GL_##n, #n, l},
    L(32, MAX_TEXTURE_SIZE, 1024) L(32, MAX_3D_TEXTURE_SIZE, 256)
    L(32, MAX_ARRAY_TEXTURE_LAYERS, 256) L(32, MAX_CUBE_MAP_TEXTURE_SIZE, 1024)
    L(32, MAX_TEXTURE_BUFFER_SIZE, 65536) L(32, MAX_RECTANGLE_TEXTURE_SIZE, 1024)
    L(32, MAX_RENDERBUFFER_SIZE, 1024) L(32, MAX_DRAW_BUFFERS, 8)
    L(32, MAX_COLOR_ATTACHMENTS, 8) L(32, MAX_CLIP_DISTANCES, 8)
    L(32, MAX_VERTEX_ATTRIBS, 16) L(32, MAX_VERTEX_UNIFORM_COMPONENTS, 1024)
    L(32, MAX_VERTEX_UNIFORM_BLOCKS, 12) L(32, MAX_VERTEX_OUTPUT_COMPONENTS, 64)
    L(32, MAX_VERTEX_TEXTURE_IMAGE_UNITS, 16)
    L(32, MAX_GEOMETRY_UNIFORM_BLOCKS, 12) L(32, MAX_GEOMETRY_INPUT_COMPONENTS, 64)
    L(32, MAX_GEOMETRY_OUTPUT_COMPONENTS, 128) L(32, MAX_GEOMETRY_OUTPUT_VERTICES, 256)
    L(32, MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS, 1024)
    L(32, MAX_GEOMETRY_TEXTURE_IMAGE_UNITS, 16)
    L(32, MAX_FRAGMENT_UNIFORM_COMPONENTS, 1024) L(32, MAX_FRAGMENT_UNIFORM_BLOCKS, 12)
    L(32, MAX_FRAGMENT_INPUT_COMPONENTS, 128) L(32, MAX_TEXTURE_IMAGE_UNITS, 16)
    L(32, MAX_COMBINED_TEXTURE_IMAGE_UNITS, 48) L(32, MAX_UNIFORM_BUFFER_BINDINGS, 36)
    L(32, MAX_UNIFORM_BLOCK_SIZE, 16384) L(32, MAX_COMBINED_UNIFORM_BLOCKS, 36)
    L(32, MAX_VARYING_COMPONENTS, 60) L(32, MAX_SAMPLE_MASK_WORDS, 1)
    L(32, MAX_SAMPLES, 4) L(32, MAX_COLOR_TEXTURE_SAMPLES, 1)
    L(32, MAX_DEPTH_TEXTURE_SAMPLES, 1) L(32, MAX_INTEGER_SAMPLES, 1)
    L(32, MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS, 64)
    L(32, MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS, 4)
    L(32, MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS, 4)
    L(33, MAX_DUAL_SOURCE_DRAW_BUFFERS, 1)
    L(40, MAX_TESS_GEN_LEVEL, 64) L(40, MAX_PATCH_VERTICES, 32)
    L(40, MAX_TESS_CONTROL_UNIFORM_COMPONENTS, 1024)
    L(40, MAX_TESS_CONTROL_TEXTURE_IMAGE_UNITS, 16)
    L(40, MAX_TESS_CONTROL_OUTPUT_COMPONENTS, 128) L(40, MAX_TESS_PATCH_COMPONENTS, 120)
    L(40, MAX_TESS_CONTROL_TOTAL_OUTPUT_COMPONENTS, 4096)
    L(40, MAX_TESS_CONTROL_INPUT_COMPONENTS, 128) L(40, MAX_TESS_CONTROL_UNIFORM_BLOCKS, 12)
    L(40, MAX_TESS_EVALUATION_UNIFORM_COMPONENTS, 1024)
    L(40, MAX_TESS_EVALUATION_TEXTURE_IMAGE_UNITS, 16)
    L(40, MAX_TESS_EVALUATION_OUTPUT_COMPONENTS, 128)
    L(40, MAX_TESS_EVALUATION_INPUT_COMPONENTS, 128)
    L(40, MAX_TESS_EVALUATION_UNIFORM_BLOCKS, 12)
    L(40, MAX_COMBINED_TEXTURE_IMAGE_UNITS, 80) L(40, MAX_UNIFORM_BUFFER_BINDINGS, 60)
    L(40, MAX_COMBINED_UNIFORM_BLOCKS, 60) L(40, MAX_GEOMETRY_SHADER_INVOCATIONS, 32)
    L(40, MAX_VERTEX_STREAMS, 4) L(40, MAX_TRANSFORM_FEEDBACK_BUFFERS, 4)
    L(40, MAX_PROGRAM_TEXTURE_GATHER_OFFSET, 7) L(40, FRAGMENT_INTERPOLATION_OFFSET_BITS, 4)
#undef L
};

static bool t_limits()
{
    char w[sizeof why] = "";
    for (const auto &l : limits) {
        GLint v = -1;
        if (version < l.version)
            continue;
        glGetIntegerv(l.what, &v);
        if (v < l.least)
            snprintf(w + strlen(w), sizeof w - strlen(w), "%s is %d, at least %d is asked for. ", l.name, v, l.least);
    }
    if (version >= 40) {
        GLfloat lo = 0, hi = 0;
        GLint off = 0;
        glGetFloatv(GL_MIN_FRAGMENT_INTERPOLATION_OFFSET, &lo);
        glGetFloatv(GL_MAX_FRAGMENT_INTERPOLATION_OFFSET, &hi);
        glGetIntegerv(GL_MIN_PROGRAM_TEXTURE_GATHER_OFFSET, &off);
        if (lo > -0.5f || hi < 0.4375f || off > -8)
            snprintf(w + strlen(w), sizeof w - strlen(w), "interpolation offsets %g to %g, gather offset from %d", lo, hi, off);
    }
    return !w[0] || bad("%.599s", w);
}

// What Mesa asks for each version (compute_version), by its extensions
static const struct {
    int version;
    const char *name;
} wanted[] = {
    {32, "GL_ARB_depth_clamp"}, {32, "GL_ARB_draw_elements_base_vertex"}, {32, "GL_ARB_fragment_coord_conventions"},
    {32, "GL_ARB_provoking_vertex"}, {32, "GL_ARB_seamless_cube_map"}, {32, "GL_ARB_sync"},
    {32, "GL_ARB_texture_multisample"}, {32, "GL_ARB_vertex_array_bgra"},
    {33, "GL_ARB_blend_func_extended"}, {33, "GL_ARB_explicit_attrib_location"}, {33, "GL_ARB_instanced_arrays"},
    {33, "GL_ARB_occlusion_query2"}, {33, "GL_ARB_sampler_objects"}, {33, "GL_ARB_shader_bit_encoding"},
    {33, "GL_ARB_texture_rgb10_a2ui"}, {33, "GL_ARB_texture_swizzle"}, {33, "GL_ARB_timer_query"},
    {33, "GL_ARB_vertex_type_2_10_10_10_rev"},
    {40, "GL_ARB_draw_buffers_blend"}, {40, "GL_ARB_draw_indirect"}, {40, "GL_ARB_gpu_shader5"},
    {40, "GL_ARB_gpu_shader_fp64"}, {40, "GL_ARB_sample_shading"}, {40, "GL_ARB_shader_subroutine"},
    {40, "GL_ARB_tessellation_shader"}, {40, "GL_ARB_texture_buffer_object_rgb32"},
    {40, "GL_ARB_texture_cube_map_array"}, {40, "GL_ARB_texture_gather"}, {40, "GL_ARB_texture_query_lod"},
    {40, "GL_ARB_transform_feedback2"}, {40, "GL_ARB_transform_feedback3"},
    {41, "GL_ARB_viewport_array"}, {41, "GL_ARB_vertex_attrib_64bit"}, {41, "GL_ARB_ES2_compatibility"},
    {41, "GL_ARB_get_program_binary"}, {41, "GL_ARB_separate_shader_objects"},
    {41, "GL_ARB_shader_precision"},
};

static void info()
{
    printf("GL_SHADING_LANGUAGE_VERSION: %s\n", (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));
    for (const auto &w : wanted)
        printf("  %d.%d %-40s %s\n", w.version / 10, w.version % 10, w.name, extension(w.name) ? "yes" : "NO");
    for (const auto &l : limits) {
        GLint v = -1;
        while (glGetError() != GL_NO_ERROR)
            ;
        glGetIntegerv(l.what, &v);
        if (glGetError() == GL_NO_ERROR)
            printf("  %d.%d %-50s %10d  (at least %d)\n", l.version / 10, l.version % 10, l.name, v, l.least);
    }
}

// ---- 3.2 ------------------------------------------------------------------

// Four points, a quad of its own colour in each quarter from the GS.
static const char VS_POINTS[] =
    "out vec3 vc; void main() { vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1);"
    " vc = vec3(p, 1.0 - p.x); gl_Position = vec4(p - 0.5, 0.0, 1.0); }";
static const char GS_QUAD[] =
    "layout(points) in; layout(triangle_strip, max_vertices = 4) out;"
    "in vec3 vc[]; out vec3 c;"
    "void main() { for (int i = 0; i < 4; i++) { c = vc[0];"
    " gl_Position = gl_in[0].gl_Position + vec4(vec2(i & 1, i >> 1) * 0.8 - 0.4, 0.0, 0.0);"
    " EmitVertex(); } EndPrimitive(); }";

static bool quads_ok()
{
    read();
    return is(16, 16, 0, 0, 255) && is(48, 16, 255, 0, 0) && is(16, 48, 0, 255, 255) &&
           is(48, 48, 255, 255, 0) && is(1, 1, 0, 0, 0) && is(32, 32, 0, 0, 0);
}

static bool t_gs()
{
    if (!program(G150, STAGES({GL_VERTEX_SHADER, VS_POINTS}, {GL_GEOMETRY_SHADER, GS_QUAD}, {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    target();
    glDrawArrays(GL_POINTS, 0, 4);
    return quads_ok();
}

// The number of emitted vertices depends on the input, and two strips each.
static bool t_gs_dynamic()
{
    if (!program(G150, STAGES({GL_VERTEX_SHADER, "flat out int n; void main() { n = gl_VertexID; gl_Position = vec4(0.0); }"},
        {GL_GEOMETRY_SHADER,
         "layout(points) in; layout(triangle_strip, max_vertices = 32) out;"
         "flat in int n[]; out vec3 c;"
         "void main() { for (int s = 0; s < n[0]; s++) { for (int i = 0; i < 4; i++) {"
         " c = vec3(1.0, float(s) / 8.0, 0.0);"
         " gl_Position = vec4((vec2(n[0] - 1, s) + vec2(i & 1, i >> 1)) / 4.0 - 1.0, 0.0, 1.0); EmitVertex(); }"
         " EndPrimitive(); } }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    target();
    GLuint q;
    glGenQueries(1, &q);
    glBeginQuery(GL_PRIMITIVES_GENERATED, q);
    glDrawArrays(GL_POINTS, 0, 9);
    glEndQuery(GL_PRIMITIVES_GENERATED);
    read();
    for (int col = 0; col < 8; col++)
        for (int row = 0; row < 8; row++)
            if (row <= col ? !is(col * 8 + 4, row * 8 + 4, 255, row * 255 / 8, 0) : !is(col * 8 + 4, row * 8 + 4, 0, 0, 0))
                return false;
    // Point n draws n strips of two triangles: 2 * (1 + 2 + ... + 8).
    GLuint n = query_result(q);
    return n == 72 || bad("PRIMITIVES_GENERATED is %u, expected 72", n);
}

static bool t_layered()
{
    if (!program(G150, STAGES({GL_VERTEX_SHADER, "void main() { gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) * 4.0 - 1.0, 0.0, 1.0); }"},
        {GL_GEOMETRY_SHADER,
         "layout(triangles) in; layout(triangle_strip, max_vertices = 12) out; out vec3 c;"
         "void main() { for (int l = 0; l < 4; l++) { for (int i = 0; i < 3; i++) {"
         " c = vec3(l & 1, l >> 1, 0.5); gl_Layer = l; gl_Position = gl_in[i].gl_Position; EmitVertex(); }"
         " EndPrimitive(); } }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    GLuint t, f;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D_ARRAY, t);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, S, S, 5, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE)
        return bad("a layered framebuffer is incomplete (0x%x)", st);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    for (int l = 0; l < 5; l++) {
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0, l);
        read();
        bool ok = l < 4 ? is(20, 20, (l & 1) * 255, (l >> 1) * 255, 128) : is(20, 20, 0, 0, 255);
        if (!ok) {
            char w[sizeof why];
            snprintf(w, sizeof w, "%s", why);
            return bad("layer %d: %.250s", l, w);
        }
    }
    return true;
}

static bool t_multisample_tex()
{
    // Sample shading comes with 4.0; here the edge of a triangle must cover
    // some samples of a pixel and not others.
    GLuint t, f;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t);
    glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, S, S, GL_TRUE);
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, t, 0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!program(G150, STAGES({GL_VERTEX_SHADER, "void main() { gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0 - 1.0, 0.0, 1.0); }"},
        {GL_FRAGMENT_SHADER, "out vec4 o; void main() { o = vec4(1.0); }"})))
        return false;
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!program(G150, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "uniform sampler2DMS t; out vec4 o; void main() { ivec2 p = ivec2(gl_FragCoord.xy); float s = 0.0;"
         " for (int i = 0; i < 4; i++) s += texelFetch(t, p, i).x; o = vec4(s / 4.0, 0.0, 0.0, 1.0); }"})))
        return false;
    target();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    read();
    if (!is(10, 10, 255, 0, 0) || !is(60, 60, 0, 0, 0))
        return false;
    int e = px[(31 * S + 32) * 4];
    return (e > 20 && e < 235) || bad("the edge pixel is %d, expected a partly covered one", e);
}

static int lit(int x0, int y0, int x1, int y1)
{
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            n += px[(y * S + x) * 4] > 40;
    return n;
}

// Lines and points instead of filled triangles, with and without the stages
// that make triangles, and with one side culled.
static bool t_polygon_mode()
{
    static const char VS_TRI[] = "void main() { vec2 p[3] = vec2[3](vec2(-0.75, -0.75), vec2(0.75, -0.75), vec2(-0.75, 0.75));"
                                 " gl_Position = vec4(p[gl_VertexID], 0.0, 1.0); }";
    static const char FS_WHITE[] = "out vec4 o; void main() { o = vec4(1.0); }";
    for (int gs = 0; gs < 2; gs++) {
        GLuint p = gs ? program(G150, STAGES({GL_VERTEX_SHADER, VS_TRI},
                                             {GL_GEOMETRY_SHADER, "layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;"
                                              "void main() { for (int i = 0; i < 3; i++) { gl_Position = gl_in[i].gl_Position; EmitVertex(); } }"},
                                             {GL_FRAGMENT_SHADER, FS_WHITE}))
                      : program(G150, STAGES({GL_VERTEX_SHADER, VS_TRI}, {GL_FRAGMENT_SHADER, FS_WHITE}));
        if (!p)
            return false;
        for (int mode = 0; mode < 4; mode++) {
            glPolygonMode(GL_FRONT_AND_BACK, mode == 0 ? GL_FILL : mode == 2 ? GL_POINT : GL_LINE);
            if (mode == 3)
                glEnable(GL_CULL_FACE); // the front, which this triangle shows
            glCullFace(GL_FRONT);
            target();
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glDisable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            read();
            // The triangle covers 48 x 48 / 2 pixels from (8, 8), its outline
            // about 3 x 48, its corners one each.
            int n = lit(0, 0, S, S), in = lit(12, 12, 28, 28);
            static const int lo[] = {1050, 120, 1, 0}, hi[] = {1250, 200, 12, 0};
            if (n < lo[mode] || n > hi[mode] || in != (mode == 0 ? 256 : 0))
                return bad("%s, %s: %d pixels, %d of 256 in the middle", gs ? "geometry shader" : "vertex shader",
                           mode == 0 ? "filled" : mode == 1 ? "lines" : mode == 2 ? "points" : "lines, culled", n, in);
        }
    }
    return true;
}

static bool t_viewports()
{
    if (!extension("GL_ARB_viewport_array"))
        return bad("no GL_ARB_viewport_array, which 4.1 asks for");
    if (!program(G150 "#extension GL_ARB_viewport_array : require\n", STAGES({GL_VERTEX_SHADER, "void main() { gl_Position = vec4(0.0); }"},
        {GL_GEOMETRY_SHADER, "layout(points) in; layout(triangle_strip, max_vertices = 16) out; out vec3 c;"
         "void main() { for (int v = 0; v < 4; v++) { for (int i = 0; i < 4; i++) { gl_ViewportIndex = v; c = vec3(v & 1, v >> 1, 1.0);"
         " gl_Position = vec4(vec2(i & 1, i >> 1) * 2.0 - 1.0, 0.0, 1.0); EmitVertex(); } EndPrimitive(); } }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    target();
    for (int v = 0; v < 4; v++)
        glViewportIndexedf((GLuint)v, (GLfloat)(v & 1) * 32 + 4, (GLfloat)(v >> 1) * 32 + 4, 24, 24);
    glDrawArrays(GL_POINTS, 0, 1);
    glViewport(0, 0, S, S);
    read();
    return is(16, 16, 0, 0, 255) && is(48, 16, 255, 0, 255) && is(16, 48, 0, 255, 255) && is(48, 48, 255, 255, 255) &&
           is(32, 32, 0, 0, 0) && is(1, 1, 0, 0, 0);
}

// ---- 3.3 ------------------------------------------------------------------

static bool t_dual_source()
{
    if (!program(G330, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "layout(location = 0, index = 0) out vec4 a; layout(location = 0, index = 1) out vec4 b;"
         "void main() { a = vec4(0.5, 0.5, 0.5, 1.0); b = vec4(1.0, 0.0, 0.5, 1.0); }"})))
        return false;
    target();
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC1_COLOR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_BLEND);
    read();
    return is(32, 32, 128, 255, 255);
}

static bool t_timer()
{
    if (!program(G330, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "in vec2 uv; out vec4 o; void main() { vec2 z = uv; for (int i = 0; i < 400; i++) z = sin(z.yx * 3.1 + 0.3); o = vec4(z, 0.0, 1.0); }"})))
        return false;
    target();
    GLuint q;
    glGenQueries(1, &q);
    double t = now_ms();
    glBeginQuery(GL_TIME_ELAPSED, q);
    for (int i = 0; i < 8; i++)
        glDrawArrays(GL_TRIANGLES, 0, 3);
    glEndQuery(GL_TIME_ELAPSED);
    GLuint64 ns = 0;
    glGetQueryObjectui64v(q, GL_QUERY_RESULT, &ns);
    t = now_ms() - t;
    printf("  (GL_TIME_ELAPSED %.3f ms, the CPU waited %.3f ms)\n", (double)ns / 1e6, t);
    return (ns > 0 && (double)ns / 1e6 < t + 1.0) || bad("elapsed %llu ns in %.3f ms", (unsigned long long)ns, t);
}

static bool t_flat_provoking()
{
    if (!program(G330, STAGES({GL_VERTEX_SHADER, "flat out vec3 c; void main() { c = vec3(gl_VertexID == 0, gl_VertexID == 1, gl_VertexID == 2);"
         " gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) * 4.0 - 1.0, 0.0, 1.0); }"},
        {GL_FRAGMENT_SHADER, "flat in vec3 c; out vec4 o; void main() { o = vec4(c, 1.0); }"})))
        return false;
    target();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    read();
    if (!is(32, 32, 0, 0, 255))
        return false;
    glProvokingVertex(GL_FIRST_VERTEX_CONVENTION);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glProvokingVertex(GL_LAST_VERTEX_CONVENTION);
    read();
    return is(32, 32, 255, 0, 0);
}

static bool t_xfb()
{
    static const char *v[] = {"a", "b"};
    if (!program(G330, STAGES({GL_VERTEX_SHADER, "out float a; out vec2 b; void main() { a = float(gl_VertexID); b = vec2(gl_InstanceID, a * 0.5); gl_Position = vec4(0.0); }"}), v, 2))
        return false;
    GLuint b = buffer(GL_TRANSFORM_FEEDBACK_BUFFER, 3 * 4 * 10, NULL), q;
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b);
    glGenQueries(1, &q);
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q);
    glBeginTransformFeedback(GL_POINTS);
    glDrawArraysInstanced(GL_POINTS, 0, 4, 3); // 12 points, room for 10
    glEndTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
    glDisable(GL_RASTERIZER_DISCARD);
    float r[30] = {0};
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof r, r);
    for (int i = 0; i < 10; i++)
        if (r[i * 3] != i % 4 || r[i * 3 + 1] != i / 4 || r[i * 3 + 2] != (i % 4) * 0.5f)
            return bad("record %d is %g %g %g", i, r[i * 3], r[i * 3 + 1], r[i * 3 + 2]);
    GLuint n = query_result(q);
    return n == 10 || bad("PRIMITIVES_WRITTEN is %u, expected 10", n);
}

// 4096 instances, a point each: a long draw comes in pieces, and neither
// gl_InstanceID nor the attributes that go by it may show where they begin.
static bool t_instances()
{
    static uint8_t one[4096], third[1366];
    for (int i = 0; i < 4096; i++)
        one[i] = (uint8_t)(i * 7);
    for (int i = 0; i < 1366; i++)
        third[i] = (uint8_t)(i * 5);
    if (!program(G330, STAGES({GL_VERTEX_SHADER,
        "layout(location = 0) in float one; layout(location = 1) in float third; out vec3 c;"
        "void main() { c = vec3(one, third, float((gl_InstanceID >> 4) & 255) / 255.0); gl_PointSize = 1.0;"
        " gl_Position = vec4((vec2(gl_InstanceID & 63, gl_InstanceID >> 6) + 0.5) / 32.0 - 1.0, 0.0, 1.0); }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    buffer(GL_ARRAY_BUFFER, sizeof one, one);
    glVertexAttribPointer(0, 1, GL_UNSIGNED_BYTE, GL_TRUE, 1, NULL);
    glVertexAttribDivisor(0, 1);
    buffer(GL_ARRAY_BUFFER, sizeof third, third);
    glVertexAttribPointer(1, 1, GL_UNSIGNED_BYTE, GL_TRUE, 1, NULL);
    glVertexAttribDivisor(1, 3);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    target();
    glDrawArraysInstanced(GL_POINTS, 0, 1, 4096);
    for (GLuint i = 0; i < 2; i++) {
        glDisableVertexAttribArray(i);
        glVertexAttribDivisor(i, 0);
    }
    read();
    for (int i = 0; i < 4096; i++)
        if (!is(i & 63, i >> 6, one[i], third[i / 3], (i >> 4) & 255, 1))
            return false;
    return true;
}

// 6400 triangles on 64 pixels, a hundred on each: the last one shows.
static bool t_order()
{
    if (!program(G330, STAGES({GL_VERTEX_SHADER,
        "out vec3 c; void main() { int t = gl_VertexID / 3, k = gl_VertexID % 3; c = vec3(float(t / 64) / 255.0, float(t % 64) / 255.0, 1.0);"
        " vec2 p = vec2(float(t % 64) + (k == 1 ? 1.1 : 0.1), k == 2 ? 1.1 : 0.1);"
        " gl_Position = vec4(p / 32.0 - 1.0, 0.0, 1.0); }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    target();
    glDrawArrays(GL_TRIANGLES, 0, 19200);
    read();
    for (int i = 0; i < 64; i++)
        if (!is(i, 0, 99, i, 255, 1))
            return false;
    return is(5, 1, 0, 0, 0);
}

// ---- 4.0 ------------------------------------------------------------------

static const char VS_PATCH[] =
    "void main() { gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) - 0.5, 0.0, 1.0); }";
static const char TES_QUAD[] =
    "vec4 at(vec2 p) { return mix(mix(gl_in[0].gl_Position, gl_in[1].gl_Position, p.x),"
    " mix(gl_in[2].gl_Position, gl_in[3].gl_Position, p.x), p.y); }";

// How many triangles the tessellator makes, by OpenGL's own rules.
static bool tess_count(const char *layout, const char *levels, GLuint expect, const char *what)
{
    char tcs[900], tes[900];
    snprintf(tcs, sizeof tcs,
             "layout(vertices = 4) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; %s }", levels);
    snprintf(tes, sizeof tes, "layout(%s) in; %s out vec3 c; void main() { c = vec3(1.0); gl_Position = at(gl_TessCoord.xy); }", layout, TES_QUAD);
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_PATCH}, {GL_TESS_CONTROL_SHADER, tcs}, {GL_TESS_EVALUATION_SHADER, tes}, {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    GLuint q;
    glGenQueries(1, &q);
    target();
    glBeginQuery(GL_PRIMITIVES_GENERATED, q);
    glDrawArrays(GL_PATCHES, 0, 4);
    glEndQuery(GL_PRIMITIVES_GENERATED);
    GLuint n = query_result(q);
    return n == expect || bad("%s: %u primitives, expected %u", what, n, expect);
}

#define LV(o, i) "gl_TessLevelOuter = float[4](" o "); gl_TessLevelInner = float[2](" i ");"
static bool t_tess_counts()
{
    glPatchParameteri(GL_PATCH_VERTICES, 4);
    return tess_count("quads, equal_spacing", LV("4.0, 4.0, 4.0, 4.0", "4.0, 4.0"), 32, "quads 4") &&
           tess_count("quads, equal_spacing", LV("1.0, 1.0, 1.0, 1.0", "1.0, 1.0"), 2, "quads 1") &&
           tess_count("quads, fractional_even_spacing", LV("64.0, 64.0, 64.0, 64.0", "64.0, 64.0"), 8192, "quads 64") &&
           tess_count("quads, equal_spacing", LV("0.0, 1.0, 1.0, 1.0", "1.0, 1.0"), 0, "a culled patch") &&
           tess_count("triangles, equal_spacing", LV("3.0, 3.0, 3.0, 0.0", "3.0, 0.0"), 13, "triangles 3") &&
           tess_count("triangles, fractional_odd_spacing", LV("1.0, 1.0, 1.0, 0.0", "1.0, 0.0"), 1, "triangles 1") &&
           tess_count("isolines, equal_spacing", LV("3.0, 5.0, 0.0, 0.0", "0.0, 0.0"), 15, "isolines 3 x 5") &&
           tess_count("quads, equal_spacing, point_mode", LV("2.0, 2.0, 2.0, 2.0", "2.0, 2.0"), 9, "points 2");
}

// Uneven levels: every pixel of the quad is covered exactly once.
static bool t_tess_cover()
{
    static const char *spacing[] = {"equal_spacing", "fractional_even_spacing", "fractional_odd_spacing"};
    glPatchParameteri(GL_PATCH_VERTICES, 4);
    for (int s = 0; s < 3; s++) {
        char tes[900];
        snprintf(tes, sizeof tes, "layout(quads, %s, ccw) in; %s patch in vec3 pc; out vec3 c; void main() { c = pc; gl_Position = at(gl_TessCoord.xy); }",
                 spacing[s], TES_QUAD);
        if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_PATCH},
            {GL_TESS_CONTROL_SHADER,
             "layout(vertices = 4) out; patch out vec3 pc; out float v[];"
             "void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;"
             " v[gl_InvocationID] = 0.125 * float(gl_InvocationID); barrier();"
             " if (gl_InvocationID == 0) { pc = vec3(v[0] + v[1] + v[2] + v[3], 0.25, 0.0);" // 0.75: from all four after the barrier
             LV("2.3, 5.7, 3.1, 7.9", "4.2, 6.6") " } }"},
            {GL_TESS_EVALUATION_SHADER, tes}, {GL_FRAGMENT_SHADER, "in vec3 c; out vec4 o; void main() { o = vec4(c * 0.25, 1.0); }"})))
            return false;
        target();
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE); // twice covered would be twice as bright
        glDrawArrays(GL_PATCHES, 0, 4);
        glDisable(GL_BLEND);
        read();
        for (int y = 0; y < S; y++)
            for (int x = 0; x < S; x++) {
                bool in = x >= 16 && x < 48 && y >= 16 && y < 48;
                if (!is(x, y, in ? 48 : 0, in ? 16 : 0, 0, 2)) {
                    char w[sizeof why];
                    snprintf(w, sizeof w, "%s", why);
                    return bad("%s: %.250s", spacing[s], w);
                }
            }
    }
    return true;
}

// A driver may read the size of a draw on the CPU while a query runs.
static bool t_tess_query()
{
    glPatchParameteri(GL_PATCH_VERTICES, 4);
    char tes[900];
    snprintf(tes, sizeof tes, "layout(quads, equal_spacing, ccw) in; %s out vec3 c; void main() { c = vec3(1.0); gl_Position = at(gl_TessCoord.xy); }", TES_QUAD);
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_PATCH},
        {GL_TESS_CONTROL_SHADER, "layout(vertices = 4) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; "
         LV("3.0, 3.0, 3.0, 3.0", "3.0, 3.0") " }"},
        {GL_TESS_EVALUATION_SHADER, tes}, {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    GLuint q;
    glGenQueries(1, &q);
    target();
    glBeginQuery(GL_SAMPLES_PASSED, q);
    glDrawArrays(GL_PATCHES, 0, 4);
    glEndQuery(GL_SAMPLES_PASSED);
    const GLuint n = query_result(q);
    read();
    return n == 1024 ? is(32, 32, 255, 255, 255) : bad("%u samples, expected 1024", n);
}

// Vertex, tessellation, geometry and capture together.
static bool t_tess_gs_xfb()
{
    static const char *v[] = {"area"};
    glPatchParameteri(GL_PATCH_VERTICES, 4);
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_PATCH},
        {GL_TESS_CONTROL_SHADER, "layout(vertices = 4) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;"
         LV("5.0, 3.0, 4.0, 7.0", "6.0, 2.0") " }"},
        {GL_TESS_EVALUATION_SHADER, "layout(quads, equal_spacing, ccw) in; vec4 at(vec2 p) { return mix(mix(gl_in[0].gl_Position, gl_in[1].gl_Position, p.x),"
         " mix(gl_in[2].gl_Position, gl_in[3].gl_Position, p.x), p.y); } void main() { gl_Position = at(gl_TessCoord.xy); }"},
        {GL_GEOMETRY_SHADER, "layout(triangles) in; layout(points, max_vertices = 1) out; out float area;"
         "void main() { vec2 a = gl_in[1].gl_Position.xy - gl_in[0].gl_Position.xy, b = gl_in[2].gl_Position.xy - gl_in[0].gl_Position.xy;"
         " area = 0.5 * (a.x * b.y - a.y * b.x); gl_Position = vec4(0.0); EmitVertex(); }"}), v, 1))
        return false;
    static float r[4096];
    GLuint b = buffer(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof r, NULL), q;
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b);
    glGenQueries(1, &q);
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q);
    glBeginTransformFeedback(GL_POINTS);
    glDrawArrays(GL_PATCHES, 0, 4);
    glEndTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
    glDisable(GL_RASTERIZER_DISCARD);
    GLuint n = query_result(q);
    if (n == 0 || n > 4096)
        return bad("%u triangles", n);
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, (GLsizeiptr)(n * 4), r);
    double sum = 0;
    for (GLuint i = 0; i < n; i++) {
        if (r[i] < -1e-6f)
            return bad("triangle %u of %u is turned the wrong way (area %g)", i, n, r[i]);
        sum += r[i];
    }
    return fabs(sum - 1.0) < 1e-3 || bad("the %u triangles have an area of %g, expected 1", n, sum);
}

static bool t_gs_instances_streams()
{
    static const char *v[] = {"a", "gl_NextBuffer", "b"};
    if (!program(G400, STAGES({GL_VERTEX_SHADER, "flat out int id; void main() { id = gl_VertexID; gl_Position = vec4(0.0); }"},
        {GL_GEOMETRY_SHADER, "layout(points, invocations = 3) in; layout(points, max_vertices = 3) out; flat in int id[];"
         "layout(stream = 0) out float a; layout(stream = 1) out float b;"
         "void main() { a = float(id[0] * 10 + gl_InvocationID); EmitStreamVertex(0);"
         " for (int i = 0; i < 2; i++) { b = float(id[0] * 100 + gl_InvocationID * 10 + i); EmitStreamVertex(1); } }"}), v, 3))
        return false;
    GLuint b0 = buffer(GL_TRANSFORM_FEEDBACK_BUFFER, 4 * 12, NULL), b1 = buffer(GL_TRANSFORM_FEEDBACK_BUFFER, 4 * 24, NULL), q[2], x;
    glGenTransformFeedbacks(1, &x);
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, x);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b0);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 1, b1);
    glGenQueries(2, q);
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 0, q[0]);
    glBeginQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 1, q[1]);
    glBeginTransformFeedback(GL_POINTS);
    glDrawArrays(GL_POINTS, 0, 2);
    glPauseTransformFeedback();
    glDrawArrays(GL_POINTS, 0, 4); // not captured
    glResumeTransformFeedback();
    glDrawArrays(GL_POINTS, 2, 2);
    glEndTransformFeedback();
    glEndQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 1);
    glEndQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 0);
    glDisable(GL_RASTERIZER_DISCARD);
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
    float a[12] = {0}, b[24] = {0};
    glBindBuffer(GL_ARRAY_BUFFER, b0);
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof a, a);
    glBindBuffer(GL_ARRAY_BUFFER, b1);
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof b, b);
    GLuint n0 = query_result(q[0]), n1 = query_result(q[1]);
    if (n0 != 12 || n1 != 24)
        return bad("%u and %u points captured, expected 12 and 24", n0, n1);
    for (int i = 0; i < 12; i++)
        if (a[i] != i / 3 * 10 + i % 3)
            return bad("stream 0, point %d is %g", i, a[i]);
    for (int i = 0; i < 24; i++)
        if (b[i] != i / 6 * 100 + i / 2 % 3 * 10 + i % 2)
            return bad("stream 1, point %d is %g", i, b[i]);

    // And the captured count drives a draw.
    if (!program(G400, STAGES({GL_VERTEX_SHADER, "layout(location = 0) in float a; out vec3 c; void main() { c = vec3(1.0);"
         " gl_Position = vec4(-1.0 + (a + 0.5) * 2.0 / 64.0, -1.0 + 1.0 / 64.0, 0.0, 1.0); }"}, {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    target();
    glBindBuffer(GL_ARRAY_BUFFER, b0);
    glVertexAttribPointer(0, 1, GL_FLOAT, GL_FALSE, 4, NULL);
    glEnableVertexAttribArray(0);
    glDrawTransformFeedback(GL_POINTS, x);
    glDisableVertexAttribArray(0);
    read();
    for (int i = 0; i < 64; i++) {
        int want = i < 40 && i % 10 < 3 ? 255 : 0;
        if (!is(i, 0, want, want, want))
            return false;
    }
    return true;
}

static bool t_indirect()
{
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_POINTS}, {GL_GEOMETRY_SHADER, GS_QUAD}, {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    static const GLuint cmd[] = {99, 99, 4, 1, 0, 0};
    buffer(GL_DRAW_INDIRECT_BUFFER, sizeof cmd, cmd);
    target();
    glDrawArraysIndirect(GL_POINTS, (const void *)8);
    return quads_ok();
}

static bool t_fp64()
{
    // 1 + 2^-40 is 1 in single precision: the difference shows doubles.
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "uniform double e; uniform double t; out vec4 o; void main() { double a = 1.0lf + e; double d = (a - 1.0lf) / e;"
         " double q = sqrt(t); double f = fma(q, q, -t) / 1e-15lf; double g = double(int(gl_FragCoord.x)) / 64.0lf;"
         " o = vec4(float(d) * 0.5, abs(f) < 1.0lf ? 1.0 : 0.0, float(floor(g * 4.0lf)) / 4.0, 1.0); }"})))
        return false;
    GLint cur = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &cur);
    glUniform1d(glGetUniformLocation((GLuint)cur, "e"), 1.0 / 1099511627776.0);
    glUniform1d(glGetUniformLocation((GLuint)cur, "t"), 2.0);
    target();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    read();
    return is(4, 32, 128, 255, 0) && is(20, 32, 128, 255, 64) && is(60, 32, 128, 255, 191);
}

static bool t_sample_shading()
{
    GLuint t, f;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t);
    glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, S, S, GL_TRUE);
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, t, 0);
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL}, {GL_FRAGMENT_SHADER, "out vec4 o; void main() { o = vec4(float(gl_SampleID) / 3.0, 0.0, 0.0, 1.0); }"})))
        return false;
    glEnable(GL_SAMPLE_SHADING);
    glMinSampleShading(1.0f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_SAMPLE_SHADING);
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "uniform sampler2DMS t; out vec4 o; void main() { ivec2 p = ivec2(gl_FragCoord.xy);"
         " o = vec4(texelFetch(t, p, p.x & 3).x, 0.0, 0.0, 1.0); }"})))
        return false;
    target();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    read();
    return is(20, 20, 0, 0, 0) && is(21, 20, 85, 0, 0) && is(22, 20, 170, 0, 0) && is(23, 20, 255, 0, 0);
}

static bool t_cube_array()
{
    uint8_t d[12 * 4 * 4];
    for (int i = 0; i < 12 * 4; i++) {
        d[i * 4] = (uint8_t)(i / 4 * 20);
        d[i * 4 + 1] = (uint8_t)(i / 24 * 255);
        d[i * 4 + 2] = 0;
        d[i * 4 + 3] = 255;
    }
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, t);
    glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_RGBA8, 2, 2, 12, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "uniform samplerCubeArray t; out vec4 o; void main() { int l = gl_FragCoord.x < 32.0 ? 0 : 1; float y = gl_FragCoord.y;"
         " vec3 d = y < 16.0 ? vec3(1, 0.1, 0.1) : y < 32.0 ? vec3(-1, 0.1, 0.1) : y < 48.0 ? vec3(0.1, 0.1, 1) : vec3(0.1, 0.1, -1);"
         " o = textureLod(t, vec4(d, float(l)), 0.0); }"})))
        return false;
    target();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    read();
    return is(8, 8, 0, 0, 0) && is(8, 24, 20, 0, 0) && is(8, 40, 80, 0, 0) && is(8, 56, 100, 0, 0) &&
           is(40, 8, 120, 255, 0) && is(40, 56, 220, 255, 0);
}

static bool t_subroutine()
{
    GLuint p = program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "subroutine vec3 pick(float x); subroutine uniform pick f;"
         "subroutine(pick) vec3 red(float x) { return vec3(x, 0.0, 0.0); } subroutine(pick) vec3 green(float x) { return vec3(0.0, x, 0.0); }"
         "out vec4 o; void main() { o = vec4(f(1.0), 1.0); }"}));
    if (!p)
        return false;
    static const char *n[] = {"red", "green"};
    for (int i = 0; i < 2; i++) {
        GLuint idx = glGetSubroutineIndex(p, GL_FRAGMENT_SHADER, n[i]);
        glUniformSubroutinesuiv(GL_FRAGMENT_SHADER, 1, &idx);
        target();
        glDrawArrays(GL_TRIANGLES, 0, 3);
        read();
        if (!is(32, 32, i ? 0 : 255, i ? 255 : 0, 0))
            return false;
    }
    return true;
}

static bool t_gpu_shader5()
{
    uint8_t d[8 * 8 * 4];
    for (int i = 0; i < 64; i++) {
        d[i * 4] = (uint8_t)(i * 4);
        d[i * 4 + 1] = (uint8_t)(255 - i * 4);
        d[i * 4 + 2] = 0;
        d[i * 4 + 3] = 255;
    }
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    // The footprint of a gather at the corner of texels 2,3 is 2..3 x 3..4.
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "uniform sampler2D t; uniform int u; out vec4 o;"
         "void main() { vec4 g = textureGather(t, vec2(3.0, 4.0) / 8.0, 1); const ivec2 off[4] = ivec2[4](ivec2(-1, 0), ivec2(0, 0), ivec2(1, 0), ivec2(0, 1));"
         " vec4 h = textureGatherOffsets(t, vec2(3.0, 4.0) / 8.0, off, 0); vec4 want = vec4(34, 35, 27, 26) * 4.0 / 255.0, wanh = vec4(25, 26, 27, 34) * 4.0 / 255.0;"
         " bool a = all(lessThan(abs(1.0 - g - want), vec4(0.01))), b = all(lessThan(abs(h - wanh), vec4(0.01)));"
         " bool c = bitfieldExtract(u, 4, 4) == -1 && bitfieldReverse(1) == int(0x80000000) && bitCount(u) == 6 && findMSB(u) == 9 && ldexp(1.5, u - 754) == 6.0;"
         " o = vec4(a, b, c, 1.0); }"})))
        return false;
    GLint cur = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &cur);
    glUniform1i(glGetUniformLocation((GLuint)cur, "u"), 0x2F4); // 756
    target();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    read();
    return is(32, 32, 255, 255, 255);
}

static bool t_query_lod()
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glGenerateMipmap(GL_TEXTURE_2D);
    // uv goes from 0 to 1 over 64 pixels: 4 texels a pixel, level 2.
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "in vec2 uv; uniform sampler2D t; out vec4 o; void main() { vec2 l = textureQueryLod(t, uv);"
         " o = vec4(l / 8.0, textureQueryLod(t, uv * 0.01).x / 8.0, 1.0); }"})))
        return false;
    target();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    read();
    return is(32, 32, 64, 64, 0, 4);
}

static bool t_blend_per_target()
{
    GLuint t[2], f;
    glGenTextures(2, t);
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    for (int i = 0; i < 2; i++) {
        glBindTexture(GL_TEXTURE_2D, t[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, S, S, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glFramebufferTexture2D(GL_FRAMEBUFFER, (GLenum)(GL_COLOR_ATTACHMENT0 + i), GL_TEXTURE_2D, t[i], 0);
    }
    static const GLenum bufs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, bufs);
    glClearColor(0.25f, 0.25f, 0.25f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL},
        {GL_FRAGMENT_SHADER, "layout(location = 0) out vec4 a; layout(location = 1) out vec4 b; void main() { a = vec4(0.5); b = vec4(0.5); }"})))
        return false;
    glEnable(GL_BLEND);
    glBlendFunci(0, GL_ONE, GL_ONE);
    glBlendFunci(1, GL_ZERO, GL_SRC_COLOR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ZERO);
    read();
    if (!is(32, 32, 191, 191, 191, 3))
        return false;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[1], 0);
    read();
    return is(32, 32, 32, 32, 32, 3);
}

// ---- The demo -------------------------------------------------------------

// A ball from the eight triangles of an octahedron: the control shader sets
// how fine, the evaluation shader makes it round and wavy, the geometry shader
// gives each triangle its edges.
static GLuint demo_program()
{
    return program(G400, STAGES({GL_VERTEX_SHADER,
         "const vec3 p[6] = vec3[6](vec3(1, 0, 0), vec3(-1, 0, 0), vec3(0, 1, 0), vec3(0, -1, 0), vec3(0, 0, 1), vec3(0, 0, -1));"
         "const int n[24] = int[24](0, 2, 4, 2, 1, 4, 1, 3, 4, 3, 0, 4, 2, 0, 5, 1, 2, 5, 3, 1, 5, 0, 3, 5);"
         "void main() { gl_Position = vec4(p[n[gl_VertexID]], 1.0); }"},
        {GL_TESS_CONTROL_SHADER,
         "layout(vertices = 3) out; uniform float level;"
         "void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;"
         " gl_TessLevelOuter = float[4](level, level, level, level); gl_TessLevelInner = float[2](level, level); }"},
        {GL_TESS_EVALUATION_SHADER,
         "layout(triangles, fractional_odd_spacing, ccw) in; uniform float time, aspect; out vec3 normal_e;"
         "void main() { vec3 q = normalize(gl_TessCoord.x * gl_in[0].gl_Position.xyz + gl_TessCoord.y * gl_in[1].gl_Position.xyz"
         " + gl_TessCoord.z * gl_in[2].gl_Position.xyz);"
         " float h = 1.0 + 0.06 * sin(9.0 * q.x + time * 2.0) * sin(9.0 * q.y) * sin(9.0 * q.z);"
         " float a = time * 0.6, b = 0.5; mat3 r = mat3(1, 0, 0, 0, cos(b), sin(b), 0, -sin(b), cos(b)) * mat3(cos(a), 0, -sin(a), 0, 1, 0, sin(a), 0, cos(a));"
         " vec3 w = r * q * h; normal_e = r * q; gl_Position = vec4(w.x * 0.8 / aspect, w.y * 0.8, -w.z * 0.5, 1.0); }"},
        {GL_GEOMETRY_SHADER,
         "layout(triangles) in; layout(triangle_strip, max_vertices = 3) out; in vec3 normal_e[]; out vec3 n, edge;"
         "void main() { for (int i = 0; i < 3; i++) { n = normal_e[i]; edge = vec3(i == 0, i == 1, i == 2);"
         " gl_Position = gl_in[i].gl_Position; EmitVertex(); } }"},
        {GL_FRAGMENT_SHADER,
         "in vec3 n, edge; out vec4 o; void main() { vec3 m = normalize(n); float l = 0.25 + 0.75 * max(dot(m, normalize(vec3(0.4, 0.6, 0.7))), 0.0);"
         " vec3 e = edge / max(fwidth(edge), vec3(1e-5)); float line = clamp(min(e.x, min(e.y, e.z)), 0.0, 1.0);"
         " o = vec4(mix(vec3(1.0), (0.5 + 0.5 * m) * l + 0.1, 0.35 + 0.65 * line), 1.0); }"}));
}

static void demo_draw(GLuint p, float time, float level, float aspect)
{
    glUseProgram(p);
    glUniform1f(glGetUniformLocation(p, "time"), time);
    glUniform1f(glGetUniformLocation(p, "level"), level);
    glUniform1f(glGetUniformLocation(p, "aspect"), aspect);
    glPatchParameteri(GL_PATCH_VERTICES, 3);
    glEnable(GL_CULL_FACE); // only the near half, so no depth buffer is needed
    glDrawArrays(GL_PATCHES, 0, 24);
    glDisable(GL_CULL_FACE);
}

static bool t_demo()
{
    GLuint p = demo_program();
    if (!p)
        return false;
    static const float levels[] = {5, 23.5f, 64};
    for (float level : levels) {
        target();
        demo_draw(p, 1.0f, level, 1.0f);
        read();
        // Everything well inside the ball is covered, nothing outside
        for (int y = 0; y < S; y++)
            for (int x = 0; x < S; x++) {
                double r = hypot(x - 31.5, y - 31.5) / 32;
                const uint8_t *c = px + (y * S + x) * 4;
                bool on = c[0] + c[1] + c[2] > 0;
                if ((r < 0.62 && !on) || (r > 0.9 && on))
                    return bad("level %g: pixel %d,%d is %s", level, x, y, on ? "drawn" : "a hole");
            }
    }
    return true;
}

// ---- Speed ----------------------------------------------------------------

static void frames(const char *what, GLenum mode, int count, int instances)
{
    int n = 0;
    glDrawArraysInstanced(mode, 0, count, instances);
    glFinish();
    double t = now_ms(), e;
    do {
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArraysInstanced(mode, 0, count, instances);
        glFinish();
        n++;
        e = now_ms() - t;
    } while (e < 1500 && n < 500);
    printf("SPEED %-44s %8.2f ms a frame\n", what, e / n);
}

static void t_speed()
{
    target();
    static const char VS[] = "void main() { int i = gl_VertexID / 3 + gl_InstanceID * 1000; int k = gl_VertexID % 3;"
                             " gl_Position = vec4((vec2(i % 200, i / 200 % 200) + vec2(k & 1, k >> 1)) / 100.0 - 1.0, 0.0, 1.0); }";
    static const char FS[] = "out vec4 o; void main() { o = vec4(1.0); }";
    if (program(G150, STAGES({GL_VERTEX_SHADER, VS}, {GL_FRAGMENT_SHADER, FS})))
        frames("40000 triangles, vertex shader only", GL_TRIANGLES, 3000, 40);
    if (program(G150, STAGES({GL_VERTEX_SHADER, VS},
        {GL_GEOMETRY_SHADER, "layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;"
         "void main() { for (int i = 0; i < 3; i++) { gl_Position = gl_in[i].gl_Position; EmitVertex(); } }"},
        {GL_FRAGMENT_SHADER, FS})))
        frames("40000 triangles through a geometry shader", GL_TRIANGLES, 3000, 40);
    if (version >= 40) {
        glPatchParameteri(GL_PATCH_VERTICES, 4);
        if (program(G400, STAGES({GL_VERTEX_SHADER, "void main() { int i = gl_VertexID / 4 + gl_InstanceID * 25; int k = gl_VertexID % 4;"
             " gl_Position = vec4((vec2(i % 10, i / 10) + vec2(k & 1, k >> 1)) / 5.0 - 1.0, 0.0, 1.0); }"},
            {GL_TESS_CONTROL_SHADER, "layout(vertices = 4) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; "
             LV("14.0, 14.0, 14.0, 14.0", "14.0, 14.0") " }"},
            {GL_TESS_EVALUATION_SHADER, "layout(quads) in; void main() { vec2 p = gl_TessCoord.xy; gl_Position = mix(mix(gl_in[0].gl_Position, gl_in[1].gl_Position, p.x),"
             " mix(gl_in[2].gl_Position, gl_in[3].gl_Position, p.x), p.y); }"},
            {GL_FRAGMENT_SHADER, FS})))
            frames("100 patches to 39200 triangles", GL_PATCHES, 100, 4);
        static const char *body = "in vec2 uv; out vec4 o; void main() { T x = T(uv.x), y = T(uv.y); for (int i = 0; i < 16; i++) { T z = x * x - y * y + T(0.3); y = x * y * T(2.0) + T(0.1); x = z; } o = vec4(float(x), float(y), 0.0, 1.0); }";
        char s[700];
        for (int d = 0; d < 2; d++) {
            snprintf(s, sizeof s, "#define T %s\n%s", d ? "double" : "float", body);
            if (program(G400, STAGES({GL_VERTEX_SHADER, VS_FULL}, {GL_FRAGMENT_SHADER, s})))
                frames(d ? "64 x 64 pixels, 16 steps in double" : "64 x 64 pixels, 16 steps in float", GL_TRIANGLES, 3, 1);
        }
    }
}

// ---- Tessellation step by step ---------------------------------------------

static void note(const char *what, const float *v, int n, int columns)
{
    FILE *f = fopen(getenv("GEOM_DUMP"), "a");
    if (!f)
        return;
    fprintf(f, "== %s", what);
    for (int i = 0; i < n; i++) {
        if (i % columns == 0)
            fprintf(f, "\n%5d:", i / columns);
        fprintf(f, " %.6g", v[i]);
    }
    fprintf(f, "\n");
    fclose(f);
}

// Draws with capture and notes what was captured
static void captured(const char *what, GLenum mode, GLenum out, int count, int columns)
{
    static float r[60000];
    memset(r, 0, sizeof r);
    GLuint b = buffer(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof r, NULL), q;
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b);
    glGenQueries(1, &q);
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q);
    glBeginTransformFeedback(out);
    glDrawArrays(mode, 0, count);
    glEndTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
    glDisable(GL_RASTERIZER_DISCARD);
    int n = (int)query_result(q) * (out == GL_TRIANGLES ? 3 : 1) * columns;
    if (n > (int)(sizeof r / sizeof r[0]))
        n = (int)(sizeof r / sizeof r[0]);
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, (GLsizeiptr)(n * 4), r);
    note(what, r, n, columns);
}

static bool dump_all()
{
    static const char *arithmetic[] = {"v"};
    static const char VS_ARITHMETIC[] =
        "uniform float scale; out vec4 v; void main() { uint i = uint(gl_VertexID) * 13107u; float f = float(i);"
        " v = vec4(f, f * (1.0 / 65536.0), f * scale, f * 0.5); gl_Position = vec4(0.0); }";
    GLuint p = program(G400, STAGES({GL_VERTEX_SHADER, VS_ARITHMETIC}), arithmetic, 1);
    if (!p)
        return false;
    glUniform1f(glGetUniformLocation(p, "scale"), 1.0f / 65536.0f);
    captured("arithmetic: n, n / 65536 by a constant, by a uniform, n / 2", GL_POINTS, GL_POINTS, 6, 4);

    static const char VS3[] =
        "void main() { int k = gl_VertexID % 3; gl_Position = vec4(k == 1 ? 0.5 : -0.5, k == 2 ? 0.5 : -0.5, float(gl_VertexID / 3), 1.0); }";
    static const char *v[] = {"at", "gl_Position"};
    for (int domain = 0; domain < 2; domain++)
        for (int level : {1, 2, 4, 5}) {
            const int n = domain ? 3 : 4;
            char tcs[700], tes[700], what[100];
            snprintf(tcs, sizeof tcs, "layout(vertices = %d) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;"
                     " gl_TessLevelOuter = float[4](%d.0, %d.0, %d.0, %d.0); gl_TessLevelInner = float[2](%d.0, %d.0); }",
                     n, level, level, level, level, level, level);
            snprintf(tes, sizeof tes, domain
                     ? "layout(triangles, equal_spacing, ccw) in; out vec4 at; void main() { at = vec4(gl_TessCoord, float(gl_PrimitiveID));"
                       " gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position; }"
                     : "layout(quads, equal_spacing, ccw) in; out vec4 at; void main() { vec2 p = gl_TessCoord.xy; at = vec4(gl_TessCoord, float(gl_PrimitiveID));"
                       " gl_Position = mix(mix(gl_in[0].gl_Position, gl_in[1].gl_Position, p.x), mix(gl_in[2].gl_Position, gl_in[3].gl_Position, p.x), p.y); }");
            if (!program(G400, STAGES({GL_VERTEX_SHADER, domain ? VS3 : VS_PATCH}, {GL_TESS_CONTROL_SHADER, tcs}, {GL_TESS_EVALUATION_SHADER, tes}), v, 2))
                return false;
            glPatchParameteri(GL_PATCH_VERTICES, n);
            snprintf(what, sizeof what, "%s, level %d: gl_TessCoord, patch, position, captured", domain ? "triangle" : "quad", level);
            captured(what, GL_PATCHES, GL_TRIANGLES, n, 8);
        }

    // What each invocation of the control shader knows: two patches of three
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS3},
        {GL_TESS_CONTROL_SHADER, "layout(vertices = 3) out; void main() { gl_out[gl_InvocationID].gl_Position ="
         " vec4(float(gl_InvocationID), float(gl_PrimitiveID), gl_in[gl_InvocationID].gl_Position.xy);"
         " gl_TessLevelOuter = float[4](1.0, 1.0, 1.0, 1.0); gl_TessLevelInner = float[2](1.0, 1.0); }"},
        {GL_TESS_EVALUATION_SHADER, "layout(triangles, ccw) in; out vec4 at; void main() { at = gl_in[1].gl_Position;"
         " gl_Position = gl_in[2].gl_Position; }"}), v, 2))
        return false;
    glPatchParameteri(GL_PATCH_VERTICES, 3);
    captured("ids: points 1 and 2 of each patch as invocation, patch, x, y, captured", GL_PATCHES, GL_TRIANGLES, 6, 8);

    // Without capture the evaluation shader is the vertex shader of the draw
    if (!program(G400, STAGES({GL_VERTEX_SHADER, VS_PATCH},
        {GL_TESS_CONTROL_SHADER, "layout(vertices = 4) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;"
         LV("4.0, 4.0, 4.0, 4.0", "4.0, 4.0") " }"},
        {GL_TESS_EVALUATION_SHADER, "layout(quads, equal_spacing, ccw) in; out vec3 c; void main() { vec2 p = gl_TessCoord.xy; c = vec3(p, 1.0);"
         " gl_Position = mix(mix(gl_in[0].gl_Position, gl_in[1].gl_Position, p.x), mix(gl_in[2].gl_Position, gl_in[3].gl_Position, p.x), p.y); }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})))
        return false;
    glPatchParameteri(GL_PATCH_VERTICES, 4);
    target();
    glDrawArrays(GL_PATCHES, 0, 4);
    read();
    float some[64];
    for (int i = 0; i < 64; i++)
        some[i] = px[((i / 8 * 8 + 4) * S + i % 8 * 8 + 4) * 4 + 2];
    note("drawn: blue of every 8th pixel", some, 64, 8);
    GLenum e = glGetError();
    return e == 0 || bad("GL error 0x%x", e);
}

// Two dumps, step by step. Numbers may differ by rounding. Where the points of
// each patch begin goes by which patch came first, so there only the sum counts.
static int compare_dumps(const char *got, const char *expected)
{
    FILE *a = fopen(got, "r"), *b = fopen(expected, "r");
    if (!a || !b) {
        printf("FAIL %s cannot be read\n", a ? expected : got);
        return 1;
    }
    static char la[4096], lb[4096], step[300], first_a[300], first_b[300];
    int lines = 0, wrong = 0, steps = 0, bad_steps = 0;
    double sum = 0;
    bool more = true;
    while (more) {
        char *ra = fgets(la, sizeof la, a), *rb = fgets(lb, sizeof lb, b);
        la[ra ? strcspn(la, "\r\n") : 0] = 0;
        lb[rb ? strcspn(lb, "\r\n") : 0] = 0;
        more = ra || rb;
        if (!more || strncmp(lb, "== ", 3) == 0) {
            if (sum != 0 && !wrong++) {
                snprintf(first_a, sizeof first_a, "other places");
                snprintf(first_b, sizeof first_b, "the same in any order");
            }
            sum = 0;
            if (steps) {
                printf("%s %s: %d lines", wrong ? "DIFF" : "SAME", step + 3, lines);
                if (wrong)
                    printf(", %d wrong, the first\n       is  %s\n       not %s", wrong, first_a, first_b);
                printf("\n");
                bad_steps += wrong != 0;
            }
            snprintf(step, sizeof step, "%.290s", lb);
            steps++;
            lines = wrong = 0;
            if (more && strcmp(la, lb) != 0) {
                printf("DIFF the dumps go apart: \"%.200s\", expected \"%.200s\"\n", la, lb);
                bad_steps++;
                break;
            }
            continue;
        }
        lines++;
        if (strstr(step, "first point of each patch") && strchr(la, ':') && strchr(lb, ':')) {
            sum += atof(strchr(la, ':') + 1) - atof(strchr(lb, ':') + 1);
            continue;
        }
        bool same = true;
        char *x = la, *y = lb;
        while (same && (*x || *y)) {
            char *ex, *ey;
            double vx = strtod(x, &ex), vy = strtod(y, &ey);
            if (ex == x || ey == y) {
                same = *x == *y;
                x += *x != 0;
                y += *y != 0;
            } else {
                same = fabs(vx - vy) <= 1e-4 + 1e-5 * fabs(vy);
                x = ex;
                y = ey;
            }
        }
        if (!same && !wrong++) {
            snprintf(first_a, sizeof first_a, "%.290s", la);
            snprintf(first_b, sizeof first_b, "%.290s", lb);
        }
    }
    fclose(a);
    fclose(b);
    printf("%d steps, %d differ\n", steps, bad_steps);
    return bad_steps ? 1 : 0;
}

// ---- Long work ------------------------------------------------------------

// --long: draws that take a GPU seconds. Windows resets one that needs more
// than two for a single submission. Each primitive covers one pixel, so the
// samples counted say whether all were drawn, and once.
static bool long_draw(const char *what, GLuint p, GLenum mode, int count, int instances, uint64_t expect)
{
    if (!p) {
        printf("FAIL %s: %s\n", what, why);
        return false;
    }
    while (glGetError() != GL_NO_ERROR)
        ;
    target();
    glFinish();
    GLuint q;
    GLuint64 n = 0;
    glGenQueries(1, &q);
    const double t = now_ms();
    glBeginQuery(GL_SAMPLES_PASSED, q);
    glDrawArraysInstanced(mode, 0, count, instances);
    glEndQuery(GL_SAMPLES_PASSED);
    glGetQueryObjectui64v(q, GL_QUERY_RESULT, &n);
    const double ms = now_ms() - t;
    const GLenum e = glGetError();
    const bool ok = n == expect && e == GL_NO_ERROR;
    printf("%s %-44s %8.1f ms, %llu samples, expected %llu, GL error 0x%x\n", ok ? "PASS" : "FAIL", what, ms,
           (unsigned long long)n, (unsigned long long)expect, e);
    return ok;
}

static int run_long(int percent)
{
    // A triangle on the centre of pixel t, less than a pixel large. A loop
    // makes the shader as long as an application's.
#define SMALL "vec4 small(int t, int k) { t &= 4095; float s = 0.0; for (int i = 0; i < 16; i++) s += sin(float(t + i));" \
              " return vec4((vec2(t & 63, t >> 6) + 0.5 + vec2(k == 1 ? 0.6 : -0.4, k == 2 ? 0.6 : -0.4)) / 32.0 - 1.0, s * 1e-9, 1.0); }"
    const int instances = 200 * percent, points = 10000 * percent, patches = percent * 5 / 2 + 1;
    int fails = 0;
    fails += !long_draw("instances of 1000 triangles", program(G330, STAGES(
        {GL_VERTEX_SHADER, "out vec3 c; " SMALL " void main() { c = vec3(1.0); gl_Position = small(gl_InstanceID * 1000 + gl_VertexID / 3, gl_VertexID % 3); }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})), GL_TRIANGLES, 3000, instances, (uint64_t)instances * 1000);
    fails += !long_draw("one draw of as many triangles", program(G330, STAGES(
        {GL_VERTEX_SHADER, "out vec3 c; " SMALL " void main() { c = vec3(1.0); gl_Position = small(gl_VertexID / 3, gl_VertexID % 3); }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})), GL_TRIANGLES, instances * 3000, 1, (uint64_t)instances * 1000);
    fails += !long_draw("a geometry shader that drops every other", program(G330, STAGES(
        {GL_VERTEX_SHADER, "flat out int id; void main() { id = gl_VertexID; gl_Position = vec4(0.0); }"},
        {GL_GEOMETRY_SHADER, "layout(points) in; layout(triangle_strip, max_vertices = 3) out; flat in int id[]; out vec3 c; " SMALL
         " void main() { if ((id[0] & 1) == 0) for (int k = 0; k < 3; k++) { c = vec3(1.0); gl_Position = small(id[0], k); EmitVertex(); } }"},
        {GL_FRAGMENT_SHADER, FS_COLOR})), GL_POINTS, points, 1, (uint64_t)points / 2);
    if (version >= 40) {
        glPatchParameteri(GL_PATCH_VERTICES, 4);
        fails += !long_draw("patches of level 64", program(G400, STAGES(
            {GL_VERTEX_SHADER, "void main() { gl_Position = vec4(vec2(gl_VertexID & 1, (gl_VertexID >> 1) & 1) * 2.0 - 1.0, 0.0, 1.0); }"},
            {GL_TESS_CONTROL_SHADER, "layout(vertices = 4) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; "
             "gl_TessLevelOuter = float[4](64.0, 64.0, 64.0, 64.0); gl_TessLevelInner = float[2](64.0, 64.0); }"},
            {GL_TESS_EVALUATION_SHADER, "layout(quads, equal_spacing, ccw) in; out vec3 c; vec4 at(vec2 p) { return mix(mix(gl_in[0].gl_Position, gl_in[1].gl_Position, p.x),"
             " mix(gl_in[2].gl_Position, gl_in[3].gl_Position, p.x), p.y); } void main() { c = vec3(1.0); gl_Position = at(gl_TessCoord.xy); }"},
            {GL_FRAGMENT_SHADER, FS_COLOR})), GL_PATCHES, patches * 4, 1, (uint64_t)patches * S * S);
    }
    printf("LONG %d percent: %d failed\n", percent, fails);
    return fails;
}

// ---- The list -------------------------------------------------------------

static const struct {
    int version;
    const char *name;
    bool (*run)();
} tests[] = {
    {32, "limits: the least the version asks for", t_limits},
    {32, "geometry shader: points to quads", t_gs},
    {32, "geometry shader: varying output count", t_gs_dynamic},
    {32, "geometry shader: layered rendering", t_layered},
    {32, "geometry shader: viewports (from 4.1)", t_viewports},
    {32, "lines and points for triangles", t_polygon_mode},
    {32, "multisample textures", t_multisample_tex},
    {33, "dual source blending", t_dual_source},
    {33, "timer query", t_timer},
    {33, "flat colours, both provoking vertices", t_flat_provoking},
    {33, "transform feedback with a full buffer", t_xfb},
    {33, "instance IDs and attributes of a long draw", t_instances},
    {33, "the order in a long draw", t_order},
    {40, "tessellation: primitive counts", t_tess_counts},
    {40, "tessellation: every pixel covered once", t_tess_cover},
    {40, "tessellation in an occlusion query", t_tess_query},
    {40, "tessellation + geometry + capture", t_tess_gs_xfb},
    {40, "geometry shader instances, vertex streams", t_gs_instances_streams},
    {40, "indirect draw with a geometry shader", t_indirect},
    {40, "double precision", t_fp64},
    {40, "sample shading", t_sample_shading},
    {40, "cube map arrays", t_cube_array},
    {40, "shader subroutines", t_subroutine},
    {40, "gather, offsets and bit operations", t_gpu_shader5},
    {40, "textureQueryLod", t_query_lod},
    {40, "blending set per target", t_blend_per_target},
    {40, "tessellated ball, the demo", t_demo},
};

#define LOAD(T, n) gl##n = (PFNGL##T##PROC)glproc("gl" #n);
#define LOADALL FUNCS(LOAD)
static bool only_info;
static int long_percent;

static int run_all()
{
    LOADALL
    if (!glGetString || !glGetString(GL_VERSION)) {
        printf("FAIL no GL_VERSION\n");
        return 100;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    version = major * 10 + minor;
    printf("GL_RENDERER: %s\nGL_VERSION: %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));

    if (only_info) {
        info();
        return 0;
    }
    if (version >= 31) {
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenTextures(1, &fbotex);
        glBindTexture(GL_TEXTURE_2D, fbotex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, S, S, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbotex, 0);
    }
    if (dump_tess) {
        const char *file = getenv("GEOM_DUMP");
        if (!file || version < 40) {
            printf("FAIL --dump-tess wants GEOM_DUMP=file and OpenGL 4.0\n");
            return 100;
        }
        remove(file);
        if (!dump_all()) {
            printf("FAIL %s\n", why);
            return 1;
        }
        glFinish();
        return dump_tess[0] ? compare_dumps(file, dump_tess) : 0;
    }
    if (long_percent)
        return version >= 33 ? run_long(long_percent) : (printf("FAIL --long wants OpenGL 3.3\n"), 100);
    for (const auto &t : tests) {
        if (version < t.version) {
            printf("SKIP %d.%d %s\n", t.version / 10, t.version % 10, t.name);
            skips++;
            continue;
        }
        while (glGetError() != GL_NO_ERROR)
            ;
        why[0] = 0;
        bool ok = t.run();
        GLenum e = glGetError();
        if (ok && e != GL_NO_ERROR)
            ok = bad("GL error 0x%x", e);
        printf("%s %d.%d %s%s%s\n", ok ? "PASS" : "FAIL", t.version / 10, t.version % 10, t.name, ok ? "" : ": ", ok ? "" : why);
        ok ? passes++ : fails++;
    }
    if (speed && version >= 32)
        t_speed();
    printf("%d passed, %d failed, %d skipped, OpenGL %d.%d\n", passes, fails, skips, major, minor);
    return fails;
}

static const int versions[][2] = {{4, 0}, {3, 3}, {3, 2}, {3, 1}};

#ifdef _WIN32

static HMODULE gl;
static PROC(WINAPI *p_getproc)(LPCSTR);

static anyproc glproc(const char *name)
{
    PROC p = p_getproc ? p_getproc(name) : NULL;
    if ((intptr_t)p >= -1 && (intptr_t)p <= 3)
        p = (PROC)GetProcAddress(gl, name);
    return (anyproc)p;
}

typedef HGLRC(WINAPI *CreateContext_t)(HDC);
typedef BOOL(WINAPI *MakeCurrent_t)(HDC, HGLRC);
typedef BOOL(WINAPI *DeleteContext_t)(HGLRC);
typedef HGLRC(WINAPI *CreateAttribs_t)(HDC, HGLRC, const int *);

// The versions that a program gets for each way of asking. "top" is the
// highest the driver has for core contexts.
static int contexts(HDC dc, CreateContext_t create, MakeCurrent_t current, CreateAttribs_t attribs, int top, bool pixels)
{
    enum { CORE = 1, COMPAT = 2 };
    static const struct {
        const char *what;
        int version, profile; // asked for; 0: not said
        bool forward = false; // WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB
    } ways[] = {
        {"wglCreateContext", 0, 0},
        {"attributes without a version", 1, 0},
        {"2.1", 21, 0}, {"3.0", 30, 0}, {"3.1", 31, 0},
        {"3.1 core", 31, CORE}, // there are no profiles before 3.2
        {"3.2", 32, 0}, {"3.2 core", 32, CORE}, {"3.2 compatibility", 32, COMPAT},
        {"3.3", 33, 0}, {"3.3 core", 33, CORE}, {"3.3 compatibility", 33, COMPAT},
        {"3.3 core, forward compatible", 33, CORE, true},
        {"4.0", 40, 0}, {"4.0 core", 40, CORE}, {"4.0 compatibility", 40, COMPAT},
        {"4.1 core", 41, CORE}, {"4.6 compatibility", 46, COMPAT},
    };
    DeleteContext_t destroy = (DeleteContext_t)(void *)GetProcAddress(gl, "wglDeleteContext");
    typedef void(WINAPI * Begin)(GLenum);
    typedef void(WINAPI * End)();
    typedef void(WINAPI * Vertex)(GLfloat, GLfloat);
    typedef void(WINAPI * Color)(GLfloat, GLfloat, GLfloat);
    Begin begin = (Begin)(void *)GetProcAddress(gl, "glBegin");
    End end = (End)(void *)GetProcAddress(gl, "glEnd");
    Vertex vertex = (Vertex)(void *)GetProcAddress(gl, "glVertex2f");
    Color color = (Color)(void *)GetProcAddress(gl, "glColor3f");
    int wrong = 0;

    if (!attribs || !destroy || !begin || !end || !vertex || !color) {
        printf("FAIL an entry point is missing\n");
        return 100;
    }
    for (const auto &w : ways) {
        const bool later = w.version >= 32;
        int a[9] = {0x2091, w.version / 10, 0x2092, w.version % 10}, n = 4;
        if (w.profile) {
            a[n++] = 0x9126;
            a[n++] = w.profile;
        }
        if (w.forward) {
            a[n++] = 0x2094;
            a[n++] = 2;
        }
        static const int none[] = {0};
        HGLRC c = w.version == 0 ? create(dc) : attribs(dc, NULL, w.version == 1 ? none : a);
        const bool wanted = !later || w.version <= top;
        char got[300] = "none";
        bool ok = (c != NULL) == wanted;
        if (c && current(dc, c)) {
            LOADALL
            GLint major = 0, minor = 0, view[4];
            glGetIntegerv(GL_MAJOR_VERSION, &major);
            glGetIntegerv(GL_MINOR_VERSION, &minor);
            while (glGetError() != GL_NO_ERROR)
                ;
            // The old way to draw: compatibility contexts have it, core ones refuse
            glGetIntegerv(GL_VIEWPORT, view);
            glClearColor(0, 0, 1, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            begin(GL_TRIANGLES);
            color(1, 0, 0);
            vertex(-1, -1);
            vertex(3, -1);
            vertex(-1, 3);
            end();
            const bool old = glGetError() == GL_NO_ERROR;
            uint8_t p[4] = {};
            glReadPixels(view[2] / 2, view[3] / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
            const bool red = p[0] > 250 && p[2] < 5;
            const bool core = later && w.profile != COMPAT;
            const int version = major * 10 + minor;
            snprintf(got, sizeof got, "%.60s, glBegin %s%s", (const char *)glGetString(GL_VERSION), old ? "works" : "refused",
                     !old || !pixels ? "" : red ? " and draws" : " but draws nothing");
            // The highest there is, for whoever says no version too
            ok = ok && version == top && old == !core && (!old || !pixels || red);
        } else if (c) {
            ok = false;
            snprintf(got, sizeof got, "a context that does not become current");
        }
        printf("%s %-30s %s\n", ok ? "PASS" : "FAIL", w.what, got);
        wrong += !ok;
        current(NULL, NULL);
        if (c)
            destroy(c);
    }
    printf("contexts for OpenGL %d.%d: %d wrong\n", top / 10, top % 10, wrong);
    return wrong;
}

// What Godot 4.8 does (platform/windows): a window to find out the version,
// closed again, then its own, whose pixel format it sets twice. The entry
// points are the DLL's own, which GDI's SetPixelFormat() ends up in.
static int like_godot(const char *which)
{
    typedef int(WINAPI * Choose)(HDC, const PIXELFORMATDESCRIPTOR *);
    typedef BOOL(WINAPI * Set)(HDC, int, const PIXELFORMATDESCRIPTOR *);
    typedef BOOL(WINAPI * Swap)(HDC);
    typedef BOOL(WINAPI * Interval)(int);
    const bool sys = _stricmp(which, "system") == 0;
    CreateContext_t create = (CreateContext_t)(void *)GetProcAddress(gl, "wglCreateContext");
    MakeCurrent_t current = (MakeCurrent_t)(void *)GetProcAddress(gl, "wglMakeCurrent");
    DeleteContext_t destroy = (DeleteContext_t)(void *)GetProcAddress(gl, "wglDeleteContext");
    Choose choose = sys ? ChoosePixelFormat : (Choose)(void *)GetProcAddress(gl, "wglChoosePixelFormat");
    Set set = sys ? SetPixelFormat : (Set)(void *)GetProcAddress(gl, "wglSetPixelFormat");
    Swap swap = sys ? SwapBuffers : (Swap)(void *)GetProcAddress(gl, "wglSwapBuffers");
    static const int core33[] = {0x2091, 3, 0x2092, 3, 0x9126, 1, 0x2094, 2, 0};
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 24};
    pfd.cDepthBits = 24;
    int wrong = 0;
    int window = 0;
    const auto step = [&](const char *name, bool ok) {
        printf("%s %s, %s\n", ok ? "PASS" : "FAIL", window ? "its window" : "the first window", name);
        wrong += !ok;
        return ok;
    };

    for (; window < 2; window++) {
        HWND w = CreateWindowExA(WS_EX_APPWINDOW, "mali-gl40test", "", WS_OVERLAPPEDWINDOW, 60, 60, 400, 300, NULL, NULL, GetModuleHandleA(NULL), NULL);
        HDC dc = GetDC(w);
        const int pf = choose(dc, &pfd);
        if (!step("ChoosePixelFormat", pf != 0) || !step("SetPixelFormat", set(dc, pf, &pfd)))
            return wrong;
        if (window) {
            step("SetPixelFormat again with the same", choose(dc, &pfd) == pf && set(dc, pf, &pfd));
            step("SetPixelFormat with another is refused", !set(dc, pf == 1 ? 2 : 1, &pfd));
        }
        HGLRC old = create(dc);
        if (!step("wglCreateContext", old != NULL) || !step("wglMakeCurrent", current(dc, old)))
            return wrong;
        CreateAttribs_t attribs = (CreateAttribs_t)glproc("wglCreateContextAttribsARB");
        HGLRC rc = attribs ? attribs(dc, NULL, core33) : NULL;
        if (!step("a 3.3 core context, forward compatible", rc != NULL))
            return wrong;
        current(dc, NULL);
        destroy(old);
        if (!step("wglMakeCurrent with it", current(dc, rc)))
            return wrong;
        LOADALL
        GLint major = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        step("its version", major >= 3);
        if (window) {
            Interval interval = (Interval)glproc("wglSwapIntervalEXT");
            step("wglSwapIntervalEXT", interval && interval(0));
            ShowWindow(w, SW_SHOW);
            int shown = 0;
            for (int i = 0; i < 10; i++) {
                glClearColor(0.1f, 0.1f, 0.2f, 1);
                glClear(GL_COLOR_BUFFER_BIT);
                shown += swap(dc) != 0;
            }
            step("ten frames", shown == 10 && glGetError() == GL_NO_ERROR);
        }
        current(NULL, NULL);
        destroy(rc);
        ReleaseDC(w, dc);
        DestroyWindow(w);
    }
    printf("like Godot: %d wrong\n", wrong);
    return wrong;
}

int main(int argc, char **argv)
{
    int top = 0;
    bool godot = false;
    bool pixels = true;
    const char *which = "system";
    int demo = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--no-speed") == 0)
            speed = false;
        else if (strcmp(argv[i], "--contexts") == 0 && i + 1 < argc)
            top = atoi(argv[++i]);
        else if (strcmp(argv[i], "--no-pixels") == 0)
            pixels = false;
        else if (strcmp(argv[i], "--godot") == 0)
            godot = true;
        else if (strcmp(argv[i], "--long") == 0 && i + 1 < argc)
            long_percent = atoi(argv[++i]);
        else if (strcmp(argv[i], "--info") == 0)
            only_info = true;
        else if (strcmp(argv[i], "--dump-tess") == 0)
            dump_tess = i + 1 < argc ? argv[++i] : "";
        else if (strcmp(argv[i], "--demo") == 0)
            demo = i + 1 < argc && atoi(argv[i + 1]) > 0 ? atoi(argv[++i]) : 20;
        else
            which = argv[i];
    bool sys = _stricmp(which, "system") == 0;
    gl = sys ? LoadLibraryExA("opengl32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32) : LoadLibraryExA(which, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!gl) {
        printf("FAIL loading %s: error %lu\n", which, GetLastError());
        return 100;
    }
    typedef HGLRC(WINAPI * Create)(HDC);
    typedef BOOL(WINAPI * Current)(HDC, HGLRC);
    typedef int(WINAPI * Choose)(HDC, const PIXELFORMATDESCRIPTOR *);
    typedef BOOL(WINAPI * Set)(HDC, int, const PIXELFORMATDESCRIPTOR *);
    typedef HGLRC(WINAPI * Attribs)(HDC, HGLRC, const int *);
    Create create = (Create)(void *)GetProcAddress(gl, "wglCreateContext");
    Current current = (Current)(void *)GetProcAddress(gl, "wglMakeCurrent");
    Choose choose = (Choose)(void *)GetProcAddress(gl, "wglChoosePixelFormat");
    Set set = (Set)(void *)GetProcAddress(gl, "wglSetPixelFormat");
    p_getproc = (PROC(WINAPI *)(LPCSTR))(void *)GetProcAddress(gl, "wglGetProcAddress");
    if (!create || !current || !p_getproc || (!sys && (!choose || !set))) {
        printf("FAIL %s lacks a wgl entry point\n", which);
        return 100;
    }

    WNDCLASSA wc = {};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "mali-gl40test";
    RegisterClassA(&wc);
    if (godot)
        return like_godot(which);
    HWND w = CreateWindowA("mali-gl40test", "mali-gl40test", WS_OVERLAPPEDWINDOW, 40, 40, demo ? 900 : 200, demo ? 700 : 200, NULL, NULL, wc.hInstance, NULL);
    HDC dc = GetDC(w);
    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    int pf = sys ? ChoosePixelFormat(dc, &pfd) : choose(dc, &pfd);
    if (!pf || !(sys ? SetPixelFormat(dc, pf, &pfd) : set(dc, pf, &pfd))) {
        printf("FAIL pixel format %d: error %lu\n", pf, GetLastError());
        return 100;
    }
    HGLRC rc = create(dc);
    if (!rc || !current(dc, rc)) {
        printf("FAIL wglCreateContext: error %lu\n", GetLastError());
        return 100;
    }
    Attribs attribs = (Attribs)glproc("wglCreateContextAttribsARB");
    if (top) {
        printf("GL_RENDERER: %s\n", (const char *)((const GLubyte *(WINAPI *)(GLenum))(void *)GetProcAddress(gl, "glGetString"))(GL_RENDERER));
        return contexts(dc, create, current, attribs, top, pixels);
    }
    for (const auto &v : versions) {
        const int a[] = {0x2091, v[0], 0x2092, v[1], v[0] * 10 + v[1] >= 32 ? 0x9126 : 0, 1, 0};
        HGLRC n = attribs ? attribs(dc, NULL, a) : NULL;
        if (n && current(dc, n)) {
            rc = n;
            break;
        }
    }
    if (demo) {
        typedef BOOL(WINAPI * Swap)(HDC);
        Swap swap = (Swap)(void *)GetProcAddress(gl, "wglSwapBuffers");
        LOADALL
        glGetIntegerv(GL_MAJOR_VERSION, &version);
        if (version < 4) {
            printf("FAIL the demo wants OpenGL 4.0, this is %s\n", (const char *)glGetString(GL_VERSION));
            return 1;
        }
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        GLuint p = demo_program();
        if (!p) {
            printf("FAIL %s\n", why);
            return 1;
        }
        ShowWindow(w, SW_SHOW);
        int n = 0;
        double t0 = now_ms(), t = 0, shown = 0;
        while (t < demo * 1000.0) {
            MSG m;
            while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageA(&m);
            }
            if (!IsWindow(w))
                break;
            RECT r;
            GetClientRect(w, &r);
            int cw = r.right > 0 ? r.right : 1, ch = r.bottom > 0 ? r.bottom : 1;
            // From 1 to 40 and back every ten seconds
            float level = 20.5f - 19.5f * (float)cos(t / 10000.0 * 6.2831853);
            glViewport(0, 0, cw, ch);
            glClearColor(0.05f, 0.06f, 0.09f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            demo_draw(p, (float)(t / 1000.0), level, (float)cw / (float)ch);
            sys ? SwapBuffers(dc) : swap(dc);
            n++;
            t = now_ms() - t0;
            if (t - shown > 500) {
                char title[120];
                snprintf(title, sizeof title, "gl40test: tessellation level %.1f, %.1f frames a second", level, n * 1000.0 / t);
                SetWindowTextA(w, title);
                shown = t;
            }
        }
        printf("DEMO %d frames, %.1f a second, GL error 0x%x\n", n, n * 1000.0 / t, glGetError());
        return 0;
    }
    int r = run_all();
    current(NULL, NULL);
    DeleteContext_t destroy = (DeleteContext_t)(void *)GetProcAddress(gl, "wglDeleteContext");
    if (destroy)
        destroy(rc); // Panfrost says what it did (PAN_GEOM_STATS) then
    return r;
}

#else

static anyproc glproc(const char *name)
{
    return (anyproc)eglGetProcAddress(name);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--no-speed") == 0)
            speed = false;
        else if (strcmp(argv[i], "--info") == 0)
            only_info = true;
        else if (strcmp(argv[i], "--long") == 0 && i + 1 < argc)
            long_percent = atoi(argv[++i]);
        else if (strcmp(argv[i], "--dump-tess") == 0)
            dump_tess = i + 1 < argc ? argv[++i] : "";
    EGLDisplay d = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (!eglInitialize(d, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)) {
        printf("FAIL EGL: 0x%x\n", eglGetError());
        return 100;
    }
    EGLContext c = EGL_NO_CONTEXT;
    for (const auto &v : versions) {
        const EGLint a[] = {EGL_CONTEXT_MAJOR_VERSION, v[0], EGL_CONTEXT_MINOR_VERSION, v[1],
                            v[0] * 10 + v[1] >= 32 ? EGL_CONTEXT_OPENGL_PROFILE_MASK : EGL_NONE, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
        c = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, a);
        if (c != EGL_NO_CONTEXT)
            break;
    }
    if (c == EGL_NO_CONTEXT || !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) {
        printf("FAIL no context: 0x%x\n", eglGetError());
        return 100;
    }
    int r = run_all();
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(d, c); // Panfrost says what it did (PAN_GEOM_STATS) then
    eglTerminate(d);
    return r;
}

#endif
