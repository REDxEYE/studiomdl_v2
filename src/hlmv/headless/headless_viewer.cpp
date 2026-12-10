#include "headless_viewer.h"

#include "material_system.h"
#include "model_session.h"
#include "studio_anim.h"
#include "viewport.h"
#include "tier1_v2/path_utils.hpp"

#include "gl/render_gl.h" // platform GL headers and extension prototypes

#include <algorithm>
#include <array>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>

#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace
{
using Proc = void (*)();

#if defined(_WIN32)
// A hidden window's legacy WGL context: compatibility profile, which the translated SFM shaders need.
class GlContext
{
public:
    GlContext()
    {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSW type{};
        type.style = CS_OWNDC;
        type.lpfnWndProc = DefWindowProcW;
        type.hInstance = instance;
        type.lpszClassName = L"HlmvHeadlessViewer";
        RegisterClassW(&type); // fails harmlessly when another viewer registered it
        m_window = CreateWindowExW(0, type.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 16, 16, nullptr, nullptr, instance, nullptr);
        if (!m_window)
            throw std::runtime_error("could not create the hidden OpenGL window");
        m_dc = GetDC(m_window);
        PIXELFORMATDESCRIPTOR format{};
        format.nSize = sizeof(format);
        format.nVersion = 1;
        format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        format.iPixelType = PFD_TYPE_RGBA;
        format.cColorBits = 32;
        format.cDepthBits = 24;
        format.iLayerType = PFD_MAIN_PLANE;
        const int index = ChoosePixelFormat(m_dc, &format);
        if (!index || !SetPixelFormat(m_dc, index, &format) || !(m_context = wglCreateContext(m_dc)) || !wglMakeCurrent(m_dc, m_context))
        {
            release();
            throw std::runtime_error("could not create a headless OpenGL context");
        }
        m_library = GetModuleHandleW(L"opengl32.dll");
    }
    ~GlContext() { release(); }
    GlContext(const GlContext &) = delete;
    GlContext &operator=(const GlContext &) = delete;

    Proc resolve(const char *name) const
    {
        auto proc = reinterpret_cast<Proc>(wglGetProcAddress(name));
        const auto value = reinterpret_cast<intptr_t>(proc);
        if (value >= -1 && value <= 3) // OpenGL 1.1 entry points live in opengl32.dll only
            proc = reinterpret_cast<Proc>(GetProcAddress(m_library, name));
        return proc;
    }

private:
    void release()
    {
        if (m_context)
        {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(m_context);
        }
        if (m_dc)
            ReleaseDC(m_window, m_dc);
        if (m_window)
            DestroyWindow(m_window);
        m_context = nullptr;
        m_dc = nullptr;
        m_window = nullptr;
    }

    HWND m_window = nullptr;
    HDC m_dc = nullptr;
    HGLRC m_context = nullptr;
    HMODULE m_library = nullptr;
};
#elif defined(__linux__) || defined(__FreeBSD__)
// EGL without a window: a GPU device or Mesa's surfaceless platform, desktop OpenGL (compatibility) API. libEGL is
// loaded at runtime so embedding hosts keep no link dependency on it.
class GlContext
{
    using EGLint = std::int32_t;
    using EGLBoolean = unsigned;
    using EGLenum = unsigned;
    static constexpr EGLint None = 0x3038, SurfaceType = 0x3033, PbufferBit = 0x0001, RenderableType = 0x3040,
                            OpenGLBit = 0x0008, Width = 0x3057, Height = 0x3056;
    static constexpr EGLenum OpenGLApi = 0x30A2, PlatformDevice = 0x313F, PlatformSurfaceless = 0x31DD;

public:
    GlContext()
    {
        m_egl = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!m_egl)
            throw std::runtime_error("libEGL.so.1 not found: headless rendering needs an EGL capable OpenGL driver");
        load(getProcAddress, "eglGetProcAddress");
        load(initialize, "eglInitialize");
        load(bindApi, "eglBindAPI");
        load(chooseConfig, "eglChooseConfig");
        load(createContext, "eglCreateContext");
        load(destroyContext, "eglDestroyContext");
        load(makeCurrent, "eglMakeCurrent");
        load(createPbuffer, "eglCreatePbufferSurface");
        load(destroySurface, "eglDestroySurface");
        load(getDisplay, "eglGetDisplay");
        load(getError, "eglGetError");
        const auto queryDevices = reinterpret_cast<EGLBoolean (*)(EGLint, void **, EGLint *)>(getProcAddress("eglQueryDevicesEXT"));
        const auto platformDisplay = reinterpret_cast<void *(*)(EGLenum, void *, const EGLint *)>(getProcAddress("eglGetPlatformDisplayEXT"));
        std::vector<void *> displays;
        if (queryDevices && platformDisplay)
        {
            void *devices[16];
            EGLint count = 0;
            if (queryDevices(16, devices, &count))
                for (EGLint i = 0; i < count; ++i)
                    displays.push_back(platformDisplay(PlatformDevice, devices[i], nullptr));
        }
        if (platformDisplay)
            displays.push_back(platformDisplay(PlatformSurfaceless, nullptr, nullptr));
        displays.push_back(getDisplay(nullptr));
        for (void *display : displays)
            if (display && open(display))
                return;
        const auto error = getError();
        dlclose(m_egl);
        throw std::runtime_error(std::format("could not create a headless OpenGL context (EGL error 0x{:x})", error));
    }

    ~GlContext()
    {
        makeCurrent(m_display, nullptr, nullptr, nullptr);
        if (m_surface)
            destroySurface(m_display, m_surface);
        destroyContext(m_display, m_context);
        // No eglTerminate: the display may be the host application's own (e.g. Blender's default display).
        if (m_gl)
            dlclose(m_gl);
    }
    GlContext(const GlContext &) = delete;
    GlContext &operator=(const GlContext &) = delete;

    Proc resolve(const char *name)
    {
        if (const auto proc = getProcAddress(name))
            return proc;
        if (!m_gl && !(m_gl = dlopen("libOpenGL.so.0", RTLD_NOW | RTLD_LOCAL)))
            m_gl = dlopen("libGL.so.1", RTLD_NOW | RTLD_LOCAL);
        return m_gl ? reinterpret_cast<Proc>(dlsym(m_gl, name)) : nullptr;
    }

private:
    template<class F> void load(F &target, const char *name)
    {
        target = reinterpret_cast<F>(dlsym(m_egl, name));
        if (!target)
            throw std::runtime_error(std::format("libEGL lacks {}", name));
    }

    bool open(void *display)
    {
        EGLint major, minor;
        if (!initialize(display, &major, &minor) || !bindApi(OpenGLApi))
            return false;
        static constexpr EGLint pbuffer[] = {SurfaceType, PbufferBit, RenderableType, OpenGLBit, None};
        static constexpr EGLint any[] = {SurfaceType, 0, RenderableType, OpenGLBit, None};
        static constexpr EGLint none[] = {None};
        for (const EGLint *attributes : {pbuffer, any})
        {
            void *config = nullptr;
            EGLint count = 0;
            if (!chooseConfig(display, attributes, &config, 1, &count) || count < 1)
                continue;
            void *context = createContext(display, config, nullptr, none);
            if (!context)
                continue;
            void *surface = nullptr;
            if (!makeCurrent(display, nullptr, nullptr, context)) // without EGL_KHR_surfaceless_context
            {
                static constexpr EGLint size[] = {Width, 1, Height, 1, None};
                surface = createPbuffer(display, config, size);
                if (!surface || !makeCurrent(display, surface, surface, context))
                {
                    if (surface)
                        destroySurface(display, surface);
                    destroyContext(display, context);
                    continue;
                }
            }
            m_display = display;
            m_context = context;
            m_surface = surface;
            return true;
        }
        return false;
    }

    void *m_egl = nullptr, *m_gl = nullptr, *m_display = nullptr, *m_context = nullptr, *m_surface = nullptr;
    Proc (*getProcAddress)(const char *) = nullptr;
    EGLBoolean (*initialize)(void *, EGLint *, EGLint *) = nullptr;
    EGLBoolean (*bindApi)(EGLenum) = nullptr;
    EGLBoolean (*chooseConfig)(void *, const EGLint *, void **, EGLint, EGLint *) = nullptr;
    void *(*createContext)(void *, void *, void *, const EGLint *) = nullptr;
    EGLBoolean (*destroyContext)(void *, void *) = nullptr;
    EGLBoolean (*makeCurrent)(void *, void *, void *, void *) = nullptr;
    void *(*createPbuffer)(void *, void *, const EGLint *) = nullptr;
    EGLBoolean (*destroySurface)(void *, void *) = nullptr;
    void *(*getDisplay)(void *) = nullptr;
    EGLint (*getError)() = nullptr;
};
#else
class GlContext
{
public:
    GlContext() { throw std::runtime_error("headless rendering is not supported on this platform"); }
    Proc resolve(const char *) const { return nullptr; }
};
#endif

