#pragma once

// `hlmv <shaders> --ipc <socket> [model.mdl]`: only the model viewport, driven over a local socket (QLocalServer: a
// Unix socket at that path, a named pipe on Windows). Each request is one JSON object on one line; each gets one JSON
// line back, {"ok": true, ...} or {"ok": false, "error": "..."}. Commands ("cmd"):
//   load {path}                      the model, its animation and materials; returns names of sequences, flex
//                                    controllers, attachments, bones
//   settings {...}                   ViewportSettings fields by name: eyeLook, specular, wireframe, wireframeOverlay,
//                                    showBones, showAttachments, showHitboxes, showNormals, showTangents,
//                                    showOriginAxis, originAxisLength, showBoneNames, highlightBone, skin,
//                                    bodygroups [..], fov, speedScale, background / light / ambient [r, g, b]
//   flex {values: {name: value}, raw: false, reset: false}
//                                    controller values in controller units (raw: 0..1); reset first sets every
//                                    controller to 0 as HLMV does on load
//   sequence {sequence: name|index, layer: 0, frame, weight}
//                                    layer 0 is the main sequence, 1.. overlays (weight 0..1)
//   pose {values: {name: value}}     pose parameters in parameter units
//   advance {seconds}                runs the animation clock (times speedScale); nothing advances on its own
//   camera {yaw, pitch, zoom, pan [x, y, z]}
//                                    degrees; omitted fields keep their value
//   resize {width, height}
//   mouse {type: press|move|release, x, y, button: left|middle|right, modifiers: [ctrl, shift, alt]}
//   wheel {delta, x, y}              engine input to the viewport, as the user's mouse
//   render {path}                    draws a frame and saves it (PNG by extension); returns its size
//   state {}                         draws a frame; ViewportControl::inspect plus the errors reported since load
//   quit {}

#include <memory>
#include <vector>

#include <QJsonObject>
#include <QLocalServer>
#include <QStringList>

#include "mdl_mesh.h"
#include "viewport.h"

class IpcViewer final : public QObject
{
public:
    explicit IpcViewer(QString shaderDirectory);
    bool Listen(const QString &socket, QString &error);
    QJsonObject Handle(const QJsonObject &request);

private:
    QJsonObject Load(const QString &path);
    QJsonObject Settings(const QJsonObject &request);
    QJsonObject Flex(const QJsonObject &request);
    QJsonObject Sequence(const QJsonObject &request);
    QJsonObject Pose(const QJsonObject &request);
    QJsonObject Camera(const QJsonObject &request);
    QJsonObject Mouse(const QJsonObject &request, bool wheel);
    QJsonObject Render(const QJsonObject &request);
    QJsonObject State();
    ViewportControl &Control() const;

    QString m_shaderDirectory;
    QLocalServer m_server;
    ViewportSettings m_settings;
    std::unique_ptr<QOpenGLWidget> m_viewport;
    MdlInfo m_info;
    std::vector<FlexController> m_controllers;
    QStringList m_errors;
    Qt::MouseButtons m_buttons;
    QSize m_size{1024, 768};
};
