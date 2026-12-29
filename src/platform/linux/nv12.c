/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/linux/nv12.h"
#include "core/os.h"

static const char vertex[] =
    "#version 300 es\n"
    "void main() {\n" /* one triangle that covers everything */
    "  gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);\n"
    "}\n";
/* Each pixel of the result holds four bytes in a row: four of brightness or, below
 * the picture, two pairs of colour. Colour belongs to the left one of two pixels and
 * lies between two rows, as decoders expect; the texture unit does the averaging. */
#define HEAD "#version 300 es\n" \
             "precision highp float;\n" \
             "precision highp int;\n" \
             "uniform highp sampler2D tex;\n" \
             "uniform ivec2 size;\n" \
             "uniform int part;\n" /* 0: all of it in one, 1: brightness, 2: colours */ \
             "out vec4 color;\n"
#define BODY "float luma(int x, int y) {\n" \
             "  vec3 c = shown(texelFetch(tex, ivec2(min(x, size.x - 1), y), 0).rgb);\n" \
             "  return (16.0 + 219.0 * dot(c, vec3(0.2126, 0.7152, 0.0722))) / 255.0;\n" \
             "}\n" \
             "vec2 chroma(int x, int y) {\n" \
             "  vec2 p = vec2(x, y + 1);\n" \
             "  vec3 c = 0.5 * (shown(texture(tex, p / vec2(size)).rgb) +\n" \
             "                  shown(texture(tex, (p + vec2(1.0, 0.0)) / vec2(size)).rgb));\n" \
             "  float l = dot(c, vec3(0.2126, 0.7152, 0.0722));\n" \
             "  return (128.0 + 224.0 * vec2((c.b - l) / 1.8556, (c.r - l) / 1.5748)) / 255.0;\n" \
             "}\n" \
             "void main() {\n" \
             "  ivec2 p = ivec2(gl_FragCoord.xy);\n" \
             "  if (part == 1) {\n" \
             "    color = vec4(luma(p.x, p.y));\n" \
             "    return;\n" \
             "  }\n" \
             "  if (part == 2) {\n" \
             "    color = vec4(chroma(p.x * 2, p.y * 2), 0.0, 1.0);\n" \
             "    return;\n" \
             "  }\n" \
             "  int x = p.x * 4, y = p.y;\n" \
             "  if (y < size.y)\n" \
             "    color = vec4(luma(x, y), luma(x + 1, y), luma(x + 2, y), luma(x + 3, y));\n" \
             "  else\n" \
             "    color = vec4(chroma(x, (y - size.y) * 2), chroma(x + 2, (y - size.y) * 2));\n" \
             "}\n"

static const char fragment[] = HEAD "vec3 shown(vec3 c) { return c; }\n" BODY;
/* PQ to light, BT.2020 to BT.709, highlights into the last quarter below white, and back
 * to what a normal screen takes. The brightest of the three colours decides how much a
 * pixel is dimmed, so that its hue stays. */
static const char hdr_fragment[] = HEAD
    "uniform float peak, white;\n" /* in units of white, and in cd/m2 */
    "vec3 shown(vec3 c) {\n"
    "  vec3 e = pow(c, vec3(1.0 / 78.84375));\n"
    "  vec3 l = pow(max(e - 0.8359375, 0.0) / (18.8515625 - 18.6875 * e), vec3(1.0 / 0.1593017578125));\n"
    "  l = max(mat3(1.660491, -0.124550, -0.018151, -0.587641, 1.132900, -0.100579,\n"
    "               -0.072850, -0.008349, 1.118730) * l * 10000.0 / white, 0.0);\n"
    "  float m = max(max(l.r, l.g), l.b);\n"
    "  if (m > 0.75) {\n"
    "    float t = (m - 0.75) / 0.25, p = max((peak - 0.75) / 0.25, 1.0);\n"
    "    l *= min(0.75 + 0.25 * t * (1.0 + t / (p * p)) / (1.0 + t), 1.0) / m;\n"
    "  }\n"
    "  return pow(l, vec3(1.0 / 2.2));\n"
    "}\n" BODY;

static GLuint compile(GLenum type, const char *src)
{
    GLint ok;
    char log[300] = "";
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        LOGW("shader: %s", log);
    }
    return s;
}

GLuint cb_gl_program(const char *vert, const char *frag)
{
    GLint ok;
    GLuint v = compile(GL_VERTEX_SHADER, vert), f = compile(GL_FRAGMENT_SHADER, frag);
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (ok)
        return p;
    glDeleteProgram(p);
    return 0;
}

int cb_nv12_resize(cb_nv12 *n, int w, int h)
{
    if (!n->prog)
    {
        if (!(n->prog = cb_gl_program(vertex, fragment)))
            return -1;
        n->u_size = glGetUniformLocation(n->prog, "size");
        n->u_part = glGetUniformLocation(n->prog, "part");
        if (!(n->hdr_prog = cb_gl_program(vertex, hdr_fragment)))
            return -1;
        n->u_hdr_size = glGetUniformLocation(n->hdr_prog, "size");
        n->u_hdr_part = glGetUniformLocation(n->hdr_prog, "part");
        n->u_peak = glGetUniformLocation(n->hdr_prog, "peak");
        n->u_white = glGetUniformLocation(n->hdr_prog, "white");
        glGenFramebuffers(1, &n->fbo);
    }
    if (n->target)
        glDeleteTextures(1, &n->target);
    glGenTextures(1, &n->target);
    glBindTexture(GL_TEXTURE_2D, n->target);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, cb_nv12_stride(w) / 4, cb_nv12_rows(h));
    glBindFramebuffer(GL_FRAMEBUFFER, n->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, n->target, 0);
    n->w = w;
    n->h = h;
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE ? 0 : -1;
}

static void draw(cb_nv12 *n, GLuint rgb, float peak, float white, int part, GLuint fbo, int w, int h)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glUseProgram(peak > 0 ? n->hdr_prog : n->prog);
    glUniform2i(peak > 0 ? n->u_hdr_size : n->u_size, n->w, n->h);
    glUniform1i(peak > 0 ? n->u_hdr_part : n->u_part, part);
    if (peak > 0)
    {
        white = white > 0 ? white : (float)CB_HDR_WHITE;
        glUniform1f(n->u_peak, peak / white);
        glUniform1f(n->u_white, white);
    }
    glBindTexture(GL_TEXTURE_2D, rgb);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void cb_nv12_draw(cb_nv12 *n, GLuint rgb, float peak, float white)
{
    draw(n, rgb, peak, white, 0, n->fbo, cb_nv12_stride(n->w) / 4, cb_nv12_rows(n->h));
}

void cb_nv12_draw_parts(cb_nv12 *n, GLuint rgb, float peak, float white, const GLuint fbo[2])
{
    draw(n, rgb, peak, white, 1, fbo[0], n->w, n->h);
    draw(n, rgb, peak, white, 2, fbo[1], n->w / 2, n->h / 2);
}
