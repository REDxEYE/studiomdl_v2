#pragma once

#include "render_math.h"

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef __APPLE__
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#else
#include <GL/gl.h>
#include <GL/glext.h>
#endif
#include <string>
#include <string_view>
#include <utility>

namespace hlmv_gl {
using Proc = void (*)();
using Resolve = Proc (*)(void*, const char*);

#define HLMV_GL_CORE(X) \
    X(glAlphaFunc) X(glBegin) X(glBindTexture) X(glBlendFunc) X(glClear) X(glClearColor) X(glColor3f) \
    X(glColorMask) X(glDeleteTextures) X(glDepthMask) X(glDisable) X(glDisableClientState) X(glDrawArrays) \
    X(glDrawElements) X(glEnable) X(glEnableClientState) X(glEnd) X(glFrontFace) X(glGenTextures) \
    X(glGetError) X(glGetIntegerv) X(glGetString) X(glLoadIdentity) X(glLoadMatrixf) X(glMatrixMode) \
    X(glPixelStorei) X(glPolygonMode) X(glPolygonOffset) X(glPopMatrix) X(glPushMatrix) X(glReadPixels) \
    X(glTexImage2D) X(glTexParameteri) X(glVertex3f) X(glVertexPointer) X(glViewport)
#define HLMV_GL_EXT(X) \
    X(glActiveTexture, PFNGLACTIVETEXTUREPROC) X(glAttachShader, PFNGLATTACHSHADERPROC) \
    X(glBindBuffer, PFNGLBINDBUFFERPROC) X(glBufferData, PFNGLBUFFERDATAPROC) X(glBufferSubData, PFNGLBUFFERSUBDATAPROC) \
    X(glCompileShader, PFNGLCOMPILESHADERPROC) X(glCompressedTexImage2D, PFNGLCOMPRESSEDTEXIMAGE2DPROC) \
    X(glCreateProgram, PFNGLCREATEPROGRAMPROC) X(glCreateShader, PFNGLCREATESHADERPROC) \
    X(glDeleteBuffers, PFNGLDELETEBUFFERSPROC) X(glDeleteProgram, PFNGLDELETEPROGRAMPROC) X(glDeleteShader, PFNGLDELETESHADERPROC) \
    X(glDisableVertexAttribArray, PFNGLDISABLEVERTEXATTRIBARRAYPROC) X(glEnableVertexAttribArray, PFNGLENABLEVERTEXATTRIBARRAYPROC) \
    X(glGenBuffers, PFNGLGENBUFFERSPROC) X(glGetAttribLocation, PFNGLGETATTRIBLOCATIONPROC) \
    X(glGetProgramInfoLog, PFNGLGETPROGRAMINFOLOGPROC) X(glGetProgramiv, PFNGLGETPROGRAMIVPROC) \
    X(glGetShaderInfoLog, PFNGLGETSHADERINFOLOGPROC) X(glGetShaderiv, PFNGLGETSHADERIVPROC) \
    X(glGetUniformLocation, PFNGLGETUNIFORMLOCATIONPROC) X(glLinkProgram, PFNGLLINKPROGRAMPROC) \
    X(glShaderSource, PFNGLSHADERSOURCEPROC) X(glUniform1f, PFNGLUNIFORM1FPROC) X(glUniform1i, PFNGLUNIFORM1IPROC) \
    X(glUniform4fv, PFNGLUNIFORM4FVPROC) X(glUseProgram, PFNGLUSEPROGRAMPROC) \
    X(glVertexAttrib4fv, PFNGLVERTEXATTRIB4FVPROC) X(glVertexAttribPointer, PFNGLVERTEXATTRIBPOINTERPROC) \
    X(glGenFramebuffers, PFNGLGENFRAMEBUFFERSPROC) X(glDeleteFramebuffers, PFNGLDELETEFRAMEBUFFERSPROC) \
    X(glBindFramebuffer, PFNGLBINDFRAMEBUFFERPROC) X(glFramebufferTexture2D, PFNGLFRAMEBUFFERTEXTURE2DPROC) \
    X(glCheckFramebufferStatus, PFNGLCHECKFRAMEBUFFERSTATUSPROC) X(glGenRenderbuffers, PFNGLGENRENDERBUFFERSPROC) \
    X(glDeleteRenderbuffers, PFNGLDELETERENDERBUFFERSPROC) X(glBindRenderbuffer, PFNGLBINDRENDERBUFFERPROC) \
    X(glRenderbufferStorage, PFNGLRENDERBUFFERSTORAGEPROC) \
    X(glFramebufferRenderbuffer, PFNGLFRAMEBUFFERRENDERBUFFERPROC)
#define HLMV_GL_OPTIONAL(X) \
    X(glTexBuffer, PFNGLTEXBUFFERPROC) X(glBindBufferBase, PFNGLBINDBUFFERBASEPROC) \
    X(glTransformFeedbackVaryings, PFNGLTRANSFORMFEEDBACKVARYINGSPROC) \
    X(glBeginTransformFeedback, PFNGLBEGINTRANSFORMFEEDBACKPROC) X(glEndTransformFeedback, PFNGLENDTRANSFORMFEEDBACKPROC)

struct Dispatch {
#define HLMV_GL_FIELD(name, type) type name{};
#define HLMV_GL_CORE_FIELD(name) HLMV_GL_FIELD(name, decltype(&::name))
    HLMV_GL_CORE(HLMV_GL_CORE_FIELD)
    HLMV_GL_EXT(HLMV_GL_FIELD)
    HLMV_GL_OPTIONAL(HLMV_GL_FIELD)
#undef HLMV_GL_CORE_FIELD
#undef HLMV_GL_FIELD
    void load(Resolve resolve, void* data);
};

inline thread_local const Dispatch* current = nullptr;
class Scope {
public:
    explicit Scope(const Dispatch& gl) : previous(std::exchange(current, &gl)) {}
    ~Scope() { current = previous; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    const Dispatch* previous;
};

template<auto Member> struct Entry {
    template<class... Args> decltype(auto) operator()(Args... args) const { return (current->*Member)(args...); }
};
#define HLMV_GL_CALL(name, ...) inline constexpr Entry<&Dispatch::name> name{};
HLMV_GL_CORE(HLMV_GL_CALL)
HLMV_GL_EXT(HLMV_GL_CALL)
HLMV_GL_OPTIONAL(HLMV_GL_CALL)
#undef HLMV_GL_CALL
} // namespace hlmv_gl

class GlTexture {
public:
    enum Target : GLenum { Target2D = GL_TEXTURE_2D, TargetCubeMap = GL_TEXTURE_CUBE_MAP, TargetBuffer = GL_TEXTURE_BUFFER };
    // Uploads may occur inside a draw. Preserve the current sampler unit's binding.
    class Binding {
    public:
        explicit Binding(const GlTexture &texture);
        ~Binding();
        Binding(const Binding &) = delete;
        Binding &operator=(const Binding &) = delete;
    private:
        Target m_target;
        GLint m_previous = 0;
    };

