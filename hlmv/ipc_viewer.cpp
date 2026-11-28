#include "ipc_viewer.h"

#include <algorithm>
#include <cmath>
#include <exception>

#include <QApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMouseEvent>
#include <QWheelEvent>

#include "studio_anim.h"

namespace
{
QJsonObject Fail(const QString &error) { return {{"ok", false}, {"error", error}}; }

QJsonObject Ok(QJsonObject result = {})
{
    result.insert("ok", true);
    return result;
}

QColor ColorOf(const QJsonValue &value, const QColor &fallback)
{
    const auto rgb = value.toArray();
    return rgb.size() == 3 ? QColor(rgb[0].toInt(), rgb[1].toInt(), rgb[2].toInt()) : fallback;
}

QVector3D VectorOf(const QJsonValue &value, const QVector3D &fallback)
{
    const auto xyz = value.toArray();
    return xyz.size() == 3 ? QVector3D(float(xyz[0].toDouble()), float(xyz[1].toDouble()), float(xyz[2].toDouble()))
                           : fallback;
}

int IndexOf(const QStringList &names, const QJsonValue &value)
{
    if (value.isDouble())
        return value.toInt(-1) < names.size() ? value.toInt(-1) : -1;
    return int(names.indexOf(value.toString(), 0, Qt::CaseInsensitive));
}

Qt::MouseButton Button(const QString &name)
{
    if (name == QLatin1String("middle"))
        return Qt::MiddleButton;
    if (name == QLatin1String("right"))
        return Qt::RightButton;
    return Qt::LeftButton;
}

Qt::KeyboardModifiers Modifiers(const QJsonValue &value)
{
    Qt::KeyboardModifiers modifiers;
    for (const auto &name : value.toArray())
    {
        const auto key = name.toString();
        if (key == QLatin1String("ctrl"))
            modifiers |= Qt::ControlModifier;
        else if (key == QLatin1String("shift"))
            modifiers |= Qt::ShiftModifier;
        else if (key == QLatin1String("alt"))
            modifiers |= Qt::AltModifier;
    }
    return modifiers;
}
} // namespace

IpcViewer::IpcViewer(QString shaderDirectory) : m_shaderDirectory(std::move(shaderDirectory))
{
    m_settings.reportError = [this](const QString &error) { m_errors.append(error); };
    m_settings.reportMaterial = [this](int index, const QString &error, const QStringList &) {
        if (!error.isEmpty())
            m_errors.append(QStringLiteral("material %1: %2").arg(index).arg(error));
    };
    QObject::connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (auto *socket = m_server.nextPendingConnection())
        {
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [this, socket] {
                while (socket->canReadLine())
                {
                    QJsonParseError parse{};
                    const auto request = QJsonDocument::fromJson(socket->readLine(), &parse);
                    QJsonObject reply;
                    if (parse.error != QJsonParseError::NoError || !request.isObject())
                        reply = Fail(QStringLiteral("request is not a JSON object: ") + parse.errorString());
                    else
                    {
                        try
                        {
                            reply = Handle(request.object());
                        }
                        catch (const std::exception &error)
                        {
                            reply = Fail(QString::fromUtf8(error.what()));
                        }
                    }
                    socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
                    socket->flush();
                    if (request.object().value("cmd").toString() == QLatin1String("quit"))
                        QMetaObject::invokeMethod(qApp, [] { QCoreApplication::quit(); }, Qt::QueuedConnection);
                }
            });
        }
    });
}

bool IpcViewer::Listen(const QString &socket, QString &error)
{
    QLocalServer::removeServer(socket);
    if (m_server.listen(socket))
        return true;
    error = m_server.errorString();
    return false;
}

ViewportControl &IpcViewer::Control() const
{
    auto *control = dynamic_cast<ViewportControl *>(m_viewport.get());
    if (!control)
        throw std::runtime_error("no model loaded");
    return *control;
}

QJsonObject IpcViewer::Handle(const QJsonObject &request)
{
    const auto command = request.value("cmd").toString();
    if (command == QLatin1String("load"))
        return Load(request.value("path").toString());
    if (command == QLatin1String("quit"))
        return Ok();
    if (!m_viewport)
        return Fail(QStringLiteral("no model loaded"));
    if (command == QLatin1String("settings"))
        return Settings(request);
    if (command == QLatin1String("flex"))
        return Flex(request);
    if (command == QLatin1String("sequence"))
        return Sequence(request);
    if (command == QLatin1String("pose"))
        return Pose(request);
    if (command == QLatin1String("advance"))
    {
        if (m_settings.animation)
            m_settings.animation->Advance(float(request.value("seconds").toDouble()), m_settings.speedScale);
        m_viewport->update();
        return Ok();
    }
    if (command == QLatin1String("camera"))
        return Camera(request);
    if (command == QLatin1String("resize"))
    {
        m_size = QSize(request.value("width").toInt(m_size.width()), request.value("height").toInt(m_size.height()));
        m_viewport->resize(m_size);
        return Ok();
    }
    if (command == QLatin1String("mouse") || command == QLatin1String("wheel"))
        return Mouse(request, command == QLatin1String("wheel"));
    if (command == QLatin1String("render"))
        return Render(request);
    if (command == QLatin1String("state"))
        return State();
    return Fail(QStringLiteral("unknown command '%1'").arg(command));
}

