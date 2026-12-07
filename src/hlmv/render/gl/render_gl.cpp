#include "gl/render_gl.h"
#include "game_filesystem.h"

#include <cstdio>
#include <stdexcept>

using namespace hlmv_gl;

void Dispatch::load(Resolve resolve, void* data)
{
#define LOAD(name, ...) name = reinterpret_cast<decltype(name)>(resolve(data, #name)); \
    if (!name) throw std::runtime_error("Missing OpenGL entry point: " #name);
    HLMV_GL_CORE(LOAD)
    HLMV_GL_EXT(LOAD)
#undef LOAD
#define LOAD_OPTIONAL(name, ...) name = reinterpret_cast<decltype(name)>(resolve(data, #name));
    HLMV_GL_OPTIONAL(LOAD_OPTIONAL)
#undef LOAD_OPTIONAL
}

void GlTexture::initialize(int width, int height)
{
    if (!m_id)
        hlmv_gl::glGenTextures(1, &m_id);
    m_width = width;
    m_height = height;
}

void GlTexture::bind(int unit) const
{
    hlmv_gl::glActiveTexture(GL_TEXTURE0 + unit);
    hlmv_gl::glBindTexture(m_target, m_id);
}

GlTexture::Binding::Binding(const GlTexture &texture) : m_target(texture.m_target)
{
    hlmv_gl::glGetIntegerv(m_target == Target2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_CUBE_MAP, &m_previous);
    hlmv_gl::glBindTexture(m_target, texture.m_id);
}

GlTexture::Binding::~Binding()
{
    hlmv_gl::glBindTexture(m_target, GLuint(m_previous));
}

void GlTexture::destroy()
{
    if (m_id)
        hlmv_gl::glDeleteTextures(1, &m_id);
    m_id = 0;
}

bool GlTexture::swizzleAvailable()
{
    const auto* version = reinterpret_cast<const char*>(hlmv_gl::glGetString(GL_VERSION));
    int major = 0, minor = 0;
    if (version && std::sscanf(version, "%d.%d", &major, &minor) == 2 && (major > 3 || (major == 3 && minor >= 3)))
        return true;
    const auto* extensions = reinterpret_cast<const char*>(hlmv_gl::glGetString(GL_EXTENSIONS));
    if (!extensions)
        return false;
    std::string_view available(extensions);
    while (!available.empty()) {
        const auto end = available.find(' ');
        const auto ext = available.substr(0, end);
        if (ext == "GL_ARB_texture_swizzle" || ext == "GL_EXT_texture_swizzle")
            return true;
        if (end == available.npos)
            break;
        available.remove_prefix(end + 1);
    }
    return false;
}

void GlTexture::setOpaqueAlpha()
{
    const Binding binding(*this);
    hlmv_gl::glTexParameteri(m_target, GL_TEXTURE_SWIZZLE_A, GL_ONE);
    m_opaqueAlpha = true;
}

GlBuffer::~GlBuffer()
{
    if (m_id)
        hlmv_gl::glDeleteBuffers(1, &m_id);
}

bool GlBuffer::create()
{
    if (!m_id)
        hlmv_gl::glGenBuffers(1, &m_id);
    return m_id != 0;
}

bool GlBuffer::bind() const
{
    if (!m_id)
        return false;
    hlmv_gl::glBindBuffer(m_target, m_id);
    return true;
}

GlProgram::~GlProgram()
{
    if (m_id)
        hlmv_gl::glDeleteProgram(m_id);
}

bool GlProgram::addShaderFromSourceCode(Stage stage, std::string_view source)
{
    if (!m_id)
        m_id = hlmv_gl::glCreateProgram();
    const auto shader = hlmv_gl::glCreateShader(stage);
    if (!m_id || !shader) {
        if (shader)
            hlmv_gl::glDeleteShader(shader);
        m_log = "Could not create OpenGL shader or program";
        return false;
    }
    const auto* text = source.data();
    const GLint size = GLint(source.size());
    hlmv_gl::glShaderSource(shader, 1, &text, &size);
    hlmv_gl::glCompileShader(shader);
    GLint ok;
    hlmv_gl::glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) {
        hlmv_gl::glAttachShader(m_id, shader);
        ++m_shaders;
    } else {
        GLint length;
        hlmv_gl::glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
        m_log.resize(length);
        GLsizei written;
        hlmv_gl::glGetShaderInfoLog(shader, length, &written, m_log.data());
        m_log.resize(written);
    }
    hlmv_gl::glDeleteShader(shader);
    return ok != 0;
}

bool GlProgram::addShaderFromSourceFile(Stage stage, std::string_view path)
{
    return addShaderFromSourceCode(stage, ReadAssetFile(path, 16 * 1024 * 1024));
}

bool GlProgram::link()
{
    hlmv_gl::glLinkProgram(m_id);
    GLint ok;
    hlmv_gl::glGetProgramiv(m_id, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint length;
        hlmv_gl::glGetProgramiv(m_id, GL_INFO_LOG_LENGTH, &length);
        m_log.resize(length);
        GLsizei written;
        hlmv_gl::glGetProgramInfoLog(m_id, length, &written, m_log.data());
        m_log.resize(written);
    }
    return m_linked = ok != 0;
}

bool GlProgram::bind() const
{
    if (!m_linked)
        return false;
    hlmv_gl::glUseProgram(m_id);
    return true;
}
