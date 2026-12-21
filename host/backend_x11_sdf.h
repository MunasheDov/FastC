/* Private to backend_x11_gl.c. OpenGL 3.3 Core SDF & solid/textured quad
   pipelines with top-left pixel projection, scissor, and straight-alpha blend. */
#include <stddef.h>

#define SDF_CAPACITY 2048

typedef struct {
    f32       x, y, u, v;
    DrawColor c;
} CoreQuadVert;

static struct {
    GLuint      program, vao, buffer;
    GLint       u_viewport;
    GLuint      quad_program, quad_vao, quad_buffer;
    GLint       quad_u_viewport, quad_u_tex, quad_u_textured;
    GLsizeiptr  buf_cap, quad_buf_cap;
    f32         vp_w, vp_h;
    GLsizei     count;
    DrawSDFRect instances[SDF_CAPACITY];
} g_sdf;

static const char sdf_vertex[] =
    "#version 330 core\n"
    "layout(location=0) in vec4 box;\n"
    "layout(location=1) in vec4 radii;\n"
    "layout(location=2) in vec2 style;\n"
    "layout(location=3) in vec4 colors[4];\n"
    "uniform vec2 u_viewport;\n"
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
    "    vec2 pos = box.xy + extent + p;\n"
    "    gl_Position = vec4(pos.x / u_viewport.x * 2.0 - 1.0,\n"
    "                       1.0 - pos.y / u_viewport.y * 2.0, 0.0, 1.0);\n"
    "}\n";

static const char sdf_fragment[] =
    "#version 330 core\n"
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

static const char quad_vertex[] =
    "#version 330 core\n"
    "layout(location=0) in vec2 a_pos;\n"
    "layout(location=1) in vec2 a_uv;\n"
    "layout(location=2) in vec4 a_col;\n"
    "uniform vec2 u_viewport;\n"
    "out vec2 v_uv;\n"
    "out vec4 v_col;\n"
    "void main() {\n"
    "    v_uv = a_uv;\n"
    "    v_col = a_col;\n"
    "    gl_Position = vec4(a_pos.x / u_viewport.x * 2.0 - 1.0,\n"
    "                       1.0 - a_pos.y / u_viewport.y * 2.0, 0.0, 1.0);\n"
    "}\n";

static const char quad_fragment[] =
    "#version 330 core\n"
    "in vec2 v_uv;\n"
    "in vec4 v_col;\n"
    "uniform sampler2D u_tex;\n"
    "uniform int u_textured;\n"
    "out vec4 result;\n"
    "void main() {\n"
    "    if (u_textured == 1) {\n"
    "        result = vec4(v_col.rgb, v_col.a * texture(u_tex, v_uv).a);\n"
    "    } else if (u_textured == 2) {\n"
    "        vec4 t = texture(u_tex, v_uv);\n"
    "        result = vec4(v_col.rgb * t.rgb, v_col.a * t.a);\n"
    "    } else {\n"
    "        result = v_col;\n"
    "    }\n"
    "}\n";

