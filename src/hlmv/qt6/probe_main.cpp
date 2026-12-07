#include "qt_viewport.h"
#include "qt_types.h"

#include <exception>

#include <QDebug>
#include <QApplication>

int main(int argc, char **argv)
{
    ConfigureSfmViewport();
    QApplication app(argc, argv); // the viewport is a QOpenGLWidget
    auto args = app.arguments();
    const bool check = args.removeOne(QStringLiteral("--check"));
    const bool checker = args.removeOne(QStringLiteral("--checker"));
    const auto count = args.size();
    if ((count != 3 && count != 4) || (checker && count != 4))
    {
        qCritical() << "usage: sfm_gl_probe <vertex GLSL> <fragment GLSL> [model.mdl [--checker]] [--check]";
        return 2;
    }

    const QString path = count == 4 ? args[3] : QString();
    try
    {
        auto window = std::make_unique<QtViewport>(ModelRenderer::Options{FromQt(args[1]), FromQt(args[2]),
            FromQt(path), {}, check, checker}, path.isEmpty() ? MdlMesh{} : LoadMdlMesh(FromQt(path)));
        window->show();
        return app.exec();
    }
    catch (const std::exception &error)
    {
        qCritical().noquote() << error.what();
        return 1;
    }
}