QJsonObject IpcViewer::Load(const QString &path)
{
    // The same steps as MDLViewer::LoadModelFile and ControlPanel::OnLoadModel, without the panels
    MdlMesh mesh = LoadMdlMesh(path);
    try
    {
        m_settings.animation = std::make_shared<StudioAnimation>(path);
    }
    catch (const std::exception &)
    {
        m_settings.animation.reset();
    }
    m_errors.clear();
    m_info = mesh.info;
    m_controllers = mesh.flex.controllers;
    m_settings.bodygroups.assign(m_info.bodyParts.size(), 0);
    m_settings.skin = 0;
    m_settings.hitboxSets = mesh.hitboxSets;
    m_settings.flexRaw.assign(m_controllers.size(), 0.f);
    for (size_t i = 0; i < m_controllers.size(); ++i)
    {
        const auto &controller = m_controllers[i];
        if (controller.min != controller.max)
            m_settings.flexRaw[i] = std::clamp(-controller.min / (controller.max - controller.min), 0.f, 1.f);
    }
    ++m_settings.flexRevision;
    m_settings.materialEdits.assign(mesh.textures.size(), {});
    ++m_settings.materialRevision;
    QJsonArray sequences, controllers;
    for (const auto &name : m_info.sequences)
        sequences.append(name);
    for (const auto &controller : m_controllers)
        controllers.append(controller.name);
    const int eyeballs = int(mesh.eyeballs.size());

    m_viewport = CreateSfmVcsViewport(m_shaderDirectory, path, std::move(mesh), false, m_settings);
    m_viewport->resize(m_size);
    m_viewport->show();
    return Ok({{"sequences", sequences}, {"flexControllers", controllers},
               {"attachments", QJsonArray::fromStringList(m_info.attachments)},
               {"bones", QJsonArray::fromStringList(m_info.bones)},
               {"bodyParts", QJsonArray::fromStringList(m_info.bodyParts)}, {"eyeballs", eyeballs}});
}

QJsonObject IpcViewer::Settings(const QJsonObject &request)
{
    auto &s = m_settings;
    const auto flag = [&](const char *key, bool &field) { field = request.value(key).toBool(field); };
    flag("eyeLook", s.eyeLook);
    flag("specular", s.specular);
    flag("wireframe", s.wireframe);
    flag("wireframeOverlay", s.wireframeOverlay);
    flag("showBones", s.showBones);
    flag("showAttachments", s.showAttachments);
    flag("showHitboxes", s.showHitboxes);
    flag("showNormals", s.showNormals);
    flag("showTangents", s.showTangents);
    flag("showOriginAxis", s.showOriginAxis);
    flag("showBoneNames", s.showBoneNames);
    s.originAxisLength = float(request.value("originAxisLength").toDouble(s.originAxisLength));
    s.highlightBone = request.value("highlightBone").toInt(s.highlightBone);
    s.skin = request.value("skin").toInt(s.skin);
    s.fov = float(request.value("fov").toDouble(s.fov));
    s.speedScale = float(request.value("speedScale").toDouble(s.speedScale));
    s.background = ColorOf(request.value("background"), s.background);
    s.light = ColorOf(request.value("light"), s.light);
    s.ambient = ColorOf(request.value("ambient"), s.ambient);
    const auto bodygroups = request.value("bodygroups").toArray();
    for (qsizetype i = 0; i < bodygroups.size() && size_t(i) < s.bodygroups.size(); ++i)
        s.bodygroups[i] = bodygroups[i].toInt();
    m_viewport->update();
    return Ok();
}

QJsonObject IpcViewer::Flex(const QJsonObject &request)
{
    if (request.value("reset").toBool())
        for (size_t i = 0; i < m_controllers.size(); ++i)
        {
            const auto &controller = m_controllers[i];
            m_settings.flexRaw[i] = controller.min != controller.max
                ? std::clamp(-controller.min / (controller.max - controller.min), 0.f, 1.f) : 0.f;
        }
    const bool raw = request.value("raw").toBool();
    const auto values = request.value("values").toObject();
    for (auto it = values.begin(); it != values.end(); ++it)
    {
        const auto found = std::ranges::find_if(m_controllers, [&](const FlexController &controller) {
            return controller.name.compare(it.key(), Qt::CaseInsensitive) == 0;
        });
        if (found == m_controllers.end())
            return Fail(QStringLiteral("no flex controller '%1'").arg(it.key()));
        float value = float(it.value().toDouble());
        if (!raw && found->min != found->max)
            value = (value - found->min) / (found->max - found->min);
        m_settings.flexRaw[found - m_controllers.begin()] = std::clamp(value, 0.f, 1.f);
    }
    ++m_settings.flexRevision;
    m_viewport->update();
    return Ok();
}