static int sdf_attach_prog(GLuint prog, GLenum type, const char *source) {
    GLuint shader = glCreateShader(type);
    if (!shader) return 0;
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) {
        glAttachShader(prog, shader);
    } else {
        char log[2048] = {0};
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        os_stderr_fmt("host: shader compilation failed: %s\n", log);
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

static void sdf_shutdown(void) {
    if (g_sdf.vao) glDeleteVertexArrays(1, &g_sdf.vao);
    if (g_sdf.buffer) glDeleteBuffers(1, &g_sdf.buffer);
    if (g_sdf.program) glDeleteProgram(g_sdf.program);
    if (g_sdf.quad_vao) glDeleteVertexArrays(1, &g_sdf.quad_vao);
    if (g_sdf.quad_buffer) glDeleteBuffers(1, &g_sdf.quad_buffer);
    if (g_sdf.quad_program) glDeleteProgram(g_sdf.quad_program);
    MemoryZero(&g_sdf, sizeof(g_sdf));
}

static int sdf_init(void) {
    while (glGetError() != GL_NO_ERROR) {}
    const char *version = (const char *)glGetString(GL_VERSION);
    int major = 0, minor = 0;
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
    if (!(major > 3 || (major == 3 && minor >= 3))) {
        os_stderr_fmt("host: OpenGL 3.3+ required (got %s)\n",
                      version ? version : "unknown");
        return 0;
    }

    g_sdf.program = glCreateProgram();
    if (!g_sdf.program || !sdf_attach_prog(g_sdf.program, GL_VERTEX_SHADER, sdf_vertex) ||
        !sdf_attach_prog(g_sdf.program, GL_FRAGMENT_SHADER, sdf_fragment)) {
        sdf_shutdown();
        return 0;
    }
    glLinkProgram(g_sdf.program);
    GLint ok = 0;
    glGetProgramiv(g_sdf.program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0};
        glGetProgramInfoLog(g_sdf.program, sizeof(log), NULL, log);
        os_stderr_fmt("host: SDF program link failed: %s\n", log);
        sdf_shutdown();
        return 0;
    }
    g_sdf.u_viewport = glGetUniformLocation(g_sdf.program, "u_viewport");

    glGenVertexArrays(1, &g_sdf.vao);
    glGenBuffers(1, &g_sdf.buffer);
    if (!g_sdf.vao || !g_sdf.buffer) {
        sdf_shutdown();
        return 0;
    }
    glBindVertexArray(g_sdf.vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_sdf.buffer);
    sdf_attribute(0, 4, GL_FLOAT, offsetof(DrawSDFRect, x));
    sdf_attribute(1, 4, GL_FLOAT, offsetof(DrawSDFRect, radii));
    sdf_attribute(2, 2, GL_FLOAT, offsetof(DrawSDFRect, border));
    for (GLuint i = 0; i < 4; ++i) {
        sdf_attribute(3 + i, 4, GL_UNSIGNED_BYTE, offsetof(DrawSDFRect, colors) + i * sizeof(DrawColor));
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);

    g_sdf.quad_program = glCreateProgram();
    if (!g_sdf.quad_program ||
        !sdf_attach_prog(g_sdf.quad_program, GL_VERTEX_SHADER, quad_vertex) ||
        !sdf_attach_prog(g_sdf.quad_program, GL_FRAGMENT_SHADER, quad_fragment)) {
        sdf_shutdown();
        return 0;
    }
    glLinkProgram(g_sdf.quad_program);
    ok = 0;
    glGetProgramiv(g_sdf.quad_program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0};
        glGetProgramInfoLog(g_sdf.quad_program, sizeof(log), NULL, log);
        os_stderr_fmt("host: quad program link failed: %s\n", log);
        sdf_shutdown();
        return 0;
    }
    g_sdf.quad_u_viewport = glGetUniformLocation(g_sdf.quad_program, "u_viewport");
    g_sdf.quad_u_tex = glGetUniformLocation(g_sdf.quad_program, "u_tex");
    g_sdf.quad_u_textured = glGetUniformLocation(g_sdf.quad_program, "u_textured");

    glGenVertexArrays(1, &g_sdf.quad_vao);
    glGenBuffers(1, &g_sdf.quad_buffer);
    if (!g_sdf.quad_vao || !g_sdf.quad_buffer) {
        sdf_shutdown();
        return 0;
    }
    glBindVertexArray(g_sdf.quad_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_sdf.quad_buffer);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(CoreQuadVert),
                          (const void *)offsetof(CoreQuadVert, x));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(CoreQuadVert),
                          (const void *)offsetof(CoreQuadVert, u));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(CoreQuadVert),
                          (const void *)offsetof(CoreQuadVert, c));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);

    g_sdf.vp_w = 1.0f;
    g_sdf.vp_h = 1.0f;
    if (glGetError() != GL_NO_ERROR) {
        sdf_shutdown();
        return 0;
    }
    return 1;
}

static void sdf_set_viewport(i32 w, i32 h) {
    g_sdf.vp_w = (f32)(w > 0 ? w : 1);
    g_sdf.vp_h = (f32)(h > 0 ? h : 1);
}

static void sdf_flush(void) {
    if (!g_sdf.count) return;
    GLsizeiptr bytes = g_sdf.count * (GLsizeiptr)sizeof(DrawSDFRect);
    glUseProgram(g_sdf.program);
    glUniform2f(g_sdf.u_viewport, g_sdf.vp_w, g_sdf.vp_h);
    glBindVertexArray(g_sdf.vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_sdf.buffer);
    if (bytes > g_sdf.buf_cap) {
        glBufferData(GL_ARRAY_BUFFER, bytes, g_sdf.instances, GL_STREAM_DRAW);
        g_sdf.buf_cap = bytes;
    } else {
        glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, g_sdf.instances);
    }
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, g_sdf.count);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glUseProgram(0);
    g_sdf.count = 0;
}

static void quad_flush_verts(const CoreQuadVert *verts, i32 vert_count, GLuint tex, i32 mode) {
    if (!verts || vert_count <= 0) return;
    GLsizeiptr bytes = (GLsizeiptr)vert_count * (GLsizeiptr)sizeof(CoreQuadVert);
    glUseProgram(g_sdf.quad_program);
    glUniform2f(g_sdf.quad_u_viewport, g_sdf.vp_w, g_sdf.vp_h);
    glUniform1i(g_sdf.quad_u_textured, tex ? mode : 0);
    if (tex) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        glUniform1i(g_sdf.quad_u_tex, 0);
    }
    glBindVertexArray(g_sdf.quad_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_sdf.quad_buffer);
    if (bytes > g_sdf.quad_buf_cap) {
        glBufferData(GL_ARRAY_BUFFER, bytes, verts, GL_STREAM_DRAW);
        g_sdf.quad_buf_cap = bytes;
    } else {
        glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, verts);
    }
    glDrawArrays(GL_TRIANGLES, 0, vert_count);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glUseProgram(0);
}

static void sdf_push(DrawSDFRect rect) {
    if (!(rect.w > 0 && rect.h > 0)) return;
    if (g_sdf.count == SDF_CAPACITY) sdf_flush();
    g_sdf.instances[g_sdf.count++] = rect;
}
