#pragma once

#include "viewport.h"

#include <QOpenGLWidget>
#include <QTimer>

class QtViewport final : public QOpenGLWidget
{
public:
    QtViewport(ModelRenderer::Options options, MdlMesh mesh, ViewportSettings *settings = nullptr);
    ~QtViewport() override;
    ModelRenderer &renderer() { return *m_renderer; }

private:
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int width, int height) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void finishCheck();

    QTimer m_redraw;
    QPointF m_mouse;
    bool m_finished = false;
    bool m_animationClockOutside = false;
    std::unique_ptr<ModelRenderer> m_renderer;
};

void ConfigureSfmViewport();
std::unique_ptr<QtViewport> CreateSfmVcsViewport(const QString &shaderDirectory, const QString &modelPath, MdlMesh mesh,
                                                bool check, ViewportSettings &settings);