QJsonObject IpcViewer::Sequence(const QJsonObject &request)
{
    auto *animation = m_settings.animation.get();
    if (!animation)
        return Fail(QStringLiteral("the model has no animation data"));
    const int layer = request.value("layer").toInt(0);
    if (layer < 0 || layer > StudioAnimation::MaxLayers)
        return Fail(QStringLiteral("layer %1 out of range").arg(layer));
    if (request.contains("sequence"))
    {
        const int sequence = IndexOf(m_info.sequences, request.value("sequence"));
        if (sequence < 0)
            return Fail(QStringLiteral("no sequence %1").arg(request.value("sequence").toVariant().toString()));
        if (layer == 0)
            animation->SetSequence(sequence);
        else
            animation->SetOverlaySequence(layer - 1, sequence, float(request.value("weight").toDouble(1.0)));
    }
    if (request.contains("frame"))
        animation->SetFrame(layer, request.value("frame").toInt());
    m_viewport->update();
    return Ok({{"frame", animation->GetFrame(layer)}, {"maxFrame", animation->GetMaxFrame(layer)}});
}

QJsonObject IpcViewer::Pose(const QJsonObject &request)
{
    auto *animation = m_settings.animation.get();
    if (!animation)
        return Fail(QStringLiteral("the model has no animation data"));
    QStringList names;
    for (int i = 0; i < animation->PoseParameterCount(); ++i)
        names.append(animation->PoseParameterName(i));
    const auto values = request.value("values").toObject();
    QJsonObject applied;
    for (auto it = values.begin(); it != values.end(); ++it)
    {
        const int index = int(names.indexOf(it.key(), 0, Qt::CaseInsensitive));
        if (index < 0)
            return Fail(QStringLiteral("no pose parameter '%1'").arg(it.key()));
        applied.insert(it.key(), animation->SetPoseParameter(index, float(it.value().toDouble())));
    }
    m_viewport->update();
    return Ok({{"values", applied}});
}

QJsonObject IpcViewer::Camera(const QJsonObject &request)
{
    auto &control = Control();
    const auto camera = control.inspect().value("camera").toObject();
    const auto degrees = [&](const char *key) {
        return request.contains(key) ? float(qDegreesToRadians(request.value(key).toDouble()))
                                     : float(camera.value(key).toDouble());
    };
    control.setCamera(degrees("yaw"), degrees("pitch"), float(request.value("zoom").toDouble(camera.value("zoom").toDouble())),
                      VectorOf(request.value("pan"), VectorOf(camera.value("pan"), {})));
    return Ok();
}

QJsonObject IpcViewer::Mouse(const QJsonObject &request, bool wheel)
{
    const QPointF position(request.value("x").toDouble(), request.value("y").toDouble());
    const auto global = m_viewport->mapToGlobal(position);
    const auto modifiers = Modifiers(request.value("modifiers"));
    if (wheel)
    {
        QWheelEvent event(position, global, {}, QPoint(0, request.value("delta").toInt(120)), m_buttons, modifiers,
                          Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(m_viewport.get(), &event);
        return Ok();
    }
    const auto type = request.value("type").toString();
    const auto button = Button(request.value("button").toString());
    QEvent::Type eventType = QEvent::MouseMove;
    Qt::MouseButton eventButton = Qt::NoButton;
    if (type == QLatin1String("press"))
    {
        eventType = QEvent::MouseButtonPress;
        eventButton = button;
        m_buttons |= button;
    }
    else if (type == QLatin1String("release"))
    {
        eventType = QEvent::MouseButtonRelease;
        eventButton = button;
        m_buttons &= ~button;
    }
    else if (type != QLatin1String("move"))
        return Fail(QStringLiteral("mouse type must be press, move or release"));
    QMouseEvent event(eventType, position, global, eventButton, m_buttons, modifiers);
    QCoreApplication::sendEvent(m_viewport.get(), &event);
    return Ok();
}

QJsonObject IpcViewer::Render(const QJsonObject &request)
{
    const QImage image = m_viewport->grabFramebuffer();
    const auto path = request.value("path").toString();
    if (!path.isEmpty() && !image.save(path))
        return Fail(QStringLiteral("could not save %1").arg(path));
    return Ok({{"width", image.width()}, {"height", image.height()}});
}

QJsonObject IpcViewer::State()
{
    m_viewport->grabFramebuffer(); // the state of a frame drawn with the current settings
    auto state = Control().inspect();
    state.insert("errors", QJsonArray::fromStringList(m_errors));
    return Ok(state);
}