Proc ResolveFrom(void *context, const char *name) { return static_cast<GlContext *>(context)->resolve(name); }

// The entry points the viewer itself uses around ModelRenderer: the render target and asynchronous readback.
#define HEADLESS_GL(X) \
    X(glViewport, decltype(&::glViewport)) X(glReadPixels, decltype(&::glReadPixels)) \
    X(glPixelStorei, decltype(&::glPixelStorei)) X(glFlush, decltype(&::glFlush)) X(glGetString, decltype(&::glGetString)) \
    X(glGetError, decltype(&::glGetError)) \
    X(glGenFramebuffers, PFNGLGENFRAMEBUFFERSPROC) X(glBindFramebuffer, PFNGLBINDFRAMEBUFFERPROC) \
    X(glDeleteFramebuffers, PFNGLDELETEFRAMEBUFFERSPROC) X(glFramebufferRenderbuffer, PFNGLFRAMEBUFFERRENDERBUFFERPROC) \
    X(glCheckFramebufferStatus, PFNGLCHECKFRAMEBUFFERSTATUSPROC) X(glGenRenderbuffers, PFNGLGENRENDERBUFFERSPROC) \
    X(glBindRenderbuffer, PFNGLBINDRENDERBUFFERPROC) X(glRenderbufferStorage, PFNGLRENDERBUFFERSTORAGEPROC) \
    X(glDeleteRenderbuffers, PFNGLDELETERENDERBUFFERSPROC) X(glGenBuffers, PFNGLGENBUFFERSPROC) \
    X(glBindBuffer, PFNGLBINDBUFFERPROC) X(glBufferData, PFNGLBUFFERDATAPROC) X(glDeleteBuffers, PFNGLDELETEBUFFERSPROC) \
    X(glMapBufferRange, PFNGLMAPBUFFERRANGEPROC) X(glUnmapBuffer, PFNGLUNMAPBUFFERPROC) \
    X(glFenceSync, PFNGLFENCESYNCPROC) X(glClientWaitSync, PFNGLCLIENTWAITSYNCPROC) X(glDeleteSync, PFNGLDELETESYNCPROC)

