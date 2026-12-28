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
static const char fragment[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D tex;\n"
    "uniform ivec2 size;\n"
    "out vec4 color;\n"
    "float luma(int x, int y) {\n"
    "  vec3 c = texelFetch(tex, ivec2(min(x, size.x - 1), y), 0).rgb;\n"
    "  return (16.0 + 219.0 * dot(c, vec3(0.2126, 0.7152, 0.0722))) / 255.0;\n"
    "}\n"
    "vec2 chroma(int x, int y) {\n"
    "  vec2 p = vec2(x, y + 1);\n"
    "  vec3 c = 0.5 * (texture(tex, p / vec2(size)).rgb + texture(tex, (p + vec2(1.0, 0.0)) / vec2(size)).rgb);\n"
    "  float l = dot(c, vec3(0.2126, 0.7152, 0.0722));\n"
    "  return (128.0 + 224.0 * vec2((c.b - l) / 1.8556, (c.r - l) / 1.5748)) / 255.0;\n"
    "}\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  int x = p.x * 4, y = p.y;\n"
    "  if (y < size.y)\n"
    "    color = vec4(luma(x, y), luma(x + 1, y), luma(x + 2, y), luma(x + 3, y));\n"
    "  else\n"
    "    color = vec4(chroma(x, (y - size.y) * 2), chroma(x + 2, (y - size.y) * 2));\n"
    "}\n";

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

void cb_nv12_draw(cb_nv12 *n, GLuint rgb)
{
    glBindFramebuffer(GL_FRAMEBUFFER, n->fbo);
    glViewport(0, 0, cb_nv12_stride(n->w) / 4, cb_nv12_rows(n->h));
    glDisable(GL_BLEND);
    glUseProgram(n->prog);
    glUniform2i(n->u_size, n->w, n->h);
    glBindTexture(GL_TEXTURE_2D, rgb);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}
