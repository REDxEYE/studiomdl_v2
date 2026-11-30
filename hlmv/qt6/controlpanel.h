#pragma once

// Qt port of upstream/controlpanel.h: same tabs, control names and ids. Controls without a working
// backend yet are present and accept input but have no effect.

#include "hlmv_ids.h"
#include "mx.h"
#include "mdl_mesh.h"
#include "material_system.h"
#include "viewer_logic.h"

struct ViewportSettings;
class StudioAnimation;
class QOpenGLWidget;
class QDoubleSpinBox;
class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QListWidget;
class QPushButton;
class QtFlexPanel;
class QtModelPanel;
class QtQcForm;

class CBoneControlWindow : public mxWindow
{
public:
    CBoneControlWindow(mxWindow *panel, ViewportSettings &settings)
        : mxWindow(panel, 0, 0, 0, 0), m_panel(panel), m_settings(settings) {}
    void Init();
    void OnLoadModel(const MdlMesh &mesh);
    int handleEvent(mxEvent *event) override;

private:
    void OnBoneSelected(int bone);
    void ComputeHitboxSetList(int select);
    void ComputeHitboxList();
    void OnHitboxSelected(int index);
    void OnAutogenerateHitboxes(bool checked);
    void UpdateHighlights();
    std::vector<MdlHitbox> *CurrentSet();

    mxWindow *m_panel; // redraws the viewport
    ViewportSettings &m_settings;
    std::vector<std::string> m_bones, m_surfaceProps; // surface props are edited here and only feed Generate QC
    std::vector<int> m_parents;
    int m_bone = 0;
    int m_hitbox = -1;                   // index in the current set, -1 = none
    std::vector<int> m_boneHitboxes;     // current set's hitboxes on m_bone, in m_cHitbox order
    mxChoice *m_cBone = nullptr;
    mxCheckBox *m_cBoneHighlight = nullptr;
    mxCheckBox *m_cBoneNames = nullptr;
    mxChoice *m_cSurfaceProp = nullptr;
    mxCheckBox *m_cAutoHitbox = nullptr;
    mxCheckBox *m_cShowDefaultPose = nullptr;
    mxChoice *m_cHitboxSet = nullptr;
    mxLineEdit *m_eHitboxSetName = nullptr;
    mxButton *m_bHitboxSetUpdateName = nullptr;
    mxButton *m_bAddHitboxSet = nullptr;
    mxButton *m_bDeleteHitboxSet = nullptr;
    mxChoice *m_cHitbox = nullptr;
    mxCheckBox *m_cHitboxHighlight = nullptr;
    mxLineEdit *m_eHitboxGroup = nullptr;
    mxLineEdit *m_eHitboxName = nullptr;
    mxChoice *m_cHitboxEditMode = nullptr;
    mxButton *m_bUpdateHitbox = nullptr;
    mxButton *m_bAddHitbox = nullptr;
    mxButton *m_bDeleteHitbox = nullptr;
};

class CAttachmentsWindow : public mxWindow
{
public:
    explicit CAttachmentsWindow(mxWindow *parent) : mxWindow(parent, 0, 0, 0, 0) {}
    void Init();
    void OnLoadModel(const MdlInfo &info);

private:
    mxListBox *m_cAttachmentList = nullptr;
    mxListBox *m_cBoneList = nullptr;
    mxLineEdit2 *m_cTranslation = nullptr;
    mxLineEdit2 *m_cRotation = nullptr;
    mxLineEdit2 *m_cQCString = nullptr;
};

// Jiggle Bones tab: the loaded model's $jigglebone rules. Edits (including new rules on plain bones) apply to the
// viewer's copy of the model at once; Save rebuilds the .mdl and moves its new checksum into the .vvd/.vtx/.phy.
class CJiggleWindow : public mxWindow
{
public:
    CJiggleWindow(mxWindow *panel, ViewportSettings &settings) : mxWindow(panel, 0, 0, 0, 0), m_panel(panel), m_settings(settings) {}
    void Init();
    void OnLoadModel(const std::string &path, const std::vector<std::string> &bones);

private:
    int Selected() const;
    void Apply(int bone, const std::optional<JiggleParams> &rule); // to the preview and the editor
    void Applied(const std::string &error);                         // shows a failed Apply, else refreshes
    void UpdateRows();
    void ShowRule();
    void Save();