struct HostGl
{
#define HEADLESS_GL_FIELD(name, type) type name = nullptr;
    HEADLESS_GL(HEADLESS_GL_FIELD)
#undef HEADLESS_GL_FIELD

    void load(GlContext &context)
    {
        std::string missing;
#define HEADLESS_GL_LOAD(name, type) \
        if (!(name = reinterpret_cast<type>(context.resolve(#name)))) missing += " " #name;
        HEADLESS_GL(HEADLESS_GL_LOAD)
#undef HEADLESS_GL_LOAD
        if (!missing.empty())
            throw std::runtime_error("the OpenGL driver lacks" + missing);
    }
};

// Per-vertex tangents from uv gradients like studiomdl's CalcModelTangentSpaces: w = -1 for mirrored uvs.
void DeriveTangents(MdlMesh &mesh)
{
    std::vector<Vector> s(mesh.vertices.size(), vec3_origin), t(mesh.vertices.size(), vec3_origin);
    const auto position = [&](std::uint32_t i) { const auto *p = mesh.vertices[i].position; return Vector(p[0], p[1], p[2]); };
    for (size_t i = 0; i < mesh.indices.size(); i += 3)
    {
        const std::uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        const Vector e1 = position(b) - position(a), e2 = position(c) - position(a);
        const float *ua = mesh.vertices[a].uv, *ub = mesh.vertices[b].uv, *uc = mesh.vertices[c].uv;
        const float s1 = ub[0] - ua[0], t1 = ub[1] - ua[1], s2 = uc[0] - ua[0], t2 = uc[1] - ua[1];
        const float det = s1 * t2 - s2 * t1;
        if (std::abs(det) < 1e-12f)
            continue;
        const Vector sDir = (e1 * t2 - e2 * t1) / det, tDir = (e2 * s1 - e1 * s2) / det;
        for (const auto v : {a, b, c})
        {
            s[v] += sDir;
            t[v] += tDir;
        }
    }
    for (size_t i = 0; i < mesh.vertices.size(); ++i)
    {
        auto &vertex = mesh.vertices[i];
        const Vector n(vertex.normal[0], vertex.normal[1], vertex.normal[2]);
        Vector tangent = s[i] - n * DotProduct(n, s[i]);
        if (tangent.LengthSqr() < 1e-20f) // no uv gradient: any vector perpendicular to the normal
            tangent = CrossProduct(n, std::abs(n.z) < 0.9f ? Vector(0, 0, 1) : Vector(1, 0, 0));
        tangent.NormalizeInPlace();
        const float w = DotProduct(CrossProduct(n, tangent), t[i]) < 0 ? -1.f : 1.f;
        vertex.tangent[0] = tangent.x;
        vertex.tangent[1] = tangent.y;
        vertex.tangent[2] = tangent.z;
        vertex.tangent[3] = w;
    }
}

MdlMesh HostMesh(const HeadlessViewer::Mesh &in)
{
    const size_t count = in.positions.size() / 3;
    const size_t triangles = in.indices.size() / 3;
    if (in.positions.size() % 3 || in.normals.size() != in.positions.size() || in.indices.empty() || in.indices.size() % 3 ||
        (!in.uvs.empty() && in.uvs.size() != count * 2) || (!in.tangents.empty() && in.tangents.size() != count * 4))
        throw std::invalid_argument("expected 3 floats per position and normal, 2 per uv, 4 per tangent and 3 indices per triangle");
    if (std::ranges::any_of(in.indices, [&](std::uint32_t index) { return index >= count; }))
        throw std::invalid_argument("triangle index out of range");
    const auto finite = [](std::span<const float> values) { return std::ranges::all_of(values, [](float v) { return std::isfinite(v); }); };
    if (!finite(in.positions) || !finite(in.normals) || !finite(in.uvs) || !finite(in.tangents))
        throw std::invalid_argument("vertex data must be finite");
    for (const auto &part : in.parts)
        if (part.material < 0 || size_t(part.material) >= std::max<size_t>(in.materials.size(), 1) ||
            part.firstTriangle > triangles || part.triangleCount > triangles - part.firstTriangle)
            throw std::invalid_argument("mesh part out of range");
    MdlMesh mesh{};
    mesh.vertices.resize(count);
    Vector low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (size_t i = 0; i < count; ++i)
    {
        auto &vertex = mesh.vertices[i];
        const Vector p(in.positions[3 * i], in.positions[3 * i + 1], in.positions[3 * i + 2]);
        std::copy_n(&in.positions[3 * i], 3, vertex.position);
        vertex.position[3] = 1;
        std::copy_n(&in.normals[3 * i], 3, vertex.normal);
        if (!in.uvs.empty())
            std::copy_n(&in.uvs[2 * i], 2, vertex.uv);
        if (!in.tangents.empty())
            std::copy_n(&in.tangents[4 * i], 4, vertex.tangent);
        VectorMin(low, p, low);
        VectorMax(high, p, high);
    }
    mesh.indices.assign(in.indices.begin(), in.indices.end());
    if (in.tangents.empty())
        DeriveTangents(mesh);
    if (in.parts.empty())
        mesh.batches.push_back({0, in.indices.size(), 0, 0, 0, 0, 0});
    for (const auto &part : in.parts)
        if (part.triangleCount)
            mesh.batches.push_back({size_t(part.firstTriangle) * 3, size_t(part.triangleCount) * 3, part.material, part.material, 0, 0, 0});
    mesh.center = (low + high) * 0.5f;
    mesh.radius = 0;
    for (const auto &vertex : mesh.vertices)
        mesh.radius = std::max(mesh.radius, Vector(vertex.position[0], vertex.position[1], vertex.position[2]).DistTo(mesh.center));
    mesh.radius = std::max(mesh.radius, 1e-3f);
    mesh.hasTangents = true;
    mesh.textures = in.materials;
    mesh.materialPaths = in.materialPaths.empty() ? std::vector<std::string>{""} : in.materialPaths;
    mesh.info.bodyParts = {in.name};
    mesh.info.bodyModels = {{in.name}};
    return mesh;
}

std::uint8_t ColorByte(float value) { return std::uint8_t(std::lround(std::clamp(value, 0.f, 1.f) * 255)); }
}

struct HeadlessViewer::Impl
{
    struct Readback
    {
        GLuint color = 0, depth = 0;
        GLsync fence = nullptr;
        int width = 0, height = 0;
        std::promise<Frame> promise;
    };

    // Shared with callers
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::function<void()>> tasks;
    bool stopping = false;
    std::thread thread;

    // Render thread only
    std::optional<GlContext> context;
    HostGl gl;
    std::string rendererName;
    GLuint framebuffer = 0, color = 0, depth = 0;
    int width = 0, height = 0;
    std::string shaderDirectory;
    ViewportSettings settings;
    std::unique_ptr<ModelRenderer> renderer;
    std::string modelPath;
    std::vector<std::string> materialNames, materialPaths;
    std::vector<FlexController> controllers;
    MdlEyeSettings eyes;                 // the loaded model's, before setEyeball / setMaxEyeDeflection edits
    std::vector<matrix3x4_t> poseToBone; // the loaded model's inverse bind pose, for setEyeball
    std::map<int, JiggleParams> originalJiggles; // only bones edited since load
    std::vector<std::string> errors;
    std::vector<std::pair<std::string, std::vector<std::string>>> reports; // per material: build error, ignored
    std::optional<std::pair<VMatrix, VMatrix>> view;
    std::deque<Readback> readbacks;

    Impl()
    {
        settings.reportError = [this](std::string_view error) { errors.emplace_back(error); };
        settings.reportMaterial = [this](int index, std::string_view error, const std::vector<std::string> &ignored) {
            if (index >= 0 && size_t(index) < reports.size())
                reports[index] = {std::string(error), ignored};
        };
        thread = std::thread([this] { loop(); });
    }

    ~Impl()
    {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        thread.join();
    }

    void post(std::function<void()> task)
    {
        {
            std::lock_guard lock(mutex);
            tasks.push_back(std::move(task));
        }
        wake.notify_one();
    }

    // Runs `f` on the render thread and returns its result, rethrowing its exception.
    template<class F> auto run(F f) -> decltype(f())
    {
        using Result = decltype(f());
        auto task = std::make_shared<std::packaged_task<Result()>>(std::move(f));
        auto future = task->get_future();
        post([task] { (*task)(); });
        return future.get();
    }

    void loop()
    {
        for (;;)
        {
            std::function<void()> task;
            {
                std::unique_lock lock(mutex);
                const auto ready = [&] { return stopping || !tasks.empty(); };
                if (readbacks.empty())
                    wake.wait(lock, ready);
                else
                    wake.wait_for(lock, std::chrono::milliseconds(1), ready);
                if (!tasks.empty())
                {
                    task = std::move(tasks.front());
                    tasks.pop_front();
                }
                else if (stopping)
                    break;
            }
            if (task)
                task();
            if (context)
                finishReadbacks(false);
        }
        if (context)
        {
            finishReadbacks(true);
            renderer.reset();
            settings.animation.reset();
            deleteTargets();
        }
        context.reset();
    }

    void start(int w, int h)
    {
        context.emplace();
        gl.load(*context);
        if (const auto *name = gl.glGetString(GL_RENDERER))
            rendererName = reinterpret_cast<const char *>(name);
        resizeTargets(w, h);
    }

    void resizeTargets(int w, int h)
    {
        if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
            throw std::invalid_argument("frame size must be 1..16384 pixels");
        if (!framebuffer)
        {
            gl.glGenFramebuffers(1, &framebuffer);
            gl.glGenRenderbuffers(1, &color);
            gl.glGenRenderbuffers(1, &depth);
        }
        gl.glBindRenderbuffer(GL_RENDERBUFFER, color);
        gl.glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h);
        gl.glBindRenderbuffer(GL_RENDERBUFFER, depth);
        gl.glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
        gl.glBindRenderbuffer(GL_RENDERBUFFER, 0);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
        gl.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
        if (gl.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error(std::format("could not allocate a {}x{} offscreen framebuffer", w, h));
        width = w;
        height = h;
        if (renderer)
            renderer->resize(w, h);
    }

    void deleteTargets()
    {
        if (!framebuffer)
            return;
        gl.glDeleteFramebuffers(1, &framebuffer);
        const GLuint buffers[] = {color, depth};
        gl.glDeleteRenderbuffers(2, buffers);
        framebuffer = 0;
    }

    ModelRenderer &active()
    {
        if (!renderer)
            throw std::runtime_error("no mesh or model loaded");
        return *renderer;
    }

    void install(MdlMesh mesh, const std::string &path)
    {
        errors.clear();
        auto created = std::make_unique<ModelRenderer>(
            ModelRenderer::Options{{}, {}, path, mesh.textures.empty() ? std::string() : shaderDirectory}, std::move(mesh), &settings);
        if (renderer && !view)
            created->inheritOrbitCamera(*renderer);
        renderer.reset();
        gl.glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        created->initialize(&ResolveFrom, &*context);
        if (!errors.empty())
            throw std::runtime_error(errors.front());
        created->resize(width, height);
        if (view)
            created->setViewProjection(view->first, view->second);
        renderer = std::move(created);
    }

    void draw()
    {
        auto &target = active();
        errors.clear();
        gl.glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl.glViewport(0, 0, width, height);
        target.render();
        if (!errors.empty())
            throw std::runtime_error(errors.front());
    }

    GLuint pack(GLenum format, GLenum type, size_t bytes)
    {
        GLuint buffer = 0;
        gl.glGenBuffers(1, &buffer);
        gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
        gl.glBufferData(GL_PIXEL_PACK_BUFFER, GLsizeiptr(bytes), nullptr, GL_STREAM_READ);
        gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
        gl.glReadPixels(0, 0, width, height, format, type, nullptr);
        gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        return buffer;
    }

    template<class T> std::vector<T> unpack(GLuint buffer, size_t count)
    {
        std::vector<T> values(count);
        gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
        const void *data = gl.glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, GLsizeiptr(count * sizeof(T)), GL_MAP_READ_BIT);
        if (!data)
        {
            gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            throw std::runtime_error("could not map the readback buffer");
        }
        std::memcpy(values.data(), data, count * sizeof(T));
        gl.glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        return values;
    }

    void requestFrame(bool withDepth, std::promise<Frame> &promise)
    {
        draw();
        Readback readback;
        readback.width = width;
        readback.height = height;
        const size_t area = size_t(width) * height;
        readback.color = pack(GL_RGBA, GL_UNSIGNED_BYTE, area * 4);
        if (withDepth)
            readback.depth = pack(GL_DEPTH_COMPONENT, GL_FLOAT, area * sizeof(float));
        readback.fence = gl.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        gl.glFlush();
        if (!readback.fence)
            throw std::runtime_error("could not create a readback fence");
        readback.promise = std::move(promise);
        readbacks.push_back(std::move(readback));
    }

    // Completes readbacks whose GPU work finished, in request order; `wait` blocks for all of them.
    void finishReadbacks(bool wait)
    {
        while (!readbacks.empty())
        {
            auto &readback = readbacks.front();
            const GLenum status = gl.glClientWaitSync(readback.fence, GL_SYNC_FLUSH_COMMANDS_BIT, wait ? 10'000'000'000ull : 0);
            if (status == GL_TIMEOUT_EXPIRED && !wait)
                return;
            try
            {
                if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
                    throw std::runtime_error("the GPU did not finish the frame");
                Frame frame;
                frame.width = readback.width;
                frame.height = readback.height;
                const size_t area = size_t(frame.width) * frame.height;
                frame.rgba = unpack<std::uint8_t>(readback.color, area * 4);
                if (readback.depth)
                    frame.depth = unpack<float>(readback.depth, area);
                readback.promise.set_value(std::move(frame));
            }
            catch (...)
            {
                readback.promise.set_exception(std::current_exception());
            }
            gl.glDeleteSync(readback.fence);
            const GLuint buffers[] = {readback.color, readback.depth};
            gl.glDeleteBuffers(readback.depth ? 2 : 1, buffers);
            readbacks.pop_front();
        }
    }

    Material material(size_t index)
    {
        Material out;
        out.name = materialNames[index];
        try
        {
            const auto asset = assetOf(index);
            auto source = ReadMaterialSource(modelPath, out.name, materialPaths, asset.get());
            if (asset)
                out.vmtText = asset->vmt;
            out.vmt = std::move(source.vmt);
            out.shader = std::move(source.shader);
            out.params = std::move(source.params);
        }
        catch (const std::runtime_error &error)
        {
            out.error = error.what();
        }
        if (index < settings.materialEdits.size())
            out.edits = settings.materialEdits[index];
        if (index < reports.size() && (!reports[index].first.empty() || out.error.empty()))
        {
            out.error = reports[index].first;
            out.ignored = reports[index].second;
        }
        return out;
    }

    std::shared_ptr<const hlmv::MaterialContent> assetOf(size_t index) const
    {
        const auto &assets = settings.materialAssets;
        return index < assets.size() && assets[index] ? assets[index]->load() : nullptr;
    }

    // Applies material state changes now: the renderer rebuilds edited materials when it draws.
    Material rebuild(size_t index)
    {
        ++settings.materialRevision;
        draw();
        return material(index);
    }

    void resetModelState()
    {
        originalJiggles.clear();
        settings.materialEdits.clear();
        settings.materialAssets.clear();
    }

    size_t materialIndex(int index) const
    {
        if (index < 0 || size_t(index) >= materialNames.size())
            throw std::out_of_range("material index out of range");
        return size_t(index);
    }
};

HeadlessViewer::HeadlessViewer(int width, int height, std::string_view shaderDirectory) : d(std::make_unique<Impl>())
{
    d->shaderDirectory = FindSfmShaderDirectory(shaderDirectory);
    if (!shaderDirectory.empty() && d->shaderDirectory.empty())
        throw std::runtime_error(std::format("no SFM shaders (platform/shaders/fxc) under {}", shaderDirectory));
    InitHlmvMath();
    d->run([&] { d->start(width, height); });
}

HeadlessViewer::~HeadlessViewer() = default;

std::string HeadlessViewer::rendererName() const { return d->rendererName; }

void HeadlessViewer::loadMesh(const Mesh &input)
{
    auto mesh = HostMesh(input);
    d->run([&] {
        std::string path;
        if (!mesh.textures.empty())
        {
            if (d->shaderDirectory.empty())
                throw std::invalid_argument("a mesh with materials needs the SFM shader directory");
            if (!input.materialAssets.empty() && input.materialAssets.size() != mesh.textures.size())
                throw std::invalid_argument("mesh material bindings must match the material slot count");
            if (input.name.empty() || input.name.find_first_of("/\\") != std::string::npos)
                throw std::invalid_argument("a mesh with materials needs a plain file name");
            if (!input.gameDirectory.empty())
                path = vstd::paths::to_utf8((vstd::paths::to_fs(input.gameDirectory) / "models" / vstd::paths::to_fs(input.name + ".mdl")).lexically_normal());
            else if (input.materialAssets.empty() || std::ranges::any_of(input.materialAssets, [](const auto &asset) { return !asset; }))
                throw std::invalid_argument("named mesh materials need a game directory");
        }
        auto &s = d->settings;
        s.animation.reset();
        s.bodygroups.assign(1, 0);
        s.skin = 0;
        s.flexRaw.clear();
        d->resetModelState();
        s.materialAssets = input.materialAssets;
        d->modelPath = path;
        d->materialNames = mesh.textures;
        d->materialPaths = mesh.materialPaths;
        d->controllers.clear();
        d->reports.assign(mesh.textures.size(), {});
        d->install(std::move(mesh), path);
    });
}

HeadlessViewer::ModelInfo HeadlessViewer::loadModel(std::string_view path)
{
    return d->run([&] {
        if (d->shaderDirectory.empty())
            throw std::runtime_error("loading an MDL needs the SFM shader directory");
        std::string file(path);
        auto &s = d->settings;
        d->resetModelState();
        auto mesh = LoadViewerModel(file, s);
        ResetViewerFlex(s, mesh.flex.controllers);
        ModelInfo info;
        info.bones = mesh.info.bones;
        info.materials = mesh.textures;
        info.bodyParts = mesh.info.bodyParts;
        info.skinned = !mesh.weights.empty();
        for (const auto &controller : mesh.flex.controllers)
            info.controllers.push_back({controller.name, controller.min, controller.max});
        if (s.animation)
            for (int i = 0; i < s.animation->SequenceCount(); ++i)
                info.sequences.push_back(s.animation->SequenceName(i));
        d->modelPath = file;
        d->materialNames = mesh.textures;
        d->materialPaths = mesh.materialPaths;
        d->controllers = mesh.flex.controllers;
        d->eyes = mesh.eyes;
        d->poseToBone = mesh.poseToBone;
        d->reports.assign(mesh.textures.size(), {});
        d->install(std::move(mesh), file);
        return info;
    });
}

void HeadlessViewer::resize(int width, int height) { d->run([&] { d->resizeTargets(width, height); }); }

void HeadlessViewer::setBackground(const Vector &color)
{
    d->run([&] { d->settings.background = {ColorByte(color.x), ColorByte(color.y), ColorByte(color.z)}; });
}

void HeadlessViewer::setOrbitCamera(float yaw, float pitch, float zoom, const Vector &pan)
{
    d->run([&] {
        d->active().setCamera(yaw, pitch, zoom, pan);
        d->view.reset();
    });
}

void HeadlessViewer::setViewProjection(const VMatrix &view, const VMatrix &projection)
{
    d->run([&] {
        if (d->renderer)
            d->renderer->setViewProjection(view, projection);
        d->view = std::pair{view, projection};
    });
}

void HeadlessViewer::setLight(const Vector &direction, const Vector &color, const Vector &ambient)
{
    const ViewerLight light{direction, color, 0, true};
    setLights(std::span(&light, 1), ambient);
}

void HeadlessViewer::setLights(std::span<const ViewerLight> lights, const Vector &ambient)
{
    if (lights.size() > MaxViewerLights)
        throw std::invalid_argument("expected zero to four lights");
    if (!ambient.IsValid())
        throw std::invalid_argument("ambient must be finite");
    ViewerLighting lighting;
    lighting.count = unsigned(lights.size());
    lighting.ambient = ambient;
    for (size_t i = 0; i < lights.size(); ++i)
    {
        auto light = lights[i];
        if (!light.vector.IsValid() || !light.color.IsValid() ||
            !std::isfinite(light.quadratic) || light.quadratic < 0)
            throw std::invalid_argument("light vectors and colors must be finite, quadratic falloff finite and nonnegative");
        if (light.directional)
        {
            const float length = light.vector.Length();
            if (!(length > 0) || !std::isfinite(length))
                throw std::invalid_argument("directional lights need a finite nonzero direction");
            light.vector *= 1.f / length;
        }
        lighting.lights[i] = light;
    }
    d->run([&] { d->settings.hostLighting = lighting; });
}

void HeadlessViewer::setPose(std::span<const matrix3x4_t> boneToModel, bool jiggle)
{
    d->run([&] { d->active().setPose(boneToModel, jiggle); });
}

std::map<int, JiggleParams> HeadlessViewer::jiggles() const
{
    return d->run([&] {
        std::map<int, JiggleParams> rules;
        if (const auto &anim = d->settings.animation)
            for (int bone = 0; bone < anim->BoneCount(); ++bone)
                if (const auto params = anim->GetJiggle(bone))
                    rules.emplace(bone, *params);
        return rules;
    });
}

void HeadlessViewer::setJiggle(int bone, const std::optional<JiggleParams> &params)
{
    if (params)
    {
        const auto &p = *params;
        constexpr auto flags = JiggleParams::Flexible | JiggleParams::Rigid | JiggleParams::YawConstraint |
            JiggleParams::PitchConstraint | JiggleParams::AngleConstraint | JiggleParams::LengthConstraint | JiggleParams::BaseSpring;
        const float values[] = {p.length, p.tipMass, p.yawStiffness, p.yawDamping, p.pitchStiffness, p.pitchDamping,
            p.alongStiffness, p.alongDamping, p.angleLimit, p.minYaw, p.maxYaw, p.yawFriction, p.yawBounce, p.minPitch,
            p.maxPitch, p.pitchFriction, p.pitchBounce, p.baseMass, p.baseStiffness, p.baseDamping, p.baseMinLeft,
            p.baseMaxLeft, p.baseLeftFriction, p.baseMinUp, p.baseMaxUp, p.baseUpFriction, p.baseMinForward,
            p.baseMaxForward, p.baseForwardFriction};
        const auto tip = p.flags & (JiggleParams::Flexible | JiggleParams::Rigid);
        if ((p.flags & ~flags) || tip == (JiggleParams::Flexible | JiggleParams::Rigid) ||
            (tip && p.length <= 0) || !std::ranges::all_of(values, [](float v) { return std::isfinite(v); }))
            throw std::invalid_argument("invalid jiggle flags, tip length, or non-finite parameter");
    }
    d->run([&] {
        const auto &anim = d->settings.animation;
        const auto current = anim ? anim->GetJiggle(bone) : std::nullopt;
        if (!current)
            throw std::out_of_range("bone has no jiggle rule");
        if (params)
        {
            d->originalJiggles.try_emplace(bone, *current);
            anim->SetJiggle(bone, params);
        }
        else if (const auto saved = d->originalJiggles.find(bone); saved != d->originalJiggles.end())
        {
            anim->SetJiggle(bone, saved->second);
            d->originalJiggles.erase(saved);
        }
    });
}

void HeadlessViewer::setFlexControllers(std::span<const float> values)
{
    d->run([&] {
        if (values.size() != d->controllers.size())
            throw std::invalid_argument("expected one value per flex controller");
        auto &s = d->settings;
        s.flexRaw.resize(values.size());
        for (size_t i = 0; i < values.size(); ++i)
        {
            if (!std::isfinite(values[i]))
                throw std::invalid_argument("flex controller values must be finite");
            s.flexRaw[i] = ViewerFlexRaw(d->controllers[i], values[i]);
        }
        ++s.flexRevision;
    });
}

void HeadlessViewer::setSequence(int sequence)
{
    d->run([&] {
        auto &animation = d->settings.animation;
        if (!animation || sequence < 0 || sequence >= animation->SequenceCount())
            throw std::out_of_range("sequence index out of range");
        animation->SetSequence(sequence);
    });
}

void HeadlessViewer::advance(float seconds)
{
    d->run([&] {
        if (!std::isfinite(seconds) || seconds < 0)
            throw std::invalid_argument("advance needs a finite, non-negative time step");
        if (auto &animation = d->settings.animation; animation && seconds > 0)
        {
            animation->Advance(seconds, d->settings.speedScale);
            if (d->renderer)
                d->renderer->stepHostJiggle();
        }
    });
}

void HeadlessViewer::setSkin(int skin) { d->run([&] { d->settings.skin = std::max(skin, 0); }); }

void HeadlessViewer::setBodygroup(int bodyPart, int model)
{
    d->run([&] {
        auto &groups = d->settings.bodygroups;
        if (bodyPart < 0 || size_t(bodyPart) >= groups.size() || model < 0)
            throw std::out_of_range("body part or submodel out of range");
        groups[bodyPart] = model;
    });
}

void HeadlessViewer::setEyeLook(bool enabled) { d->run([&] { d->settings.eyeLook = enabled; }); }

void HeadlessViewer::setAmbientOcclusion(bool enabled, float radius, float strength, float bias)
{
    d->run([&] {
        d->settings.ambientOcclusion = enabled ? std::optional(AmbientOcclusionSettings{radius, strength, bias}) : std::nullopt;
    });
}

void HeadlessViewer::setEyeball(size_t eyeball, int bone, const Vector &position, float diameter, float zAngleDegrees,
                                float pupilScale)
{
    d->run([&] {
        auto &edits = d->settings.eyeEdits;
        if (!edits)
            edits = d->eyes;
        if (eyeball >= edits->eyeballs.size())
            throw std::out_of_range("eyeball index out of range");
        edits->eyeballs[eyeball] = CompileEyeball(d->poseToBone, edits->eyeballs[eyeball], bone, position, diameter,
                                                  zAngleDegrees, pupilScale);
    });
}

void HeadlessViewer::setMaxEyeDeflection(float cosine)
{
    if (!std::isfinite(cosine) || std::abs(cosine) > 1.f)
        throw std::invalid_argument("the max eye deflection cosine must be within -1..1");
    d->run([&] {
        auto &edits = d->settings.eyeEdits;
        if (!edits)
            edits = d->eyes;
        edits->maxDeflection = cosine;
    });
}

std::vector<HeadlessViewer::Material> HeadlessViewer::materials() const
{
    return d->run([&] {
        std::vector<Material> out;
        for (size_t i = 0; i < d->materialNames.size(); ++i)
            out.push_back(d->material(i));
        return out;
    });
}

HeadlessViewer::Material HeadlessViewer::setMaterialParams(int index, const MaterialEdits &edits)
{
    return d->run([&] {
        const auto i = d->materialIndex(index);
        auto &s = d->settings;
        s.materialEdits.resize(d->materialNames.size());
        s.materialEdits[i] = edits;
        return d->rebuild(i);
    });
}

HeadlessViewer::Material HeadlessViewer::setMaterialVmt(int index, std::string_view vmtText)
{
    return d->run([&] {
        const auto i = d->materialIndex(index);
        auto &s = d->settings;
        s.materialAssets.resize(d->materialNames.size());
        if (vmtText.empty())
            s.materialAssets[i].reset();
        else
        {
            auto [path, text] = ReadMaterialAsset(d->modelPath, d->materialNames[i], d->materialPaths);
            s.materialAssets[i] = std::make_shared<hlmv::MaterialAsset>(
                std::make_shared<hlmv::MaterialContent>(std::string(vmtText), std::move(path)));
        }
        return d->rebuild(i);
    });
}

void HeadlessViewer::saveMaterial(int index)
{
    d->run([&] {
        const auto i = d->materialIndex(index);
        const auto asset = d->assetOf(i);
        const auto source = ReadMaterialSource(d->modelPath, d->materialNames[i], d->materialPaths, asset.get());
        static const MaterialEdits none;
        SaveMaterialEdits(d->modelPath, source.vmt, i < d->settings.materialEdits.size() ? d->settings.materialEdits[i] : none,
                          asset ? std::string_view(asset->vmt) : std::string_view());
    });
}

std::pair<std::string, std::string> HeadlessViewer::materialSource(int index) const
{
    return d->run([&] { return ReadMaterialAsset(d->modelPath, d->materialNames[d->materialIndex(index)], d->materialPaths); });
}

HeadlessViewer::Material HeadlessViewer::setMaterial(int index, std::shared_ptr<hlmv::MaterialAsset> asset, bool rebuild)
{
    return d->run([&] {
        const auto i = d->materialIndex(index);
        auto &assets = d->settings.materialAssets;
        assets.resize(d->materialNames.size());
        assets[i] = std::move(asset);
        return rebuild ? d->rebuild(i) : Material{};
    });
}

std::future<HeadlessViewer::Frame> HeadlessViewer::requestFrame(bool depth)
{
    auto promise = std::make_shared<std::promise<Frame>>();
    auto future = promise->get_future();
    d->post([this, depth, promise] {
        try
        {
            d->requestFrame(depth, *promise);
        }
        catch (...)
        {
            promise->set_exception(std::current_exception());
        }
    });
    return future;
}