    explicit GlTexture(Target target = Target2D) : m_target(target) {}
    ~GlTexture() { destroy(); }
    GlTexture(const GlTexture&) = delete;
    GlTexture& operator=(const GlTexture&) = delete;
    Target target() const { return m_target; }
    int width() const { return m_width; }
    int height() const { return m_height; }
    bool isCreated() const { return m_id != 0; }
    GLuint id() const { return m_id; }
    bool opaqueAlpha() const { return m_opaqueAlpha; }
    static bool swizzleAvailable();
    void setOpaqueAlpha();
    void initialize(int width, int height);
    void bind(int unit = 0) const;
    void release() const { hlmv_gl::glBindTexture(m_target, 0); }
    void destroy();
private:
    Target m_target;
    GLuint m_id = 0;
    int m_width = 0, m_height = 0;
    bool m_opaqueAlpha = false;
};

class GlBuffer {
public:
    enum Target : GLenum { VertexBuffer = GL_ARRAY_BUFFER, IndexBuffer = GL_ELEMENT_ARRAY_BUFFER, TextureBuffer = GL_TEXTURE_BUFFER };
    static constexpr GLenum DynamicDraw = GL_DYNAMIC_DRAW;
    explicit GlBuffer(Target target = VertexBuffer) : m_target(target) {}
    ~GlBuffer();
    GlBuffer(const GlBuffer&) = delete;
    GlBuffer& operator=(const GlBuffer&) = delete;
    bool create();
    bool bind() const;
    GLuint id() const { return m_id; }
    void release() const { hlmv_gl::glBindBuffer(m_target, 0); }
    void setUsagePattern(GLenum usage) { m_usage = usage; }
    void allocate(const void* data, GLsizeiptr size) const { hlmv_gl::glBufferData(m_target, size, data, m_usage); }
    void write(GLintptr offset, const void* data, GLsizeiptr size) const { hlmv_gl::glBufferSubData(m_target, offset, size, data); }
private:
    Target m_target;
    GLenum m_usage = GL_STATIC_DRAW;
    GLuint m_id = 0;
};

class GlProgram {
public:
    enum Stage : GLenum { Vertex = GL_VERTEX_SHADER, Fragment = GL_FRAGMENT_SHADER };
    ~GlProgram();
    GlProgram() = default;
    GlProgram(const GlProgram&) = delete;
    GlProgram& operator=(const GlProgram&) = delete;
    bool addShaderFromSourceCode(Stage stage, std::string_view source);
    bool addShaderFromSourceFile(Stage stage, std::string_view path);
    template<size_t N> bool captureVaryings(const char *const (&names)[N]) const {
        if (!m_id || m_linked)
            return false;
        hlmv_gl::glTransformFeedbackVaryings(m_id, GLsizei(N), names, GL_INTERLEAVED_ATTRIBS);
        return true;
    }
    bool link();
    bool bind() const;
    void release() const { hlmv_gl::glUseProgram(0); }
    const std::string& log() const { return m_log; }
    int shaderCount() const { return m_shaders; }
    int attributeLocation(const char* name) const { return hlmv_gl::glGetAttribLocation(m_id, name); }
    int uniformLocation(const char* name) const { return hlmv_gl::glGetUniformLocation(m_id, name); }
    template<class T> void setUniformValue(const char* name, T value) const { setUniformValue(uniformLocation(name), value); }
    void setUniformValue(int location, float value) const { hlmv_gl::glUniform1f(location, value); }
    void setUniformValue(int location, int value) const { hlmv_gl::glUniform1i(location, value); }
    void setUniformValue(int location, const Vector4D& value) const { hlmv_gl::glUniform4fv(location, 1, value.Base()); }
    void setUniformValueArray(const char* name, const Vector4D* values, int count) const {
        hlmv_gl::glUniform4fv(uniformLocation(name), count, values[0].Base());
    }
    void enableAttributeArray(int loc) const { if (loc >= 0) hlmv_gl::glEnableVertexAttribArray(loc); }
    void disableAttributeArray(int loc) const { if (loc >= 0) hlmv_gl::glDisableVertexAttribArray(loc); }
    void setAttributeBuffer(int loc, GLenum type, int offset, int count, int stride) const {
        if (loc >= 0) hlmv_gl::glVertexAttribPointer(loc, count, type, GL_FALSE, stride,
                                                   reinterpret_cast<const void*>(static_cast<std::intptr_t>(offset)));
    }
    void setAttributeValue(int loc, const Vector4D& v) const { if (loc >= 0) hlmv_gl::glVertexAttrib4fv(loc, v.Base()); }
private:
    GLuint m_id = 0;
    int m_shaders = 0;
    bool m_linked = false;
    std::string m_log;
};
