#pragma once

#include <functional>
#include <memory>

#include <QColor>
#include <QJsonObject>
#include <QOpenGLWidget>
#include <QVector3D>

#include "mdl_mesh.h"
#include "vmt_patch.h"

// Per-frame numbers SFM's HLMV shows on the Model tab.
struct ViewportStats
{
    int drawCalls = 0, vertices = 0, indices = 0;
    bool transparent = false;
    bool operator==(const ViewportStats &) const = default;
};

class StudioAnimation;

struct ViewportSettings
{
    QColor background{64, 64, 64};
    QColor light{255, 255, 255};
    QColor ambient{77, 77, 77}; // HLMV default 0.3
    bool specular = true;
    bool wireframe = false;
    bool wireframeOverlay = false;
    bool showOriginAxis = false;
    float originAxisLength = 10.0f;
    bool showBones = false;
    bool showAttachments = false;
    bool showHitboxes = false;
    bool showNormals = false;
    bool showTangents = false;
    bool eyeLook = false; // SFM hlmv's Enable Eye Look: eyes aim at the camera instead of straight ahead
    std::vector<int> bodygroups; // selected submodel per body part
    int skin = 0;                // skin family
    std::vector<MdlHitboxSet> hitboxSets; // Bones tab's editable copy of the model's sets
    int hitboxSet = 0;
    int highlightBone = -1;      // HLMV's highlightBone; -1 = none
    int highlightHitbox = -1;    // index in the current set; out of range dims every box
    bool showBoneNames = false;
    bool centerView = false;
    bool centerVerts = false;
    std::shared_ptr<StudioAnimation> animation; // poses skinned models each frame; null draws the rest pose
    float speedScale = 1.0f;                    // HLMV's speedScale: animation clock multiplier
    float fov = 65.0f; // horizontal degrees, like HLMV's PerspectiveX
    std::function<void(const QString &)> reportError;
    std::function<void(const ViewportStats &)> reportStats;
    std::vector<float> flexRaw; // per flex controller, 0..1 like HLMV's StudioModel::m_flexweight
    int flexRevision = 0;       // bump after changing flexRaw
    // Materials tab: VMT parameter edits per MDL texture, rebuilt into the viewport's materials when the revision changes.
    std::vector<MaterialEdits> materialEdits;
    int materialRevision = 0;
    // After each (re)build of MDL texture `index`'s material: its load error, or the VMT parameters its shader ignores.
    std::function<void(int index, const QString &error, const QStringList &ignored)> reportMaterial;
};

// What `hlmv --ipc` drives beyond ViewportSettings; the viewports CreateSfm*Viewport return implement it.
class ViewportControl
{
public:
    virtual ~ViewportControl() = default;
    // The orbit camera: yaw / pitch radians of the camera around the model center (yaw 0, pitch 0 looks from +X,
    // yaw pi/2 from +Y), zoom 1 frames the model, pan offsets the orbit target in model units.
    virtual void setCamera(float yaw, float pitch, float zoom, QVector3D pan) = 0;
    // The last drawn frame: camera, attachment and eyeball frames in model space, the eye target, flex controllers.
    virtual QJsonObject inspect() const = 0;
};

void ConfigureSfmViewport();
std::unique_ptr<QOpenGLWidget> CreateSfmViewport(QString vertexShader, QString fragmentShader, QString modelPath,
                                                 MdlMesh mesh, bool check, bool checker, ViewportSettings *settings = nullptr);
std::unique_ptr<QOpenGLWidget> CreateSfmVcsViewport(QString shaderDirectory, QString modelPath, MdlMesh mesh,
                                                    bool check, ViewportSettings &settings);