    struct Field
    {
        QDoubleSpinBox *spin;
        float JiggleParams::*member;
        bool angle; // shown in degrees, stored in radians
    };
    mxWindow *m_panel; // redraws the viewport
    ViewportSettings &m_settings;
    JiggleEditor m_editor;
    std::vector<Field> m_fields;
    std::vector<std::pair<QGroupBox *, uint32_t>> m_groups;
    QLineEdit *m_filter = nullptr;
    QListWidget *m_list = nullptr;
    QCheckBox *m_enabled = nullptr, *m_highlight = nullptr, *m_lengthFlex = nullptr;
    QWidget *m_tabs = nullptr;
    QPushButton *m_revert = nullptr, *m_save = nullptr;
    QLabel *m_status = nullptr;
};

class ControlPanel : public mxWindow
{
public:
    ControlPanel(mxWindow *parent, ViewportSettings &settings);
    int handleEvent(mxEvent *event) override;

    void setViewport(QOpenGLWidget *viewport) { m_viewport = viewport; }
    void OnLoadModel(const MdlMesh &mesh, const QString &path);
    void OnUnloadModel();

    // Accelerator targets from MDLViewer (upstream ControlPanel::setShow* family).
    void toggle(int id);

    // Sequence tab, driven by MDLViewer's animation clock (upstream updateFrameSlider/updateGroundSpeed/updateTransitionAmount).
    void OnAnimationTick();
    // View menu: Show Activities / Show hidden / Show sequence numbers / Sort sequences.
    void setSequenceListOption(int id, bool on);

private:
    void SetupRenderWindow(mxTab *pTab);
    void SetupSequenceWindow(mxTab *pTab);
    void SetupBodyWindow(mxTab *pTab);
    void SetupFlexWindow(mxTab *pTab);
    void SetupPhysicsWindow(mxTab *pTab);
    void SetupSoftbodyWindow(mxTab *pTab);
    void SetupBoneControlWindow(mxTab *pTab);
    void SetupJiggleWindow(mxTab *pTab);
    void SetupAttachmentsWindow(mxTab *pTab);
    void SetupIKRuleWindow(mxTab *pTab);
    void SetupEventWindow(mxTab *pTab);
    void SetupMatVarWindow(mxTab *pTab);
    void SetupSubmodelWindow(mxTab *pTab);
    void SetupCompileWindow(mxTab *pTab);
    QtQcForm *m_sequencePanel = nullptr;
    QtQcForm *m_materialsPanel = nullptr;
    // Sequence tab (upstream ControlPanel sequence helpers)
    StudioAnimation *anim() const;
    void initBoneControllers();
    void redraw() override;

    ViewportSettings &m_settings;
    QOpenGLWidget *m_viewport = nullptr;
    mxTab *tab = nullptr;
    mxSlider *slForceFrame = nullptr;
    mxLabel *lForcedFrame = nullptr;

    // Render
    mxWindow *wRender = nullptr;
    mxChoice *cbBoneWeightInspectIndex = nullptr, *cHighlightBone = nullptr;
    mxChoice *cDrawHitBoxSet = nullptr, *cDrawHitBoxNumber = nullptr, *cIncludedModels = nullptr;
    mxLabel *lblBoneWeightInspectValues = nullptr;
    mxCheckBox *cbGround = nullptr, *cbMovement = nullptr, *cbBackground = nullptr;
    mxCheckBox *cbSequenceBoxes = nullptr, *cbShadow = nullptr, *cbSoftwareSkin = nullptr, *cbOverbright2 = nullptr;
    mxCheckBox *cbNormalMap = nullptr, *cbDisplacementMap = nullptr;
    mxCheckBox *cbRunIK = nullptr, *cbEnableHead = nullptr, *cbIllumPosition = nullptr, *cbPlaySounds = nullptr;

