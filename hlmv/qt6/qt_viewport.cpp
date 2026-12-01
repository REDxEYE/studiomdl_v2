#include "qt_viewport.h"
#include "qt_types.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPainter>
#include <QSurfaceFormat>
#include <QWheelEvent>

QtViewport::QtViewport(ModelRenderer::Options options, MdlMesh mesh, ViewportSettings *settings)
    : m_animationClockOutside(settings && bool(settings->animation))
{
    setWindowTitle(options.modelPath.empty() ? QStringLiteral("SFM shader probe") :
        QStringLiteral("SFM model preview — ") + QFileInfo(ToQt(options.modelPath)).fileName());
    resize(640, 480);
    m_renderer = std::make_unique<ModelRenderer>(std::move(options), std::move(mesh), settings);
    connect(&m_redraw, &QTimer::timeout, this, qOverload<>(&QtViewport::update));
}

QtViewport::~QtViewport()
{
    if (context())
        makeCurrent();
    m_renderer.reset();
    if (context())
        doneCurrent();
}

void QtViewport::initializeGL()
{
    m_renderer->initialize([](void *context, const char *entry) {
        return static_cast<QOpenGLContext *>(context)->getProcAddress(entry);
    }, context());
    finishCheck();
}

void QtViewport::paintGL()
{
    m_renderer->render();
    {
        std::optional<QPainter> painter;
        m_renderer->boneLabels([&](float x, float y, std::string_view name) {
            if (!painter)
            {
                painter.emplace(this);
                painter->setPen(Qt::white);
            }
            painter->drawText(QPointF(x, y), QStringLiteral("~") + ToQt(name));
        });
    }
    const bool needsTimer = m_renderer->animating() && !m_animationClockOutside;
    if (needsTimer && !m_redraw.isActive())
        m_redraw.start(16);
    else if (!needsTimer && m_redraw.isActive())
        m_redraw.stop();
    finishCheck();
}

void QtViewport::finishCheck()
{
    if (const auto code = m_renderer->exitCode(); code && !m_finished)
    {
        m_finished = true;
        // Showing the widget may render synchronously before app.exec().
        QMetaObject::invokeMethod(QCoreApplication::instance(), [code = *code] { QCoreApplication::exit(code); },
                                  Qt::QueuedConnection);
    }
}

void QtViewport::resizeGL(int width, int height) { m_renderer->resize(width, height); }
void QtViewport::mousePressEvent(QMouseEvent *event)
{
    m_mouse = event->position();
    if (event->button() != Qt::LeftButton)
        return;
    if (event->modifiers() & Qt::ControlModifier)
        m_renderer->endBoneRotation();
    else if (m_renderer->beginBoneRotation(m_mouse.x() / width(), m_mouse.y() / height()))
        update();
}

void QtViewport::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
    {
        m_renderer->endBoneRotation();
        update();
    }
}

void QtViewport::mouseMoveEvent(QMouseEvent *event)
{
    const auto delta = event->position() - m_mouse;
    m_mouse = event->position();
    using Drag = ModelRenderer::Drag;
    if (event->buttons() & Qt::LeftButton)
    {
        if (m_renderer->dragBoneRotation(delta.x() / width(), delta.y() / height()))
        {
            update();
            return;
        }
        if (m_renderer->drag(event->modifiers() & Qt::ControlModifier ? Drag::Light : Drag::Orbit, delta.x(), delta.y()))
            update();
    }
    else if ((event->buttons() & (Qt::MiddleButton | Qt::RightButton)) && m_renderer->drag(Drag::Pan, delta.x(), delta.y()))
        update();
}

void QtViewport::wheelEvent(QWheelEvent *event)
{
    if (m_renderer->wheel(event->angleDelta().y()))
        update();
}

void ConfigureSfmViewport()
{
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(2, 1); // GLSL 1.20 uses compatibility built-ins.
    format.setDepthBufferSize(24);
    QSurfaceFormat::setDefaultFormat(format);
}

std::unique_ptr<QtViewport> CreateSfmVcsViewport(const QString &shaderDirectory, const QString &modelPath, MdlMesh mesh,
                                                bool check, ViewportSettings &settings)
{
    // Keep the Qt-composited FBO: a desktop GL QWindow embedded on NVIDIA Wayland did not present.
    return std::make_unique<QtViewport>(ModelRenderer::Options{.modelPath = FromQt(modelPath),
        .shaderDirectory = FromQt(shaderDirectory), .check = check}, std::move(mesh), &settings);
}
