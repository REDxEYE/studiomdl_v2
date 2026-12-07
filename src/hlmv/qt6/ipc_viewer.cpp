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
#include "model_session.h"
#include "qt_types.h"

namespace
{
QJsonObject Fail(const QString &error) { return {{"ok", false}, {"error", error}}; }

QJsonObject Ok(QJsonObject result = {})
{
    result.insert("ok", true);
    return result;
}

RenderColor ColorOf(const QJsonValue &value, RenderColor fallback)
{
    const auto rgb = value.toArray();
    if (rgb.size() != 3)
        return fallback;
    const auto channel = [&](int i) { return std::uint8_t(std::clamp(rgb[i].toInt(), 0, 255)); };
    return {channel(0), channel(1), channel(2)};
}

Vector VectorOf(const QJsonValue &value, Vector fallback)
{
    const auto xyz = value.toArray();
    return xyz.size() == 3 ? Vector(float(xyz[0].toDouble()), float(xyz[1].toDouble()), float(xyz[2].toDouble()))
                           : fallback;
}

QJsonArray Json(Vector v) { return {v.x, v.y, v.z}; }
QJsonObject Json(const ViewportInspection &frame)
{
    const auto &c = frame.camera;
    QJsonObject camera{{"yaw", c.yaw}, {"pitch", c.pitch}, {"zoom", c.zoom}, {"fov", c.fov},
                       {"pan", Json(c.pan)}, {"eye", Json(c.eye)}, {"target", Json(c.target)}};
    QJsonArray attachments, eyes, controllers;
    for (const auto &a : frame.attachments)
        attachments.append(QJsonObject{{"name", ToQt(a.name)}, {"bone", ToQt(a.bone)}, {"origin", Json(a.origin)},
                                       {"x", Json(a.x)}, {"y", Json(a.y)}, {"z", Json(a.z)}});
    for (const auto &e : frame.eyes)
        eyes.append(QJsonObject{{"bone", ToQt(e.bone)}, {"origin", Json(e.origin)}, {"forward", Json(e.forward)},
                                {"radius", e.radius}, {"irisScale", e.irisScale}});
    for (const auto &f : frame.flexControllers)
        controllers.append(QJsonObject{{"name", ToQt(f.name)}, {"min", f.min}, {"max", f.max}, {"value", f.value}});
    QJsonObject result{{"camera", camera}, {"attachments", attachments}, {"eyes", eyes}, {"flexControllers", controllers},
                       {"maxEyeDeflection", frame.maxEyeDeflection}, {"bones", frame.bones},
                       {"materials", QJsonArray::fromStringList(ToQt(frame.materials))}};
    if (frame.eyeTarget)
        result.insert("eyeTarget", Json(*frame.eyeTarget));
    return result;
}

int IndexOf(const std::vector<std::string> &names, const QJsonValue &value)
{
    if (value.isDouble())
        return value.toInt(-1) < int(names.size()) ? value.toInt(-1) : -1;
    const auto name = value.toString();
    const auto match = std::ranges::find_if(names, [&](const auto &entry) { return ToQt(entry).compare(name, Qt::CaseInsensitive) == 0; });
    return match == names.end() ? -1 : int(match - names.begin());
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
    m_settings.reportError = [this](std::string_view error) { m_errors.append(ToQt(error)); };
    m_settings.reportMaterial = [this](int index, std::string_view error, const std::vector<std::string> &) {
        if (!error.empty())
            m_errors.append(QStringLiteral("material %1: %2").arg(index).arg(ToQt(error)));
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

ModelRenderer &IpcViewer::Control() const
{
    if (!m_viewport)
        throw std::runtime_error("no model loaded");
    return m_viewport->renderer();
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
    auto mesh = LoadViewerModel(FromQt(path), m_settings);
    m_errors.clear();
    m_info = mesh.info;
    m_controllers = mesh.flex.controllers;
    QJsonArray sequences, controllers;
    for (const auto &name : m_info.sequences)
        sequences.append(ToQt(name));
    for (const auto &controller : m_controllers)
        controllers.append(ToQt(controller.name));
    const int eyeballs = int(mesh.eyes.eyeballs.size());

    auto next = CreateSfmVcsViewport(m_shaderDirectory, path, std::move(mesh), false, m_settings);
    if (m_viewport)
        next->renderer().inheritOrbitCamera(m_viewport->renderer());
    m_viewport = std::move(next);
    m_viewport->resize(m_size);
    m_viewport->show();
    return Ok({{"sequences", sequences}, {"flexControllers", controllers},
               {"attachments", QJsonArray::fromStringList(ToQt(m_info.attachments))},
               {"bones", QJsonArray::fromStringList(ToQt(m_info.bones))},
               {"bodyParts", QJsonArray::fromStringList(ToQt(m_info.bodyParts))}, {"eyeballs", eyeballs}});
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
        ResetViewerFlex(m_settings, m_controllers);
    const bool raw = request.value("raw").toBool();
    const auto values = request.value("values").toObject();
    for (auto it = values.begin(); it != values.end(); ++it)
    {
        const auto found = std::ranges::find_if(m_controllers, [&](const FlexController &controller) {
            return ToQt(controller.name).compare(it.key(), Qt::CaseInsensitive) == 0;
        });
        if (found == m_controllers.end())
            return Fail(QStringLiteral("no flex controller '%1'").arg(it.key()));
        m_settings.flexRaw[found - m_controllers.begin()] = ViewerFlexRaw(*found, float(it.value().toDouble()), raw);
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
        names.append(ToQt(animation->PoseParameterName(i)));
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
    const auto camera = control.camera();
    const auto radians = [&](const char *key, float fallback) {
        return request.contains(key) ? DEG2RAD(float(request.value(key).toDouble())) : fallback;
    };
    control.setCamera(radians("yaw", camera.yaw), radians("pitch", camera.pitch),
                      float(request.value("zoom").toDouble(camera.zoom)), VectorOf(request.value("pan"), camera.pan));
    m_viewport->update();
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
    auto state = Json(Control().inspect());
    state.insert("errors", QJsonArray::fromStringList(m_errors));
    return Ok(state);
}