    // Model
    QtModelPanel *m_modelPanel = nullptr;
    mxChoice *cBodyGroupPreset = nullptr, *cController = nullptr;
    mxSlider *slController = nullptr;
    mxLabel *lModelInfo3 = nullptr, *lModelInfo4 = nullptr, *lLODMetric = nullptr;
    mxChoice *cMaterials = nullptr, *cLODChoice = nullptr;
    mxCheckBox *cbAutoLOD = nullptr;
    mxLineEdit *leLODSwitch = nullptr;
    mxListBox *cMessageList = nullptr, *cShaderUsed = nullptr;
    mxButton *m_bExploreToMaterial = nullptr;

    QtFlexPanel *m_flexPanel = nullptr;

    // Physics
    mxLineEdit *leMass = nullptr;
    mxChoice *cPhysicsBone = nullptr;
    mxRadioButton *rbConstraintAxis[3] = {};
    mxSlider *slPhysicsFriction = nullptr, *slPhysicsConMin = nullptr, *slPhysicsConMax = nullptr, *slPhysicsConTest = nullptr;
    mxLabel *lPhysicsFriction = nullptr, *lPhysicsConMin = nullptr, *lPhysicsConMax = nullptr;
    mxCheckBox *cbLinked = nullptr;
    mxSlider *slPhysicsParamMassBias = nullptr, *slPhysicsParamInertia = nullptr, *slPhysicsParamDamping = nullptr, *slPhysicsParamRotDamping = nullptr;
    mxLabel *lPhysicsParamMassBias = nullptr, *lPhysicsParamInertia = nullptr, *lPhysicsParamDamping = nullptr, *lPhysicsParamRotDamping = nullptr;
    mxLabel *lPhysicsMaterial = nullptr;

    // Cloth
    mxLabel *leSoftbodyIterations = nullptr;
    mxSlider *slSoftbodyIterations = nullptr, *slSoftbodyWindYaw = nullptr, *slSoftbodyWindStrength = nullptr;
    mxSlider *slSoftbodySurfaceStretch = nullptr, *slSoftbodyThreadStretch = nullptr;
    mxChoice *cSoftbodyCtrl = nullptr;
    mxCheckBox *cbSoftbodySimulate = nullptr, *cbSoftbodyPolygons = nullptr, *cbSoftbodyEdges = nullptr;
    mxCheckBox *cbSoftbodyBases = nullptr, *cbSoftbodyWind = nullptr, *cbSoftbodyIndices = nullptr;
    mxRadioButton *rbSoftbodyAxis[3] = {};

    // Bones, attachments
    CBoneControlWindow *m_pBoneWindow = nullptr;
    CAttachmentsWindow *m_pAttachmentsWindow = nullptr;
    CJiggleWindow *m_pJiggleWindow = nullptr;

    QtQcForm *m_ikRule = nullptr;

    // Submodels
    mxButton *bSubmodelAdd = nullptr, *bSubmodelAddSteam = nullptr, *bSubmodelRemoveAll = nullptr, *bSubmodelRemoveSelected = nullptr;
    mxListBox *cSubmodelList = nullptr;
    mxChoice *cSubmodelAttachTo = nullptr, *cSubmodelLocalAttachOrigin = nullptr;

    // Compile
    mxListBox *cCompileRecentQCpaths = nullptr, *cCompileQCOutput = nullptr;
    mxButton *bCompileQCRemoveFromList = nullptr, *bCompileQCWhenSelected = nullptr, *bCompileQCCompile = nullptr;
    mxButton *bCompileQCLoadModel = nullptr, *bCompileQCShowCompileOutput = nullptr, *bCompileQCBrowseToQC = nullptr;
    mxLabel *lblFullQCPath = nullptr, *lblCompileWarningOrError = nullptr;
    bool bCompileSelectedToggle = false;
};
