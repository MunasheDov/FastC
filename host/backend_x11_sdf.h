/* Private to backend_x11_gl.c. Use the same top-left pixel projection,
   scissor and straight-alpha blend state as the compatibility draws. */
#include <stddef.h>

#define SDF_CAPACITY 2048
static struct {
    GLuint program, vao, buffer;
    GLsizei count;
    DrawSDFRect instances[SDF_CAPACITY];
} g_sdf;

static const char sdf_vertex[] =
    "#version 330 compatibility\n"
    "layout(location=0) in vec4 box;\n"
    "layout(location=1) in vec4 radii;\n"
    "layout(location=2) in vec2 style;\n"
    "layout(location=3) in vec4 colors[4];\n"
    "out vec2 p;\n"
    "flat out vec2 extent, edge;\n"
    "flat out vec4 radius, tl, tr, br, bl;\n"
    "void main() {\n"
    "    extent = box.zw * 0.5;\n"
    "    radius = clamp(radii, 0.0, min(extent.x, extent.y));\n"
    "    edge = vec2(style.x, max(0.5, style.y));\n"
    "    tl = colors[0]; tr = colors[1]; br = colors[2]; bl = colors[3];\n"
    "    vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "    p = (corner * 2.0 - 1.0) * (extent + edge.y);\n"
    "    gl_Position = gl_ModelViewProjectionMatrix * vec4(box.xy + extent + p, 0, 1);\n"
    "}\n";

static const char sdf_fragment[] =
    "#version 330 compatibility\n"
    "in vec2 p;\n"
    "flat in vec2 extent, edge;\n"
    "flat in vec4 radius, tl, tr, br, bl;\n"
    "out vec4 result;\n"
    "void main() {\n"
    "    float r = p.y < 0.0 ? (p.x < 0.0 ? radius.x : radius.y)\n"
    "                        : (p.x < 0.0 ? radius.w : radius.z);\n"
    "    vec2 q = abs(p) - extent + r;\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;\n"
    "    float coverage = 1.0 - smoothstep(-edge.y, edge.y, d);\n"
    "    if (edge.x > 0.0 && edge.x < min(extent.x, extent.y))\n"
    "        coverage *= smoothstep(-edge.y, edge.y, d + edge.x);\n"
    "    vec2 uv = clamp(0.5 + 0.5 * p / extent, 0.0, 1.0);\n"
    "    result = mix(mix(tl, tr, uv.x), mix(bl, br, uv.x), uv.y);\n"
    "    result.a *= coverage;\n"
    "}\n";

static int sdf_attach(GLenum type, const char *source) {
    GLuint shader = glCreateShader(type);
    if (!shader) return 0;
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) {
        glAttachShader(g_sdf.program, shader);
    } else {
        char log[2048] = {0};
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        os_stderr_fmt("host: SDF shader compilation failed: %s\n", log);
    }
    glDeleteShader(shader);
    return ok;
}

static void sdf_attribute(GLuint slot, GLint size, GLenum type, usize offset) {
    glEnableVertexAttribArray(slot);
    glVertexAttribPointer(slot, size, type, type == GL_UNSIGNED_BYTE,
                          sizeof(DrawSDFRect), (const void *)offset);
    glVertexAttribDivisor(slot, 1);
}

static int sdf_init(void) {
    const char *version = (const char *)glGetString(GL_VERSION);
    int major = 0, minor = 0;
    GLint profile = 0;
    if (version) {
        const char *dot = NULL;
        const char *end = NULL;
        i64 maj = cstr_parse_i64_prefix(version, &dot);
        if (dot && dot > version && *dot == '.') {
            i64 min = cstr_parse_i64_prefix(dot + 1, &end);
            if (end && end > dot + 1) {
                major = (int)maj;
                minor = (int)min;
            }
        }
    }
    if (major > 3 || (major == 3 && minor >= 3)) {
        glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
    }
    if (!(profile & GL_CONTEXT_COMPATIBILITY_PROFILE_BIT)) {
        os_stderr_fmt("host: OpenGL 3.3+ compatibility profile required (got %s)\n",
                      version ? version : "unknown");
        return 0;
    }

    g_sdf.program = glCreateProgram();
    if (!g_sdf.program || !sdf_attach(GL_VERTEX_SHADER, sdf_vertex) ||
        !sdf_attach(GL_FRAGMENT_SHADER, sdf_fragment)) return 0;
    glLinkProgram(g_sdf.program);
    GLint ok = 0;
    glGetProgramiv(g_sdf.program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0};
        glGetProgramInfoLog(g_sdf.program, sizeof(log), NULL, log);
        os_stderr_fmt("host: SDF program link failed: %s\n", log);
        return 0;
    }

    glGenVertexArrays(1, &g_sdf.vao);
    glGenBuffers(1, &g_sdf.buffer);
    if (!g_sdf.vao || !g_sdf.buffer) return 0;
    glBindVertexArray(g_sdf.vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_sdf.buffer);
    sdf_attribute(0, 4, GL_FLOAT, offsetof(DrawSDFRect, x));
    sdf_attribute(1, 4, GL_FLOAT, offsetof(DrawSDFRect, radii));
    sdf_attribute(2, 2, GL_FLOAT, offsetof(DrawSDFRect, border));
    for (GLuint i = 0; i < 4; ++i)
        sdf_attribute(3 + i, 4, GL_UNSIGNED_BYTE, offsetof(DrawSDFRect, colors) + i * sizeof(DrawColor));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    return glGetError() == GL_NO_ERROR;
}

static void sdf_shutdown(void) {
    if (g_sdf.vao) glDeleteVertexArrays(1, &g_sdf.vao);
    if (g_sdf.buffer) glDeleteBuffers(1, &g_sdf.buffer);
    if (g_sdf.program) glDeleteProgram(g_sdf.program);
    MemoryZero(&g_sdf, sizeof(g_sdf));
}

static void sdf_flush(void) {
    if (!g_sdf.count) return;
    glUseProgram(g_sdf.program);
    glBindVertexArray(g_sdf.vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_sdf.buffer);
    glBufferData(GL_ARRAY_BUFFER, g_sdf.count * sizeof(DrawSDFRect), g_sdf.instances, GL_STREAM_DRAW);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, g_sdf.count);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glUseProgram(0);
    g_sdf.count = 0;
}

static void sdf_push(DrawSDFRect rect) {
    if (!(rect.w > 0 && rect.h > 0)) return;
    if (g_sdf.count == SDF_CAPACITY) sdf_flush();
    g_sdf.instances[g_sdf.count++] = rect;
}
