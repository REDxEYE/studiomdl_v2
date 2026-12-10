// Qt port of upstream/controlpanel.cpp and upstream/attachments_window.cpp. Control IDs match upstream.

#include "controlpanel.h"
#include "flex_panel.h"
#include "jiggle_panel.h"
#include "material_panel.h"
#include "model_panel.h"
#include "qc_panel.h"
#include "render_panel.h"
#include "sequence_panel.h"
#include "studio_anim.h"

#include <algorithm>
#include <cstdlib>
#include <string>

#include <QClipboard>
#include <QGuiApplication>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGroupBox>
#include <QColorDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QOpenGLWidget>
#include <QSignalBlocker>
#include <QScrollArea>
#include <QTabWidget>
#include <QVBoxLayout>

#include "qt_types.h"
#include "model_session.h"
#include "tier1_v2/string_utils.hpp"
#include "viewport.h"

class QtFlexPanel final : public QWidget, private ControlGrid {
public:
    QtFlexPanel(QWidget *parent, std::function<void()> redraw) : QWidget(parent)
    {
        auto *layout = new QVBoxLayout(this);
        layout->addLayout(m_grid);
        layout->addLayout(m_toolbar);
        layout->addStretch();
        m_panel.emplace(static_cast<ControlGrid &>(*this), std::move(redraw));
        m_toolbar->addStretch();
    }

    void Load(FlexPanelData data, ViewportSettings *settings)
    {
        m_panel->Load(std::move(data), settings);
    }

private:
    static constexpr int Ticks = 100;

    void AddSlider(int row, int column, std::function<void(float)> changed) override
    {
        auto *label = new QLabel(this);
        auto *slider = new QSlider(Qt::Horizontal, this);
        slider->setRange(0, Ticks);
        connect(slider, &QSlider::valueChanged, this, [changed = std::move(changed)](int tick) {
            changed(float(tick) / Ticks);
        });
        m_grid->addWidget(label, row, 3 * column, Qt::AlignVCenter);
        m_grid->addWidget(slider, row, 3 * column + 1);
        m_grid->setColumnStretch(3 * column + 1, 1);
        m_sliders.emplace_back(label, slider);
    }

    void AddColumnSeparator(int afterColumn, int rows) override
    {
        auto *separator = new QFrame(this);
        separator->setFrameShape(QFrame::VLine);
        separator->setFrameShadow(QFrame::Plain);
        separator->setForegroundRole(QPalette::Mid);
        m_grid->addWidget(separator, 0, 3 * afterColumn + 2, rows, 1);
    }

    void SetSlider(int index, std::string_view name, float value, bool enabled) override
    {
        const auto [label, slider] = m_sliders[index];
        const auto text = ToQt(name);
        label->setText(text);
        label->setToolTip(text);
        slider->setToolTip(QStringLiteral("Flex Scale"));
        slider->setAccessibleName(text);
        const QSignalBlocker block(slider);
        slider->setValue(qRound(value * Ticks));
        slider->setEnabled(enabled);
    }

    void AddButton(const char *text, std::function<void()> clicked) override
    {
        auto *button = new QPushButton(QString::fromUtf8(text), this);
        connect(button, &QPushButton::clicked, this, std::move(clicked));
        m_toolbar->addWidget(button);
        m_buttons.push_back(button);
    }

    void SetButtonEnabled(int index, bool enabled) override { m_buttons[index]->setEnabled(enabled); }
    void AddToolbarLabel() override { m_toolbar->addWidget(m_page = new QLabel(this)); }
    void SetToolbarLabel(std::string_view text) override { m_page->setText(ToQt(text)); }

    QGridLayout *m_grid = new QGridLayout;
    QHBoxLayout *m_toolbar = new QHBoxLayout;
    QLabel *m_page = nullptr;
    std::vector<std::pair<QLabel *, QSlider *>> m_sliders;
    std::vector<QPushButton *> m_buttons;
    std::optional<FlexPanel> m_panel;
};

namespace {
    void AddScrollableTab(mxTab *tabs, QWidget *page, const char *title) {
        auto *scroll = new QScrollArea(tabs);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(page);
        tabs->add(scroll, title);
    }

    mxWindow *AddScrollableTab(mxWindow *owner, mxTab *tabs, const char *title) {
        auto *page = new mxWindow(owner, 0, 0, 0, 0);
        AddScrollableTab(tabs, page, title);
        return page;
    }

    // Don't let the longest model-supplied name determine the width of the whole panel.
    void FitModelChoice(mxChoice *choice) {
        choice->setMinimumContentsLength(12);
        choice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    }

    // upstream ReadPhysicsMaterials without vphysics: surface props are not loaded yet.
    void ReadPhysicsMaterials(mxChoice* plist) {
        plist->removeAll();
        plist->add("default");
        plist->select(0);
    }

    bool PopulateBoneList(mxChoice* pChoice, const std::vector<std::string> &bones, bool bAlwaysAddNone = false) {
        pChoice->removeAll();
        if (bAlwaysAddNone)
            pChoice->add("(None)");
        for (const auto &bone: bones)
            pChoice->add(bone.c_str());
        if (bones.empty() && !bAlwaysAddNone)
            pChoice->add("(None)");
        pChoice->select(0);
        return !bones.empty();
    }

    void Fill(mxListBox* list, const std::vector<std::string> &items, const char* empty) {
        list->removeAll();
        if (items.empty())
            list->add(empty);
        for (const auto &item: items)
            list->add(item.c_str());
    }

} // namespace

class QtModelPanel final : public QObject, private ModelPanelView {
public:
    QtModelPanel(mxWindow *parent, QGridLayout *controls, QGridLayout *info, std::function<void()> redraw)
        : QObject(parent), m_parent(parent), m_controls(controls), m_info(info)
    {
        m_summary = new QLabel(parent);
        m_bodyInfo = new QLabel(parent);
        info->addWidget(m_summary, 0, 0, Qt::AlignTop);
        info->addWidget(m_bodyInfo, 0, 1, Qt::AlignTop);
        m_panel.emplace(static_cast<ModelPanelView &>(*this), std::move(redraw));
    }

    void Load(ModelPanelData data, ViewportSettings *settings) { m_panel->Load(std::move(data), settings); }

private:
    void AddChoice(ModelChoice id, const char *text, std::function<void(int)> changed) override
    {
        auto *choice = new QComboBox(m_parent);
        choice->setToolTip(QString::fromUtf8(text));
        choice->setMinimumContentsLength(12);
        choice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        const auto index = std::to_underlying(id);
        constexpr int rows[] = {0, 0, 2}, columns[] = {0, 1, 0};
        m_controls->addWidget(choice, rows[index], columns[index]);
        m_choices[index] = choice;
        connect(choice, &QComboBox::activated, this, std::move(changed));
    }

    void SetChoice(ModelChoice id, std::span<const std::string> names, int selected) override
    {
        auto *choice = m_choices[std::to_underlying(id)];
        choice->clear();
        for (const auto &name : names)
            choice->addItem(ToQt(name));
        choice->setCurrentIndex(selected);
        choice->setEnabled(!names.empty());
    }

    void AddRoll(const char *text, std::function<void()> clicked) override
    {
        m_roll = new QPushButton(QString::fromUtf8(text), m_parent);
        m_roll->setToolTip(QStringLiteral("Randomize model bodygroup selections"));
        m_info->addWidget(m_roll, 3, 0, 1, 2, Qt::AlignLeft);
        connect(m_roll, &QPushButton::clicked, this, std::move(clicked));
    }

    void SetRollEnabled(bool enabled) override { m_roll->setEnabled(enabled); }
    void SetSummary(std::string_view text) override { m_summary->setText(ToQt(text)); }
    void SetBodyInfo(std::string_view text) override { m_bodyInfo->setText(ToQt(text)); }

    mxWindow *m_parent;
    QGridLayout *m_controls, *m_info;
    QComboBox *m_choices[3]{};
    QPushButton *m_roll = nullptr;
    QLabel *m_summary, *m_bodyInfo;
    std::optional<ModelPanel> m_panel;
};

ControlPanel::ControlPanel(mxWindow* parent, ViewportSettings &settings, std::function<bool(std::string_view)> reload)
    : mxWindow(parent, 0, 0, 0, 0, "Control Panel", mxWindow::Normal),
      m_settings(settings) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *frame = new QHBoxLayout;
    frame->addWidget(new mxLabel(this, 0, 0, 0, 0, "Frame"));
    slForceFrame = new mxSlider(this, 0, 0, 0, 0, IDC_FORCEFRAME);
    slForceFrame->setRange(0, 1.0);
    slForceFrame->setValue(0.0);
    slForceFrame->setSteps(1, 1);
    mxToolTip::add(slForceFrame, "Force To Frame");
    lForcedFrame = new mxLabel(this, 0, 0, 0, 0, "0");
    frame->addWidget(slForceFrame, 1);
    frame->addWidget(lForcedFrame);
    tab = new mxTab(this, 0, 0, 0, 0, IDC_TAB);
    layout->addWidget(tab, 1);
    layout->addLayout(frame);

    SetupRenderWindow(tab);
    SetupSequenceWindow(tab);
    SetupBodyWindow(tab);
    SetupFlexWindow(tab);
    SetupEyesWindow(tab);
    SetupPhysicsWindow(tab);
    SetupSoftbodyWindow(tab);
    SetupBoneControlWindow(tab);
    SetupJiggleWindow(tab, std::move(reload));
    SetupAttachmentsWindow(tab);
    SetupIKRuleWindow(tab);
    SetupEventWindow(tab);
    SetupMatVarWindow(tab);
    SetupSubmodelWindow(tab);
    SetupCompileWindow(tab);
}

void ControlPanel::SetupRenderWindow(mxTab* pTab) {
    wRender = AddScrollableTab(this, pTab, "Render");
    auto *grid = new QGridLayout(wRender);
    grid->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    const auto check = [&](int row, int col, const char *label, int id) {
        auto *box = new mxCheckBox(wRender, 0, 0, 0, 0, label, id);
        grid->addWidget(box, row, col);
        return box;
    };
    cbNormalMap = check(1, 0, "Normal Mapping", IDC_NORMALMAP);

    cbGround = check(0, 1, "Ground (Ctrl-G)", IDC_GROUND);
    cbMovement = check(1, 1, "Movement (Ctrl-M)", IDC_MOVEMENT);
    cbBackground = check(2, 1, "Background (Ctrl-B)", IDC_BACKGROUND);
    cbSequenceBoxes = check(4, 1, "Seq. Boxes", IDC_SEQUENCEBOXES);
    cbShadow = check(5, 1, "Shadow (Ctrl-S)", IDC_SHADOW);
    cbSoftwareSkin = check(6, 1, "Software Skin", IDC_SOFTWARESKIN);
    cbOverbright2 = check(7, 1, "Enable Overbrightening", IDC_OVERBRIGHT2);
    cbOverbright2->setChecked(true);

    check(0, 2, "Physics Model", IDC_PHYSICSMODEL);
    cHighlightBone = new mxChoice(wRender, 0, 0, 0, 0, IDC_PHYSICSHIGHLIGHT);
    FitModelChoice(cHighlightBone);
    cHighlightBone->add("None");
    cHighlightBone->select(0);
    mxToolTip::add(cHighlightBone, "Select Physics Bone to highlight");
    grid->addWidget(cHighlightBone, 1, 2);
    cbDisplacementMap = check(2, 2, "Displacement (Ctrl-D)", IDC_DISPLACEMENTMAP);
    cbDisplacementMap->setChecked(true);
    cbRunIK = check(3, 2, "Enable IK", IDC_RUNIK);
    cbEnableHead = check(4, 2, "Head Turn", IDC_HEADTURN);
    cbIllumPosition = check(5, 2, "Illum. Position", IDC_ILLUMPOSITION);
    cbPlaySounds = check(6, 2, "Play Sounds", IDC_PLAYSOUNDS);

    auto *inspect = new QGridLayout;
    grid->addLayout(inspect, 0, 3, 9, 1, Qt::AlignTop);
    inspect->addWidget(new mxLabel(wRender, 0, 0, 0, 0, "HitBox Set:"), 0, 0);
    cDrawHitBoxSet = new mxChoice(wRender, 0, 0, 0, 0, IDC_DRAWHITBOXSET);
    FitModelChoice(cDrawHitBoxSet);
    cDrawHitBoxSet->add("All");
    cDrawHitBoxSet->select(0);
    cDrawHitBoxSet->setEnabled(false);
    inspect->addWidget(cDrawHitBoxSet, 0, 1);
    inspect->addWidget(new mxLabel(wRender, 0, 0, 0, 0, "HitBox:"), 1, 0);
    cDrawHitBoxNumber = new mxChoice(wRender, 0, 0, 0, 0, IDC_DRAWHITBOXNUMBER);
    FitModelChoice(cDrawHitBoxNumber);
    cDrawHitBoxNumber->setEnabled(false);
    inspect->addWidget(cDrawHitBoxNumber, 1, 1);
    cIncludedModels = new mxChoice(wRender, 0, 0, 0, 0, IDC_INCLUDEDMODELS);
    FitModelChoice(cIncludedModels);
    cIncludedModels->add("Included Models");
    cIncludedModels->add("---------------");
    cIncludedModels->setEnabled(false);
    inspect->addWidget(cIncludedModels, 2, 0, 1, 2);
    inspect->addWidget(new mxLabel(wRender, 0, 0, 0, 0, "Inspect bone weights:"), 3, 0, 1, 2);
    cbBoneWeightInspectIndex = new mxChoice(wRender, 0, 0, 0, 0, IDC_BONEWEIGHTINDEX);
    FitModelChoice(cbBoneWeightInspectIndex);
    for (int i = 0; i < 32766; ++i)
        cbBoneWeightInspectIndex->add(std::to_string(i).c_str());
    inspect->addWidget(cbBoneWeightInspectIndex, 4, 0, 1, 2);
    lblBoneWeightInspectValues = new mxLabel(wRender, 0, 0, 0, 0, "");
    inspect->addWidget(lblBoneWeightInspectValues, 5, 0, 1, 2);

    struct NativeRenderPanel final : RenderPanelView {
        NativeRenderPanel(mxWindow *parent, QGridLayout *grid, QGridLayout *inspect)
            : parent(parent), grid(grid), inspect(inspect) {}

        void AddWireframeMode(bool wireframe, std::function<void(bool)> changed) override
        {
            auto *choice = new QComboBox(parent);
            choice->addItems({QStringLiteral("Wireframe"), QStringLiteral("Textured")});
            choice->setCurrentIndex(wireframe ? 0 : 1);
            choice->setToolTip(QStringLiteral("Select Render Mode"));
            grid->addWidget(choice, 0, 0);
            QObject::connect(choice, &QComboBox::activated, choice, [changed = std::move(changed)](int index) {
                changed(index == 0);
            });
        }

        void AddToggle(RenderToggle id, const char *label, bool checked, std::function<void(bool)> changed) override
        {
            constexpr struct { int row, column, action; const char *shortcut; } placement[] = {
                {2, 0, IDC_ATTACHMENTS, " (Ctrl-A)"},
                {3, 0, IDC_BONES, " (Ctrl-O)"},
                {4, 0, IDC_NORMALS, " (Ctrl-N)"},
                {5, 0, IDC_TANGENTFRAME, " (Ctrl-T)"},
                {6, 0, IDC_OVERLAY_WIREFRAME, " (Ctrl-W)"},
                {7, 0, IDC_SPECULAR, ""},
                {3, 1, IDC_HITBOXES, " (Ctrl-H)"},
                {7, 2, IDC_SHOWORIGINAXIS, ""},
                {6, 0, IDC_EYELOOK, ""},
                {7, 0, IDC_AMBIENTOCCLUSION, ""},
            };
            const auto &slot = placement[std::to_underlying(id)];
            const auto text = std::string(label) + slot.shortcut;
            auto *box = new mxCheckBox(parent, 0, 0, 0, 0, text.c_str(), slot.action);
            box->setChecked(checked);
            QObject::connect(box, &QCheckBox::clicked, box, std::move(changed));
            if (id == RenderToggle::EyeLook || id == RenderToggle::AmbientOcclusion)
                inspect->addWidget(box, slot.row, slot.column, 1, 2);
            else
                grid->addWidget(box, slot.row, slot.column);
        }

        void AddFov(float value, std::function<void(float)> changed) override
        {
            auto *row = new QHBoxLayout;
            row->addWidget(new QLabel(QStringLiteral("FOV:"), parent));
            auto *field = new QLineEdit(QString::number(value), parent);
            row->addWidget(field);
            grid->addLayout(row, 8, 0);
            QObject::connect(field, &QLineEdit::textEdited, field, [changed = std::move(changed)](const QString &text) {
                bool ok = false;
                const float fov = text.toFloat(&ok);
                if (ok)
                    changed(fov);
            });
        }

        void AddAxisLength(float value, int min, int max, std::function<void(float)> changed) override
        {
            auto *row = new QHBoxLayout;
            row->addWidget(new QLabel(QStringLiteral("Axis Len:"), parent));
            auto *slider = new mxSlider(parent, 0, 0, 0, 0);
            slider->setRange(float(min), float(max));
            slider->setValue(value);
            row->addWidget(slider, 1);
            grid->addLayout(row, 8, 2);
            QObject::connect(slider, &QSlider::valueChanged, slider, [slider, changed = std::move(changed)] {
                changed(slider->getValue());
            });
        }

        mxWindow *parent;
        QGridLayout *grid, *inspect;
    } native(wRender, grid, inspect);
    BuildRenderPanel(native, m_settings, [this] { return &m_settings; }, [this] { redraw(); });
}

void ControlPanel::SetupBodyWindow(mxTab* pTab) {
    auto *wBody = AddScrollableTab(this, pTab, "Model");
    auto *layout = new QHBoxLayout(wBody);
    auto *controls = new QGridLayout;
    auto *info = new QGridLayout;
    auto *materials = new QGridLayout;
    layout->addLayout(controls, 1);
    layout->addLayout(info);
    layout->addLayout(materials, 2);
    controls->setAlignment(Qt::AlignTop);
    info->setAlignment(Qt::AlignTop);
    cBodyGroupPreset = new mxChoice(wBody, 0, 0, 0, 0, IDC_BODYGROUPPRESET);
    mxToolTip::add(cBodyGroupPreset, "Choose a bodygroup preset");

    cController = new mxChoice(wBody, 0, 0, 0, 0, IDC_CONTROLLER);
    mxToolTip::add(cController, "Choose a bone controller");
    slController = new mxSlider(wBody, 0, 0, 0, 0, IDC_CONTROLLERVALUE);
    slController->setRange(0, 255);
    mxToolTip::add(slController, "Change current bone controller value");
    cMaterials = new mxChoice(wBody, 0, 0, 0, 0, IDC_MATERIALS);
    mxToolTip::add(cMaterials, "Select material for UV Chart view");

    lModelInfo3 = new mxLabel(wBody, 0, 0, 0, 0, "");
    lModelInfo4 = new mxLabel(wBody, 0, 0, 0, 0, "");
    m_settings.reportStats = [this](const ViewportStats &stats) {
        lModelInfo3->setLabel("Shader Draw Count: %d\nVerts: %d  Indexes: %d  Triangles: %d", stats.drawCalls,
                              stats.vertices,
                              stats.indices, stats.indices / 3);
        lModelInfo4->setLabel("Model is: %s", stats.transparent ? "transparent" : "opaque");
    };

    cbAutoLOD = new mxCheckBox(wBody, 0, 0, 0, 0, "Auto LOD", IDC_AUTOLOD);
    cLODChoice = new mxChoice(wBody, 0, 0, 0, 0, IDC_LODCHOICE);
    mxToolTip::add(cLODChoice, "Select model LOD to render");
    leLODSwitch = new mxLineEdit(wBody, 0, 0, 0, 0, "", IDC_LODSWITCH);
    lLODMetric = new mxLabel(wBody, 0, 0, 0, 0, "");
    for (auto *choice : {cController, cBodyGroupPreset, cLODChoice, cMaterials})
        FitModelChoice(choice);
    m_modelPanel = new QtModelPanel(wBody, controls, info, [this] { redraw(); });
    controls->addWidget(cController, 1, 0);
    controls->addWidget(slController, 1, 1);
    controls->addWidget(cBodyGroupPreset, 2, 1);
    controls->addWidget(cbAutoLOD, 3, 0);
    controls->addWidget(cLODChoice, 3, 1);
    controls->addWidget(new mxLabel(wBody, 0, 0, 0, 0, "LOD Switch:"), 4, 0);
    controls->addWidget(leLODSwitch, 4, 1);
    controls->addWidget(new mxLabel(wBody, 0, 0, 0, 0, "LOD Metric:"), 5, 0);
    controls->addWidget(lLODMetric, 5, 1);
    controls->addWidget(new mxLabel(wBody, 0, 0, 0, 0, "Materials used:"), 6, 0, 1, 2);
    controls->addWidget(cMaterials, 7, 0, 1, 2);
    info->addWidget(lModelInfo3, 1, 0, 1, 2);
    info->addWidget(lModelInfo4, 2, 0, 1, 2);

    materials->addWidget(new mxLabel(wBody, 0, 0, 0, 0, "VMTs Loaded:"), 0, 0);
    cMessageList = new mxListBox(wBody, 0, 0, 0, 0, IDC_MESSAGES);
    cMessageList->add("None");
    cMessageList->select(1);
    mxToolTip::add(cMessageList, "Materials (VMT files) this model has loaded");

    m_bExploreToMaterial = new mxButton(wBody, 0, 0, 0, 0, "Explore to material", IDC_EXPLORE_TO_VMT);
    materials->addWidget(cMessageList, 1, 0);
    materials->addWidget(m_bExploreToMaterial, 2, 0, 1, 2, Qt::AlignLeft);
    materials->addWidget(new mxLabel(wBody, 0, 0, 0, 0, "Shader:"), 0, 1);
    cShaderUsed = new mxListBox(wBody, 0, 0, 0, 0, IDC_SHADERS);
    cShaderUsed->add("Select material to show shader");
    cShaderUsed->select(0);
    mxToolTip::add(cShaderUsed, "Shader Used");

    materials->addWidget(cShaderUsed, 1, 1);
}

void ControlPanel::SetupFlexWindow(mxTab* pTab) {
    m_flexPanel = new QtFlexPanel(this, [this] { redraw(); });
    AddScrollableTab(pTab, m_flexPanel, "Flex");
}

void ControlPanel::SetupPhysicsWindow(mxTab* pTab) {
    auto *wPhysics = AddScrollableTab(this, pTab, "Physics");

    auto *mass = new mxLabel(wPhysics, 0, 0, 0, 0, "Mass");
    leMass = new mxLineEdit(wPhysics, 0, 0, 0, 0, "", IDC_PHYS_MASS);

    cPhysicsBone = new mxChoice(wPhysics, 0, 0, 0, 0, IDC_PHYS_BONE);
    cPhysicsBone->add("None");
    cPhysicsBone->select(0);

    auto *highlight = new mxCheckBox(wPhysics, 0, 0, 0, 0, "Highlight", IDC_PHYSICSMODEL);

    rbConstraintAxis[0] = new mxRadioButton(wPhysics, 0, 0, 0, 0, "X", IDC_PHYS_CON_AXIS_X, true);
    rbConstraintAxis[1] = new mxRadioButton(wPhysics, 0, 0, 0, 0, "Y", IDC_PHYS_CON_AXIS_Y);
    rbConstraintAxis[2] = new mxRadioButton(wPhysics, 0, 0, 0, 0, "Z", IDC_PHYS_CON_AXIS_Z);
    rbConstraintAxis[0]->setChecked(true); // setPhysicsAxis( 0 )

    auto *friction = new mxLabel(wPhysics, 0, 0, 0, 0, "Friction");
    slPhysicsFriction = new mxSlider(wPhysics, 0, 0, 0, 0, IDC_PHYS_CON_FRICTION);
    slPhysicsFriction->setRange(0, 1000.0, 1000);
    slPhysicsFriction->setValue(0);
    slPhysicsFriction->setSteps(1, 1);
    lPhysicsFriction = new mxLabel(wPhysics, 0, 0, 0, 0, "0");

    auto *minimum = new mxLabel(wPhysics, 0, 0, 0, 0, "Min");
    slPhysicsConMin = new mxSlider(wPhysics, 0, 0, 0, 0, IDC_PHYS_CON_MIN);
    slPhysicsConMin->setRange(-180, 180.0, 360);
    slPhysicsConMin->setValue(-90);
    slPhysicsConMin->setSteps(1, 1);
    lPhysicsConMin = new mxLabel(wPhysics, 0, 0, 0, 0, "-90");

    auto *maximum = new mxLabel(wPhysics, 0, 0, 0, 0, "Max");
    slPhysicsConMax = new mxSlider(wPhysics, 0, 0, 0, 0, IDC_PHYS_CON_MAX);
    slPhysicsConMax->setRange(-180.0, 180.0, 360);
    slPhysicsConMax->setValue(90.0);
    slPhysicsConMax->setSteps(1, 1);
    lPhysicsConMax = new mxLabel(wPhysics, 0, 0, 0, 0, "90");

    auto *test = new mxLabel(wPhysics, 0, 0, 0, 0, "Test");
    slPhysicsConTest = new mxSlider(wPhysics, 0, 0, 0, 0, IDC_PHYS_CON_TEST);
    slPhysicsConTest->setRange(0, 1.0, 100);
    slPhysicsConTest->setValue(0);

    cbLinked = new mxCheckBox(wPhysics, 0, 0, 0, 0, "Link", IDC_PHYS_CON_LINK_LIMITS);
    mxToolTip::add(cbLinked, "Link mins/maxs to be symmetric");
    auto *generate = new mxButton(wPhysics, 0, 0, 0, 0, "Generate QC", IDC_PHYS_QCFILE);

    auto *massBias = new mxLabel(wPhysics, 0, 0, 0, 0, "Mass Bias");
    auto *inertia = new mxLabel(wPhysics, 0, 0, 0, 0, "Inertia");
    auto *damping = new mxLabel(wPhysics, 0, 0, 0, 0, "Damping");
    auto *rotDamping = new mxLabel(wPhysics, 0, 0, 0, 0, "Rot Damp");
    auto *material = new mxLabel(wPhysics, 0, 0, 0, 0, "Material");

    slPhysicsParamMassBias = new mxSlider(wPhysics, 0, 0, 0, 0, IDC_PHYS_P_MASSBIAS);
    slPhysicsParamMassBias->setRange(0, 10.0, 100);
    slPhysicsParamMassBias->setValue(1.0);
    slPhysicsParamMassBias->setSteps(1, 1);
    lPhysicsParamMassBias = new mxLabel(wPhysics, 0, 0, 0, 0, "1.0");

    slPhysicsParamInertia = new mxSlider(wPhysics, 0, 0, 0, 0, IDC_PHYS_P_INERTIA);
    slPhysicsParamInertia->setRange(0, 10.0, 100);
    slPhysicsParamInertia->setValue(1.0);
    slPhysicsParamInertia->setSteps(1, 1);
    lPhysicsParamInertia = new mxLabel(wPhysics, 0, 0, 0, 0, "1.0");

    slPhysicsParamDamping = new mxSlider(wPhysics, 0, 0, 0, 0, IDC_PHYS_P_DAMPING);
    slPhysicsParamDamping->setRange(0, 1.0, 100);
    slPhysicsParamDamping->setValue(0.01);
    slPhysicsParamDamping->setSteps(1, 1);
    lPhysicsParamDamping = new mxLabel(wPhysics, 0, 0, 0, 0, "0.5");

    slPhysicsParamRotDamping = new mxSlider(wPhysics, 0, 0, 0, 0, IDC_PHYS_P_ROT_DAMPING);
    slPhysicsParamRotDamping->setRange(0, 10.0, 200);
    slPhysicsParamRotDamping->setValue(0.2);
    slPhysicsParamRotDamping->setSteps(1, 1);
    lPhysicsParamRotDamping = new mxLabel(wPhysics, 0, 0, 0, 0, "0.2");

    lPhysicsMaterial = new mxLabel(wPhysics, 0, 0, 0, 0, "default");

    FitModelChoice(cPhysicsBone);
    auto *axes = new QHBoxLayout;
    for (auto *axis : rbConstraintAxis)
        axes->addWidget(axis);
    axes->addStretch();

    auto *constraints = new QGridLayout;
    constraints->setAlignment(Qt::AlignTop);
    constraints->setColumnStretch(1, 1);
    constraints->addWidget(new QLabel("Physics bone:", wPhysics), 0, 0);
    constraints->addWidget(cPhysicsBone, 0, 1, 1, 2);
    constraints->addWidget(mass, 1, 0);
    constraints->addWidget(leMass, 1, 1);
    constraints->addWidget(highlight, 1, 2);
    constraints->addWidget(new QLabel("Axis:", wPhysics), 2, 0);
    constraints->addLayout(axes, 2, 1, 1, 2);
    constraints->addWidget(minimum, 3, 0);
    constraints->addWidget(slPhysicsConMin, 3, 1);
    constraints->addWidget(lPhysicsConMin, 3, 2);
    constraints->addWidget(maximum, 4, 0);
    constraints->addWidget(slPhysicsConMax, 4, 1);
    constraints->addWidget(lPhysicsConMax, 4, 2);
    constraints->addWidget(friction, 5, 0);
    constraints->addWidget(slPhysicsFriction, 5, 1);
    constraints->addWidget(lPhysicsFriction, 5, 2);
    constraints->addWidget(test, 6, 0);
    constraints->addWidget(slPhysicsConTest, 6, 1);
    constraints->addWidget(cbLinked, 6, 2);

    auto *properties = new QGridLayout;
    properties->setAlignment(Qt::AlignTop);
    properties->setColumnStretch(1, 1);
    properties->addWidget(massBias, 0, 0);
    properties->addWidget(slPhysicsParamMassBias, 0, 1);
    properties->addWidget(lPhysicsParamMassBias, 0, 2);
    properties->addWidget(inertia, 1, 0);
    properties->addWidget(slPhysicsParamInertia, 1, 1);
    properties->addWidget(lPhysicsParamInertia, 1, 2);
    properties->addWidget(damping, 2, 0);
    properties->addWidget(slPhysicsParamDamping, 2, 1);
    properties->addWidget(lPhysicsParamDamping, 2, 2);
    properties->addWidget(rotDamping, 3, 0);
    properties->addWidget(slPhysicsParamRotDamping, 3, 1);
    properties->addWidget(lPhysicsParamRotDamping, 3, 2);
    properties->addWidget(material, 4, 0);
    properties->addWidget(lPhysicsMaterial, 4, 1, 1, 2);
    properties->addWidget(generate, 5, 0, 1, 3, Qt::AlignLeft);

    auto *layout = new QHBoxLayout(wPhysics);
    layout->addLayout(constraints, 1);
    layout->addLayout(properties, 1);
}

void ControlPanel::SetupSoftbodyWindow(mxTab* pTab) {
    auto *wSoftbody = AddScrollableTab(this, pTab, "Cloth");
    leSoftbodyIterations = new mxLabel(wSoftbody, 0, 0, 0, 0, "Iterations");
    slSoftbodyIterations = new mxSlider(wSoftbody, 0, 0, 0, 0, IDC_SOFT_ITERATIONS);
    slSoftbodyIterations->setRange(1, 101, 100);
    slSoftbodyIterations->setValue(1.0f);
    slSoftbodyIterations->setSteps(1, 5);
    auto *yaw = new mxLabel(wSoftbody, 0, 0, 0, 0, "Wind Yaw");
    slSoftbodyWindYaw = new mxSlider(wSoftbody, 0, 0, 0, 0, IDC_SOFT_WIND_YAW);
    slSoftbodyWindYaw->setRange(0, 360, 360);
    slSoftbodyWindYaw->setValue(0);
    slSoftbodyWindYaw->setSteps(1, 5);
    auto *strength = new mxLabel(wSoftbody, 0, 0, 0, 0, "Wind Strength");
    slSoftbodyWindStrength = new mxSlider(wSoftbody, 0, 0, 0, 0, IDC_SOFT_WIND_STRENGTH);
    slSoftbodyWindStrength->setRange(0, 1, 100);
    slSoftbodyWindStrength->setValue(0);
    slSoftbodyWindStrength->setSteps(1, 5);
    cSoftbodyCtrl = new mxChoice(wSoftbody, 0, 0, 0, 0, IDC_SOFT_BONE);
    cSoftbodyCtrl->add("None");
    cSoftbodyCtrl->select(0);
    cbSoftbodySimulate = new mxCheckBox(wSoftbody, 0, 0, 0, 0, "Simulate", IDC_SOFT_SIMULATE);
    auto *surface = new mxLabel(wSoftbody, 0, 0, 0, 0, "2D Stretch");
    slSoftbodySurfaceStretch = new mxSlider(wSoftbody, 0, 0, 0, 0, IDC_SOFT_SURFACE_STRETCH);
    slSoftbodySurfaceStretch->setRange(0, 3, 300);
    slSoftbodySurfaceStretch->setValue(0);
    slSoftbodySurfaceStretch->setSteps(1, 10);
    auto *thread = new mxLabel(wSoftbody, 0, 0, 0, 0, "1D Stretch");
    slSoftbodyThreadStretch = new mxSlider(wSoftbody, 0, 0, 0, 0, IDC_SOFT_THREAD_STRETCH);
    slSoftbodyThreadStretch->setRange(0, 3, 300);
    slSoftbodyThreadStretch->setValue(0);
    slSoftbodyThreadStretch->setSteps(1, 10);
    cbSoftbodyPolygons = new mxCheckBox(wSoftbody, 0, 0, 0, 0, "Polygons", IDC_SOFT_SHOW_POLYGONS);
    cbSoftbodyEdges = new mxCheckBox(wSoftbody, 0, 0, 0, 0, "Edges", IDC_SOFT_SHOW_EDGES);
    cbSoftbodyBases = new mxCheckBox(wSoftbody, 0, 0, 0, 0, "Bases", IDC_SOFT_SHOW_BASES);
    cbSoftbodyWind = new mxCheckBox(wSoftbody, 0, 0, 0, 0, "Wind", IDC_SOFT_SHOW_WIND);
    cbSoftbodyIndices = new mxCheckBox(wSoftbody, 0, 0, 0, 0, "Indices", IDC_SOFT_SHOW_INDICES);
    rbSoftbodyAxis[0] = new mxRadioButton(wSoftbody, 0, 0, 0, 0, "X", IDC_SOFT_CON_AXIS_X, true);
    rbSoftbodyAxis[1] = new mxRadioButton(wSoftbody, 0, 0, 0, 0, "Y", IDC_SOFT_CON_AXIS_Y);
    rbSoftbodyAxis[2] = new mxRadioButton(wSoftbody, 0, 0, 0, 0, "Z", IDC_SOFT_CON_AXIS_Z);
    rbSoftbodyAxis[0]->setChecked(true); // setSoftbodyAxis( 0 )

    FitModelChoice(cSoftbodyCtrl);
    auto *layout = new QGridLayout(wSoftbody);
    layout->setAlignment(Qt::AlignTop);
    layout->setColumnStretch(1, 1);
    layout->addWidget(cSoftbodyCtrl, 0, 0, 1, 2);
    layout->addWidget(cbSoftbodySimulate, 0, 2);
    layout->addWidget(leSoftbodyIterations, 1, 0);
    layout->addWidget(slSoftbodyIterations, 1, 1);
    layout->addWidget(yaw, 2, 0);
    layout->addWidget(slSoftbodyWindYaw, 2, 1);
    layout->addWidget(strength, 3, 0);
    layout->addWidget(slSoftbodyWindStrength, 3, 1);
    layout->addWidget(surface, 4, 0);
    layout->addWidget(slSoftbodySurfaceStretch, 4, 1);
    layout->addWidget(thread, 5, 0);
    layout->addWidget(slSoftbodyThreadStretch, 5, 1);

    auto *display = new QGridLayout;
    display->setAlignment(Qt::AlignTop);
    display->addWidget(cbSoftbodyPolygons, 0, 0);
    display->addWidget(cbSoftbodyEdges, 0, 1);
    display->addWidget(cbSoftbodyBases, 0, 2);
    display->addWidget(cbSoftbodyWind, 1, 0);
    display->addWidget(cbSoftbodyIndices, 1, 1);
    for (int i = 0; i < 3; ++i)
        display->addWidget(rbSoftbodyAxis[i], 2, i);
    layout->addLayout(display, 1, 2, 5, 1);
}

class QtQcForm final : public QWidget, public QcFormView {
public:
    explicit QtQcForm(QWidget *parent) : QWidget(parent) { m_grid->setAlignment(Qt::AlignTop); }

    TextField AddText(QcCell cell, const char *label, const char *initial, Text changed) override
    {
        auto *row = Row(cell, label);
        auto *field = new QLineEdit(QString::fromUtf8(initial), row);
        row->layout()->addWidget(field);
        field->setReadOnly(!changed);
        if (changed)
            connect(field, &QLineEdit::textEdited, row, [changed = std::move(changed)](const QString &value) {
                changed(FromQt(value));
            });
        return {[field](std::string_view text) {
                    const auto value = ToQt(text);
                    if (field->text() != value)
                        field->setText(value);
                },
                [row](bool shown) { row->setVisible(shown); }};
    }

    ChoiceField AddChoice(QcCell cell, const char *label, std::function<void(int)> changed) override
    {
        auto *row = Row(cell, label);
        auto *choice = new QComboBox(row);
        choice->setMinimumContentsLength(12);
        choice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        row->layout()->addWidget(choice);
        connect(choice, &QComboBox::activated, row, std::move(changed));
        return {[choice](const std::vector<std::string> &names) {
                    choice->clear();
                    for (const auto &name : names)
                        choice->addItem(ToQt(name));
                    choice->setCurrentIndex(names.empty() ? -1 : 0);
                },
                [row](bool shown) { row->setVisible(shown); },
                [choice](int selected) { choice->setCurrentIndex(selected); }};
    }

    CheckField AddCheck(QcCell cell, const char *label, std::function<void(bool)> changed, uint32_t rgb = 0) override
    {
        auto *box = new QCheckBox(QString::fromUtf8(label), this);
        Tint(box, rgb);
        connect(box, &QCheckBox::clicked, box, std::move(changed));
        m_grid->addWidget(box, cell.row, cell.column, 1, cell.span);
        return {[box](bool checked) { box->setChecked(checked); },
                [box](bool shown) { box->setVisible(shown); }, [box](bool enabled) { box->setEnabled(enabled); }};
    }

    ButtonField AddButton(QcCell cell, const char *label, std::function<void()> clicked) override
    {
        auto *button = new QPushButton(QString::fromUtf8(label), this);
        connect(button, &QPushButton::clicked, button, std::move(clicked));
        m_grid->addWidget(button, cell.row, cell.column, 1, cell.span);
        return {[button](std::string_view text) {
                    const auto value = ToQt(text);
                    if (button->text() != value)
                        button->setText(value);
                }, [button](bool enabled) { button->setEnabled(enabled); }};
    }

    SliderField AddSlider(QcCell cell, const char *label, int steps, std::function<void(float)> changed) override
    {
        auto *row = Row(cell, label);
        auto *slider = new QSlider(Qt::Horizontal, row);
        slider->setRange(0, steps);
        row->layout()->addWidget(slider);
        connect(slider, &QSlider::valueChanged, row, [steps, changed = std::move(changed)](int value) {
            changed(float(value) / steps);
        });
        return {[slider, steps](float value) {
                    const QSignalBlocker blocked(slider);
                    slider->setValue(qRound(value * steps));
                }, [row](bool shown) { row->setVisible(shown); }};
    }

    Text AddLabel(QcCell cell, uint32_t rgb = 0) override
    {
        auto *label = new QLabel(this);
        Tint(label, rgb);
        label->setTextFormat(Qt::PlainText);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_grid->addWidget(label, cell.row, cell.column, 1, cell.span);
        return [label](std::string_view text) { label->setText(ToQt(text)); };
    }

    ListField AddList(QcCell cell, std::function<void(int)> changed) override
    {
        auto *list = new QListWidget(this);
        list->setMinimumSize(110, 94);
        m_grid->addWidget(list, cell.row, cell.column, cell.height, cell.span);
        connect(list, &QListWidget::currentRowChanged, list, std::move(changed));
        return {[list](const std::vector<std::string> &names) {
                    const QSignalBlocker blocked(list);
                    while (size_t(list->count()) > names.size())
                        delete list->takeItem(list->count() - 1);
                    for (int i = 0; i < std::ssize(names); ++i) {
                        const auto text = ToQt(names[i]);
                        if (auto *item = list->item(i)) {
                            if (item->text() != text)
                                item->setText(text);
                        } else {
                            list->addItem(text);
                        }
                    }
                },
                [list](int selected) {
                    const QSignalBlocker blocked(list);
                    if (list->currentRow() != selected)
                        list->setCurrentRow(selected);
                }, [list](int row, std::string_view name) {
                    auto *item = list->item(row);
                    const auto text = ToQt(name);
                    if (item && item->text() != text)
                        item->setText(text);
                }};
    }

    NumberField AddNumber(QcCell cell, std::function<void(float)> changed, const char *label,
                          float min, float max, uint32_t rgb = 0) override
    {
        return MakeNumber(Row(cell, label, rgb), std::move(changed), min, max);
    }

    VectorField AddVector(QcCell cell, const char *label, QcVectorSize size, VectorChanged changed) override
    {
        auto *row = new QFrame(this);
        row->setFrameShape(QFrame::StyledPanel);
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(5, 2, 5, 2);
        layout->setSpacing(5);
        layout->addWidget(new QLabel(QString::fromUtf8(label), row));
        m_grid->addWidget(row, cell.row, cell.column, cell.height, cell.span, Qt::AlignLeft);
        VectorField field{size, {}, [row](bool shown) { row->setVisible(shown); }};
        for (int i = 0; i < int(size); ++i) {
            auto *part = MakeRow(row, QcAxisLabels[i], QcAxisColors[i]);
            part->layout()->setSpacing(2);
            layout->addWidget(part);
            field.components[i] = MakeNumber(part, [changed, i](float value) { changed(i, value); }, -100000, 100000);
        }
        return field;
    }

    static NumberField MakeNumber(QWidget *row, std::function<void(float)> changed, float min, float max)
    {
        auto *spin = new QDoubleSpinBox(row);
        spin->setRange(min, max);
        spin->setDecimals(3);
        row->layout()->addWidget(spin);
        connect(spin, &QDoubleSpinBox::valueChanged, spin, [changed = std::move(changed)](double value) {
            changed(float(value));
        });
        return {[spin](float value, float step) {
                    const QSignalBlocker blocked(spin);
                    spin->setSingleStep(step);
                    spin->setValue(value);
                }, [row](bool shown) { row->setVisible(shown); }, [row](bool enabled) { row->setEnabled(enabled); }};
    }

    QcFormView &AddPage(QcCell cell, const char *title) override
    {
        if (!m_book) {
            m_book = new QTabWidget(this);
            m_grid->addWidget(m_book, cell.row, cell.column, cell.height, cell.span);
        }
        auto *page = new QtQcForm(m_book);
        m_book->addTab(page, QString::fromUtf8(title));
        return *page;
    }

    std::optional<IkRulePanel> ik;
    std::optional<SequencePanel> sequence;
    std::optional<MaterialPanel> materials;
    std::optional<JigglePanel> jiggle;
    std::optional<EyesPanel> eyes;

private:
    static void Tint(QWidget *widget, uint32_t rgb)
    {
        if (rgb) {
            auto palette = widget->palette();
            palette.setColor(QPalette::WindowText, QColor::fromRgb(rgb));
            widget->setPalette(palette);
        }
    }

    QWidget *Row(QcCell cell, const char *label, uint32_t rgb = 0)
    {
        auto *row = MakeRow(this, label, rgb);
        m_grid->addWidget(row, cell.row, cell.column, 1, cell.span);
        return row;
    }

    static QWidget *MakeRow(QWidget *parent, const char *label, uint32_t rgb)
    {
        auto *row = new QWidget(parent);
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        if (*label) {
            auto *text = new QLabel(QString::fromUtf8(label), row);
            Tint(text, rgb);
            layout->addWidget(text);
        }
        return row;
    }

    QGridLayout *m_grid = new QGridLayout(this);
    QTabWidget *m_book = nullptr;
};

void ControlPanel::SetupEyesWindow(mxTab *tabs) {
    m_eyesPanel = new QtQcForm(this);
    m_eyesPanel->eyes.emplace(*m_eyesPanel, [this] { redraw(); });
    AddScrollableTab(tabs, m_eyesPanel, "Eyes");
    const int index = tabs->count() - 1;
    connect(tabs, &QTabWidget::currentChanged, this, [this, index](int selected) {
        if (selected != index)
            m_eyesPanel->eyes->EndRotation();
    });
}

void ControlPanel::SetupSequenceWindow(mxTab *tabs) {
    m_sequencePanel = new QtQcForm(this);
    m_sequencePanel->sequence.emplace(*m_sequencePanel, [this, previous = -1.f](int maxFrame, float current) mutable {
        const int maximum = std::max(1, maxFrame);
        if (slForceFrame->getMaxValue() != maximum) {
            slForceFrame->setRange(0, maximum, maximum);
            previous = -1.f;
        }
        if (slForceFrame->isEnabled() != (maxFrame > 0))
            slForceFrame->setEnabled(maxFrame > 0);
        if (previous != current) {
            previous = current;
            slForceFrame->setValue(current);
            lForcedFrame->setLabel("%3.1f", current);
        }
    }, [this] { redraw(); });
    AddScrollableTab(tabs, m_sequencePanel, "Sequence");
}

void ControlPanel::SetupIKRuleWindow(mxTab *tabs) {
    m_ikRule = new QtQcForm(this);
    m_ikRule->ik.emplace(*m_ikRule, [this] { return m_sequencePanel->sequence->CurrentFrame(); });
    AddScrollableTab(tabs, m_ikRule, "IKRule");
}

void ControlPanel::SetupEventWindow(mxTab *tabs) {
    auto *events = new QtQcForm(this);
    BuildEventPanel(*events, [this] { return m_sequencePanel->sequence->CurrentFrame(); });
    AddScrollableTab(tabs, events, "Events");
}

void ControlPanel::SetupBoneControlWindow(mxTab* pTab) {
    m_pBoneWindow = new CBoneControlWindow(this, m_settings);
    AddScrollableTab(pTab, m_pBoneWindow, "Bones");
    const int index = pTab->count() - 1;
    connect(pTab, &QTabWidget::currentChanged, this, [this, index](int selected) {
        m_settings.showBoneGizmo = selected == index;
        redraw();
    });
    m_pBoneWindow->Init();
}

void ControlPanel::SetupJiggleWindow(mxTab* pTab, std::function<bool(std::string_view)> reload) {
    m_jigglePanel = new QtQcForm(this);
    m_jigglePanel->jiggle.emplace(*m_jigglePanel, [this] { redraw(); }, [this](std::string_view error) {
        QMessageBox::critical(this, QStringLiteral("Save MDL"), ToQt(error));
    }, std::move(reload));
    AddScrollableTab(pTab, m_jigglePanel, "Jiggle Bones");
}

void ControlPanel::SetupAttachmentsWindow(mxTab* pTab) {
    m_pAttachmentsWindow = new CAttachmentsWindow(this);
    AddScrollableTab(pTab, m_pAttachmentsWindow, "Attachments");
    m_pAttachmentsWindow->Init();
}

void ControlPanel::SetupMatVarWindow(mxTab *tabs) {
    m_materialsPanel = new QtQcForm(this);
    m_materialsPanel->materials.emplace(*m_materialsPanel, MaterialPanel::Services{
        .redraw = [this] { redraw(); },
        .copy = [](std::string_view text) { QGuiApplication::clipboard()->setText(ToQt(text)); },
        .error = [this](std::string_view text) {
            QMessageBox::critical(this, QStringLiteral("Sync materials"), ToQt(text));
        },
        .pickColor = [this](RenderColor initial, const std::function<void(RenderColor)> &preview) {
            QColorDialog picker(ToQt(initial), this);
            connect(&picker, &QColorDialog::currentColorChanged, &picker, [&](const QColor &color) {
                preview(FromQt(color));
            });
            return picker.exec() == QDialog::Accepted;
        },
    });
    m_settings.reportMaterial = [this](int index, std::string_view error, const std::vector<std::string> &ignored) {
        m_materialsPanel->materials->ReportBuild(index, error, ignored);
    };
    AddScrollableTab(tabs, m_materialsPanel, "Materials");
}

void ControlPanel::SetupSubmodelWindow(mxTab* pTab) {
    auto *wSubmodels = AddScrollableTab(this, pTab, "Submodels");

    bSubmodelAdd = new mxButton(wSubmodels, 0, 0, 0, 0, "Add Submodel", IDC_SUBMODEL_LOADMERGEDMODEL);
    bSubmodelAddSteam = new mxButton(wSubmodels, 0, 0, 0, 0, "Add [Steam]", IDC_SUBMODEL_LOADMERGEDMODEL_STEAM);
    bSubmodelRemoveAll = new mxButton(wSubmodels, 0, 0, 0, 0, "Remove All", IDC_SUBMODEL_UNLOADALLMERGEDMODELS);

    cSubmodelList = new mxListBox(wSubmodels, 0, 0, 0, 0, IDC_SUBMODEL_UPDATE_SELECTION);
    mxToolTip::add(cSubmodelList, "Select submodels to add/remove/change");

    bSubmodelRemoveSelected = new mxButton(wSubmodels, 0, 0, 0, 0, "Remove Selected",
                                           IDC_SUBMODEL_UNLOADMERGEDMODEL);
    bSubmodelRemoveSelected->setEnabled(false);

    auto *attach = new mxLabel(wSubmodels, 0, 0, 0, 0, "Force attach to:");
    cSubmodelAttachTo = new mxChoice(wSubmodels, 0, 0, 0, 0, IDC_SUBMODEL_UPDATE_BONESELECTION);
    cSubmodelAttachTo->setEnabled(false);

    auto *origin = new mxLabel(wSubmodels, 0, 0, 0, 0, "From local attach origin:");
    cSubmodelLocalAttachOrigin = new mxChoice(wSubmodels, 0, 0, 0, 0, IDC_SUBMODEL_UPDATE_BONESELECTION);
    cSubmodelLocalAttachOrigin->setEnabled(false);

    FitModelChoice(cSubmodelAttachTo);
    FitModelChoice(cSubmodelLocalAttachOrigin);
    auto *buttons = new QVBoxLayout;
    buttons->addWidget(bSubmodelAdd);
    buttons->addWidget(bSubmodelAddSteam);
    buttons->addWidget(bSubmodelRemoveAll);
    buttons->addStretch();
    auto *details = new QVBoxLayout;
    details->addWidget(bSubmodelRemoveSelected);
    details->addWidget(attach);
    details->addWidget(cSubmodelAttachTo);
    details->addWidget(origin);
    details->addWidget(cSubmodelLocalAttachOrigin);
    details->addStretch();
    auto *layout = new QHBoxLayout(wSubmodels);
    layout->addLayout(buttons);
    layout->addWidget(cSubmodelList, 1);
    layout->addLayout(details);
}

void ControlPanel::SetupCompileWindow(mxTab* pTab) {
    auto *wCompile = AddScrollableTab(this, pTab, "Compile");

    auto *recent = new mxLabel(wCompile, 0, 0, 0, 0, "Recent QC scripts:");

    cCompileRecentQCpaths = new mxListBox(wCompile, 0, 0, 0, 0, IDC_COMPILE_UPDATE_QCPATHSELECTION);

    bCompileQCRemoveFromList = new mxButton(wCompile, 0, 0, 0, 0, "Remove selected from list",
                                            IDC_COMPILE_REMOVEFROMLIST);
    bCompileQCRemoveFromList->setEnabled(false);

    bCompileQCWhenSelected = new mxButton(wCompile, 0, 0, 0, 0, "One-click compile [OFF]",
                                          IDC_COMPILE_SELECTEDTOGGLE);
    mxToolTip::add(bCompileQCWhenSelected,
                   "When enabled, selecting a QC in the list will start a recompile automatically.");
    bCompileSelectedToggle = false;

    lblFullQCPath = new mxLabel(wCompile, 0, 0, 0, 0,
                                "No QC script selected. To add a QC file, drag and drop it onto the viewport.");

    bCompileQCCompile = new mxButton(wCompile, 0, 0, 0, 0, "Recompile",
                                     IDC_COMPILE_CALLSTUDIOMDL);
    bCompileQCCompile->setEnabled(false);

    bCompileQCLoadModel = new mxButton(wCompile, 0, 0, 0, 0, "Load in HLMV",
                                       IDC_COMPILE_LOADMODELFILE);
    bCompileQCLoadModel->setEnabled(false);

    bCompileQCShowCompileOutput = new mxButton(wCompile, 0, 0, 0, 0,
                                               "Open full log file", IDC_COMPILE_OPENLOGFILE);
    bCompileQCShowCompileOutput->setEnabled(false);

    bCompileQCBrowseToQC = new mxButton(wCompile, 0, 0, 0, 0, "Explore to QC",
                                        IDC_COMPILE_EXPLORETOQC);
    bCompileQCBrowseToQC->setEnabled(false);

    cCompileQCOutput = new mxListBox(wCompile, 0, 0, 0, 0);
    lblCompileWarningOrError = new mxLabel(wCompile, 0, 0, 0, 0, "");

    lblFullQCPath->setWordWrap(true);
    lblCompileWarningOrError->setWordWrap(true);
    for (auto *list : {cCompileRecentQCpaths, cCompileQCOutput}) {
        list->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
        list->setMinimumHeight(4 * list->fontMetrics().lineSpacing());
    }
    auto *layout = new QGridLayout(wCompile);
    layout->setColumnStretch(0, 1);
    layout->setColumnStretch(1, 2);
    layout->setRowStretch(1, 1);
    layout->addWidget(recent, 0, 0);
    layout->addWidget(lblFullQCPath, 0, 1);
    layout->addWidget(cCompileRecentQCpaths, 1, 0);
    layout->addWidget(cCompileQCOutput, 1, 1);
    auto *listActions = new QVBoxLayout;
    listActions->addWidget(bCompileQCRemoveFromList);
    listActions->addWidget(bCompileQCWhenSelected);
    layout->addLayout(listActions, 2, 0);
    auto *outputActions = new QGridLayout;
    outputActions->addWidget(bCompileQCCompile, 0, 0);
    outputActions->addWidget(bCompileQCLoadModel, 0, 1);
    outputActions->addWidget(bCompileQCShowCompileOutput, 1, 0);
    outputActions->addWidget(bCompileQCBrowseToQC, 1, 1);
    layout->addLayout(outputActions, 2, 1);
    layout->addWidget(lblCompileWarningOrError, 3, 0, 1, 2);
}


void ControlPanel::redraw() {
    if (m_viewport)
        m_viewport->update();
}

void ControlPanel::toggle(int id) {
    for (auto* box: findChildren<QCheckBox*>())
        if (auto* check = dynamic_cast<mxCheckBox*>(box); check && check->getId() == id) {
            check->click(); // reports the change like a user click, as upstream's setShow* + handler did
            return;
        }
}

void ControlPanel::OnLoadModel(const MdlMesh &mesh, const QString &path) {
    const auto &info = mesh.info;
    m_modelPanel->Load(ModelPanelData(mesh), &m_settings);
    cLODChoice->removeAll();
    cLODChoice->add("LOD 0");
    cLODChoice->select(0);

    cMaterials->removeAll();
    for (const auto &material: mesh.textures)
        cMaterials->add(material.c_str());
    cMaterials->select(0);
    Fill(cMessageList, mesh.textures, "None");
    m_materialsPanel->materials->Load(FromQt(path), mesh.textures, mesh.materialPaths, m_settings);

    m_sequencePanel->sequence->Load(&m_settings, info.sequences);
    initBoneControllers();

    m_ikRule->ik->SetBones(info.bones);
    m_pBoneWindow->OnLoadModel(mesh);
    m_pAttachmentsWindow->OnLoadModel(info);
    m_jigglePanel->jiggle->Load(FromQt(path), info.bones, &m_settings);

    auto flex = FlexPanelData(mesh);
    m_eyesPanel->eyes->Load(flex, EyePanelData(mesh), FromQt(path), &m_settings);
    m_flexPanel->Load(std::move(flex), &m_settings);
}

StudioAnimation* ControlPanel::anim() const {
    return m_settings.animation.get();
}

// upstream initBoneControllers
void ControlPanel::initBoneControllers() {
    const int count = anim() ? anim()->ControllerCount() : 0;
    cController->setEnabled(count > 0);
    slController->setEnabled(count > 0);
    cController->removeAll();
    for (int i = 0; i < count; i++)
        cController->add(("Controller " + std::to_string(anim()->GetController(i).inputfield)).c_str());
    if (count > 0) {
        cController->select(0);
        slController->setRange(anim()->GetController(0).start, anim()->GetController(0).end);
        slController->setValue(0);
    }
}

void ControlPanel::OnAnimationTick() {
    m_sequencePanel->sequence->Tick();
}

void ControlPanel::setSequenceListOption(int id, bool on) {
    const auto option = id == IDC_VIEW_ACTIVITIES ? SequenceOption::Activities :
                        id == IDC_VIEW_HIDDEN ? SequenceOption::Hidden :
                        id == IDC_VIEW_SEQUENCE_INDICES ? SequenceOption::Indices : SequenceOption::Sort;
    m_sequencePanel->sequence->SetOption(option, on);
}

void ControlPanel::OnUnloadModel() {
    m_modelPanel->Load({}, nullptr);
    m_sequencePanel->sequence->Load(nullptr);
    m_ikRule->ik->SetBones({});
    m_settings.bodygroups.clear();
    m_settings.gizmoBone = -1;
    m_materialsPanel->materials->Unload();
    m_jigglePanel->jiggle->Load({}, {}, nullptr);
    m_flexPanel->Load({}, nullptr);
    m_eyesPanel->eyes->Load({}, {}, {}, nullptr);
}

int ControlPanel::handleEvent(mxEvent* event) {
    if (event->event != mxEvent::Action)
        return 0;

    switch (event->action) {
        case IDC_FORCEFRAME:
            m_sequencePanel->sequence->Scrub(int(slForceFrame->getValue()));
            break;

        case IDC_RUNIK:
            if (anim())
                anim()->enableIK = cbRunIK->isChecked();
            break;

        case IDC_CONTROLLER:
            if (const int index = cController->getSelectedIndex(); anim() && index >= 0) {
                slController->setRange(anim()->GetController(index).start, anim()->GetController(index).end);
                slController->setValue(0);
            }
            break;

        case IDC_CONTROLLERVALUE:
            if (const int index = cController->getSelectedIndex(); anim() && index >= 0)
                anim()->SetController(anim()->GetController(index).inputfield, slController->getValue());
            break;

        case IDC_PHYS_CON_FRICTION:
            lPhysicsFriction->setLabel("%d", int(slPhysicsFriction->getValue()));
            break;

        case IDC_PHYS_CON_MIN:
            lPhysicsConMin->setLabel("%d", int(slPhysicsConMin->getValue()));
            break;

        case IDC_PHYS_CON_MAX:
            lPhysicsConMax->setLabel("%d", int(slPhysicsConMax->getValue()));
            break;

        case IDC_PHYS_P_MASSBIAS:
            lPhysicsParamMassBias->setLabel("%.1f", slPhysicsParamMassBias->getValue());
            break;

        case IDC_PHYS_P_INERTIA:
            lPhysicsParamInertia->setLabel("%.1f", slPhysicsParamInertia->getValue());
            break;

        case IDC_PHYS_P_DAMPING:
            lPhysicsParamDamping->setLabel("%.2f", slPhysicsParamDamping->getValue());
            break;

        case IDC_PHYS_P_ROT_DAMPING:
            lPhysicsParamRotDamping->setLabel("%.2f", slPhysicsParamRotDamping->getValue());
            break;

        case IDC_COMPILE_SELECTEDTOGGLE:
            bCompileSelectedToggle = !bCompileSelectedToggle;
            bCompileQCWhenSelected->setLabel(bCompileSelectedToggle
                                                 ? "One-click compile [ON]"
                                                 : "One-click compile [OFF]");
            break;

        default:
            // Remaining controls need physics or compilation, which the port lacks so far.
            break;
    }
    return 1;
}

void CBoneControlWindow::Init() {
    // Bone selection list
    auto *boneLabel = new mxLabel(this, 0, 0, 0, 0, "Bone");
    m_cBone = new mxChoice(this, 0, 0, 0, 0, IDC_BONE_BONELIST);
    m_cBone->add("None");
    m_cBone->select(0);
    mxToolTip::add(m_cBone, "Select a bone to modify");

    m_cBoneHighlight = new mxCheckBox(this, 0, 0, 0, 0, "Highlight", IDC_BONE_HIGHLIGHT_BONE);
    mxToolTip::add(m_cBoneHighlight, "Toggle display of the bone being modified");

    m_cBoneNames = new mxCheckBox(this, 0, 0, 0, 0, "Names", IDC_BONE_NAMES);
    mxToolTip::add(m_cBoneNames, "Toggle bone names");

    auto *surface = new mxLabel(this, 0, 0, 0, 0, "Bone Surface Prop");
    m_cSurfaceProp = new mxChoice(this, 0, 0, 0, 0, IDC_BONE_SURFACEPROP);
    mxToolTip::add(m_cSurfaceProp, "Select a surface property to apply to the bone");
    ReadPhysicsMaterials(m_cSurfaceProp);

    mxButton* btnApplyChild = new mxButton(this, 0, 0, 0, 0, "Apply to Children",
                                           IDC_BONE_APPLY_TO_CHILDREN);
    mxToolTip::add(btnApplyChild, "Apply the surface property to all child bones");

    m_cAutoHitbox = new mxCheckBox(this, 0, 0, 0, 0, "Autogenerate Hitboxes",
                                   IDC_BONE_USE_AUTOGENERATED_HITBOXES);
    mxToolTip::add(m_cAutoHitbox, "When this is checked, studiomdl will automatically generate hitboxes");

    m_cShowDefaultPose = new mxCheckBox(this, 0, 0, 0, 0, "Show Default Pose",
                                        IDC_BONE_SHOW_DEFAULT_POSE);
    mxToolTip::add(m_cShowDefaultPose, "Toggles display of the default physics pose");

    auto *setLabel = new mxLabel(this, 0, 0, 0, 0, "Hitbox Set");
    m_cHitboxSet = new mxChoice(this, 0, 0, 0, 0, IDC_BONE_HITBOXSET);
    m_cHitboxSet->add("unnamed");
    m_cHitboxSet->select(0);
    mxToolTip::add(m_cHitboxSet, "Change hitbox set");

    m_eHitboxSetName = new mxLineEdit(this, 0, 0, 0, 0, "", IDC_BONE_HITBOXSETNAME_EDIT);
    mxToolTip::add(m_eHitboxSetName, "Type in a name and hit the set button");

    m_bHitboxSetUpdateName = new mxButton(this, 0, 0, 0, 0, "Set Name", IDC_BONE_HITBOXSETNAME);
    mxToolTip::add(m_bHitboxSetUpdateName, "Press to set hitbox set name from above text field");

    m_bAddHitboxSet = new mxButton(this, 0, 0, 0, 0, "Add set", IDC_BONE_HITBOXADDSET);
    mxToolTip::add(m_bAddHitboxSet, "Add a hitbox set");
    m_bDeleteHitboxSet = new mxButton(this, 0, 0, 0, 0, "Delete set", IDC_BONE_HITBOXDELETESET);
    mxToolTip::add(m_bDeleteHitboxSet, "Remove a hitbox set");

    auto *hitboxLabel = new mxLabel(this, 0, 0, 0, 0, "Hitbox");
    m_cHitbox = new mxChoice(this, 0, 0, 0, 0, IDC_BONE_HITBOXLIST);
    m_cHitbox->add("None");
    m_cHitbox->select(0);
    mxToolTip::add(m_cHitbox, "Select a hitbox to modify");

    m_cHitboxHighlight = new mxCheckBox(this, 0, 0, 0, 0, "Highlight Hitbox",
                                        IDC_BONE_HIGHLIGHT_HITBOX);
    mxToolTip::add(m_cHitboxHighlight, "Toggle display of the hitbox being modified");

    auto *groupLabel = new mxLabel(this, 0, 0, 0, 0, "Hitbox Group");
    m_eHitboxGroup = new mxLineEdit(this, 0, 0, 0, 0, "", IDC_BONE_HITBOX_GROUP);
    mxToolTip::add(m_eHitboxGroup, "The group of the current hitbox");

    auto *nameLabel = new mxLabel(this, 0, 0, 0, 0, "Hitbox Name");
    m_eHitboxName = new mxLineEdit(this, 0, 0, 0, 0, "", IDC_BONE_HITBOX_NAME);
    m_eHitboxName->setEnabled(false);
    mxToolTip::add(m_eHitboxName, "The name of the current hitbox");

    auto *editLabel = new mxLabel(this, 0, 0, 0, 0, "Edit Hitbox:");
    m_cHitboxEditMode = new mxChoice(this, 0, 0, 0, 0, IDC_BONE_HITBOX_EDITMODE);
    m_cHitboxEditMode->add("Rotate");
    m_cHitboxEditMode->add("Translate BB Min");
    m_cHitboxEditMode->add("Translate BB Max");
    m_cHitboxEditMode->select(0);

    m_bUpdateHitbox = new mxButton(this, 0, 0, 0, 0, "Update Hitbox", IDC_BONE_UPDATE_HITBOX);
    mxToolTip::add(m_bUpdateHitbox, "Apply hitbox group, origin, and size to the hitbox");

    mxButton* btnLoadHitbox = new mxButton(this, 0, 0, 0, 0, "Load .HBX", IDC_BONE_LOAD_HITBOXES);
    mxToolTip::add(btnLoadHitbox, "Load hitboxes from a .hbx file");

    mxButton* btnSaveHitbox = new mxButton(this, 0, 0, 0, 0, "Save .HBX", IDC_BONE_SAVE_HITBOXES);
    mxToolTip::add(btnSaveHitbox, "Save hitboxes to a .hbx file");

    mxButton* btnGenerateQC = new mxButton(this, 0, 0, 0, 0, "Generate QC", IDC_BONE_GENERATEQC);
    mxToolTip::add(btnGenerateQC, "Copy a .qc file snippet to the clipboard");

    m_bAddHitbox = new mxButton(this, 0, 0, 0, 0, "Add Hitbox", IDC_BONE_ADD_HITBOX);
    m_bDeleteHitbox = new mxButton(this, 0, 0, 0, 0, "Delete Hitbox", IDC_BONE_DELETE_HITBOX);
    mxToolTip::add(m_bAddHitbox, "Create a new hitbox attached to the current bone");
    mxToolTip::add(m_bDeleteHitbox, "Delete the currently selected hitbox");

    for (auto *choice : {m_cBone, m_cSurfaceProp, m_cHitboxSet, m_cHitbox})
        FitModelChoice(choice);
    auto *layout = new QGridLayout(this);
    layout->setAlignment(Qt::AlignTop);
    layout->setContentsMargins(8, 4, 8, 4);
    layout->setVerticalSpacing(4);
    auto *bone = new QVBoxLayout;
    bone->setSpacing(4);
    bone->addWidget(boneLabel);
    bone->addWidget(m_cBone);
    auto *resetRotation = new QPushButton(QStringLiteral("Reset bone rotation"), this);
    resetRotation->setToolTip(QStringLiteral("Drag a colored ring in the viewport to rotate the bone about its local axis."));
    connect(resetRotation, &QPushButton::clicked, this, [this] {
        if (m_settings.animation)
            m_settings.animation->previewBoneRotations.erase(m_settings.gizmoBone);
        m_panel->redraw();
    });
    bone->addWidget(resetRotation);
    auto *display = new QHBoxLayout;
    display->addWidget(m_cBoneHighlight);
    display->addWidget(m_cBoneNames);
    bone->addLayout(display);
    bone->addWidget(surface);
    bone->addWidget(m_cSurfaceProp);
    bone->addWidget(btnApplyChild);
    bone->addWidget(m_cAutoHitbox);
    bone->addWidget(m_cShowDefaultPose);
    bone->addStretch();
    layout->addLayout(bone, 0, 0);

    auto *set = new QVBoxLayout;
    set->addWidget(setLabel);
    set->addWidget(m_cHitboxSet);
    set->addWidget(m_eHitboxSetName);
    set->addWidget(m_bHitboxSetUpdateName);
    set->addWidget(m_bAddHitboxSet);
    set->addWidget(m_bDeleteHitboxSet);
    set->addStretch();
    layout->addLayout(set, 0, 1);

    auto *box = new QGridLayout;
    box->setVerticalSpacing(4);
    box->setAlignment(Qt::AlignTop);
    box->addWidget(hitboxLabel, 0, 0);
    box->addWidget(m_cHitbox, 0, 1);
    box->addWidget(m_cHitboxHighlight, 1, 0, 1, 2);
    box->addWidget(groupLabel, 2, 0);
    box->addWidget(m_eHitboxGroup, 2, 1);
    box->addWidget(nameLabel, 3, 0);
    box->addWidget(m_eHitboxName, 3, 1);
    box->addWidget(editLabel, 4, 0);
    box->addWidget(m_cHitboxEditMode, 4, 1);
    box->addWidget(m_bAddHitbox, 5, 0);
    box->addWidget(m_bDeleteHitbox, 5, 1);
    box->addWidget(m_bUpdateHitbox, 6, 0, 1, 2);
    layout->addLayout(box, 0, 2);

    auto *files = new QHBoxLayout;
    files->addWidget(btnGenerateQC);
    files->addWidget(btnLoadHitbox);
    files->addWidget(btnSaveHitbox);
    files->addStretch();
    layout->addLayout(files, 1, 0, 1, 3);
}

std::vector<MdlHitbox>* CBoneControlWindow::CurrentSet() {
    auto &sets = m_settings.hitboxSets;
    return m_settings.hitboxSet >= 0 && size_t(m_settings.hitboxSet) < sets.size()
               ? &sets[m_settings.hitboxSet].boxes
               : nullptr;
}

void CBoneControlWindow::OnLoadModel(const MdlMesh &mesh) {
    m_bones = mesh.info.bones;
    m_surfaceProps = mesh.info.surfaceProps;
    m_parents = mesh.boneParents;
    // shortcut: lists "default" plus the model's own surface props; read surfaceproperties*.txt when vphysics is ported.
    std::vector<std::string> props{"default"};
    for (const auto &prop: m_surfaceProps)
        if (std::ranges::none_of(props, [&](const std::string &known) { return vstd::iequals(known, prop); }))
            props.push_back(prop);
    m_cSurfaceProp->removeAll();
    for (const auto &prop: props)
        m_cSurfaceProp->add(prop.c_str());

    m_cAutoHitbox->setChecked(mesh.info.autoHitboxes);
    OnAutogenerateHitboxes(mesh.info.autoHitboxes);
    PopulateBoneList(m_cBone, m_bones);
    ComputeHitboxSetList(0);
    OnBoneSelected(0);
}

void CBoneControlWindow::ComputeHitboxSetList(int select) {
    m_cHitboxSet->removeAll();
    for (const auto &set: m_settings.hitboxSets)
        m_cHitboxSet->add(set.name.c_str());
    m_cHitboxSet->select(select);
    m_settings.hitboxSet = select;
}

// upstream ComputeHitboxList: the hitboxes of the current set that hang off the selected bone.
void CBoneControlWindow::ComputeHitboxList() {
    m_boneHitboxes.clear();
    m_cHitbox->removeAll();
    if (const auto* boxes = CurrentSet())
        for (size_t i = 0; i < boxes->size(); ++i)
            if ((*boxes)[i].bone == m_bone) {
                m_boneHitboxes.push_back(int(i));
                m_cHitbox->add(std::to_string(i).c_str());
            }
    if (m_boneHitboxes.empty())
        m_cHitbox->add("None");
    OnHitboxSelected(0);
}

void CBoneControlWindow::OnBoneSelected(int bone) {
    if (bone < 0 || size_t(bone) >= m_bones.size())
        return;
    m_bone = bone;
    m_settings.gizmoBone = bone;
    const int prop = m_cSurfaceProp->findText(
        ToQt(size_t(bone) < m_surfaceProps.size() ? m_surfaceProps[bone] : std::string()), Qt::MatchFixedString);
    m_cSurfaceProp->select(std::max(prop, 0));
    ComputeHitboxList();
}

void CBoneControlWindow::OnHitboxSelected(int index) {
    m_cHitbox->select(index);
    const auto* boxes = CurrentSet();
    m_hitbox = boxes && index >= 0 && size_t(index) < m_boneHitboxes.size() ? m_boneHitboxes[index] : -1;
    if (m_hitbox >= 0) {
        m_eHitboxGroup->setLabel("%d", (*boxes)[m_hitbox].group);
        m_eHitboxName->setText((*boxes)[m_hitbox].name.c_str());
    }
    else {
        m_eHitboxGroup->setText("");
        m_eHitboxName->setText("");
    }
    UpdateHighlights();
}

void CBoneControlWindow::OnAutogenerateHitboxes(bool checked) {
    for (QWidget* widget: std::initializer_list<QWidget*>{
             m_eHitboxGroup, m_eHitboxName, m_bUpdateHitbox, m_bAddHitbox, m_bDeleteHitbox,
             m_cHitboxSet, m_eHitboxSetName, m_bHitboxSetUpdateName,
             m_bAddHitboxSet, m_bDeleteHitboxSet
         })
        widget->setEnabled(!checked);
}

void CBoneControlWindow::UpdateHighlights() {
    m_settings.highlightBone = m_cBoneHighlight->isChecked() ? m_bone : -1;
    // Without a selected hitbox, an out-of-range index dims every box, as upstream's numbones + 1.
    const auto* boxes = CurrentSet();
    m_settings.highlightHitbox = !m_cHitboxHighlight->isChecked()
                                     ? -1
                                     : m_hitbox >= 0
                                           ? m_hitbox
                                           : int(boxes ? boxes->size() : 0);
    m_panel->redraw();
}


int CBoneControlWindow::handleEvent(mxEvent* event) {
    if (event->event != mxEvent::Action)
        return 0;
    const bool loaded = !m_bones.empty();
    auto* boxes = CurrentSet();
    switch (event->action) {
        case IDC_BONE_BONELIST:
            OnBoneSelected(m_cBone->getSelectedIndex());
            break;

        case IDC_BONE_NAMES:
            m_settings.showBoneNames = m_cBoneNames->isChecked();
            m_panel->redraw();
            break;

        case IDC_BONE_HIGHLIGHT_BONE:
        case IDC_BONE_HIGHLIGHT_HITBOX:
            UpdateHighlights();
            break;

        case IDC_BONE_HITBOXLIST:
            OnHitboxSelected(m_cHitbox->getSelectedIndex());
            break;

        case IDC_BONE_HITBOXSET:
            m_settings.hitboxSet = m_cHitboxSet->getSelectedIndex();
            ComputeHitboxList();
            break;

        case IDC_BONE_HITBOXADDSET:
            if (loaded) {
                m_settings.hitboxSets.push_back({std::format("set{:02}", m_settings.hitboxSets.size() + 1), {}});
                ComputeHitboxSetList(int(m_settings.hitboxSets.size()) - 1);
                ComputeHitboxList();
            }
            break;

        case IDC_BONE_HITBOXDELETESET:
            if (m_settings.hitboxSet > 0) // upstream never deletes the first set
            {
                m_settings.hitboxSets.erase(m_settings.hitboxSets.begin() + m_settings.hitboxSet);
                ComputeHitboxSetList(0);
                ComputeHitboxList();
            }
            break;

        case IDC_BONE_HITBOXSETNAME:
            if (boxes && !m_eHitboxSetName->text().isEmpty()) {
                const int set = m_settings.hitboxSet;
                m_settings.hitboxSets[set].name = FromQt(m_eHitboxSetName->text());
                ComputeHitboxSetList(set);
            }
            break;

        case IDC_BONE_HITBOX_GROUP:
        case IDC_BONE_UPDATE_HITBOX:
            if (boxes && m_hitbox >= 0) {
                auto &box = (*boxes)[m_hitbox];
                box.group = m_eHitboxGroup->text().toInt();
                if (event->action == IDC_BONE_UPDATE_HITBOX)
                    box.name = FromQt(m_eHitboxName->text());
                m_panel->redraw();
            }
            break;

        case IDC_BONE_ADD_HITBOX:
            if (boxes && loaded) {
                boxes->push_back({m_bone, 0, Vector(-8, -8, -8), Vector(8, 8, 8), vec3_origin, 0, std::string()});
                ComputeHitboxList();
                OnHitboxSelected(int(m_boneHitboxes.size()) - 1);
            }
            break;

        case IDC_BONE_DELETE_HITBOX:
            if (boxes && m_hitbox >= 0) {
                boxes->erase(boxes->begin() + m_hitbox);
                ComputeHitboxList();
            }
            break;

        case IDC_BONE_USE_AUTOGENERATED_HITBOXES:
            OnAutogenerateHitboxes(m_cAutoHitbox->isChecked());
            break;

        case IDC_BONE_SURFACEPROP:
            if (size_t(m_bone) < m_surfaceProps.size())
                m_surfaceProps[m_bone] = m_cSurfaceProp->getLabel();
            break;

        case IDC_BONE_APPLY_TO_CHILDREN:
            // Bones are stored parent-first, so one forward pass reaches every descendant.
            for (size_t i = m_bone + 1; i < m_surfaceProps.size(); ++i)
                for (int parent = m_parents[i]; parent >= 0; parent = m_parents[parent])
                    if (parent == m_bone) {
                        m_surfaceProps[i] = m_surfaceProps[m_bone];
                        break;
                    }
            break;

        case IDC_BONE_GENERATEQC:
            if (loaded)
                QGuiApplication::clipboard()->setText(ToQt(BuildHitboxQC(
                    m_bones, m_surfaceProps, m_parents, m_settings.hitboxSets, m_cAutoHitbox->isChecked())));
            break;

        default:
            // Show Default Pose needs physics; Edit Hitbox needs the viewport drag widget; .HBX needs the datamodel.
            return 0;
    }
    return 1;
}

void CAttachmentsWindow::Init() {
    auto *attachment = new mxLabel(this, 0, 0, 0, 0, "Attachment");
    m_cAttachmentList = new mxListBox(this, 0, 0, 0, 0, IDC_ATTACHMENT_LIST);
    m_cAttachmentList->add("None");
    m_cAttachmentList->select(0);
    mxToolTip::add(m_cAttachmentList, "Select an attachment to modify");

    auto *bone = new mxLabel(this, 0, 0, 0, 0, "Attach To Bone");
    m_cBoneList = new mxListBox(this, 0, 0, 0, 0, IDC_ATTACHMENT_LIST_BONES);
    m_cBoneList->add("None");
    m_cBoneList->select(0);
    mxToolTip::add(m_cBoneList, "Select a bone to attach to");

    auto *translation = new mxLabel(this, 0, 0, 0, 0, "Translation");
    m_cTranslation = new mxLineEdit2(this, 0, 0, 0, 0, "10 20 30", IDC_ATTACHMENT_TRANSLATION);

    auto *rotation = new mxLabel(this, 0, 0, 0, 0, "Rotation");
    m_cRotation = new mxLineEdit2(this, 0, 0, 0, 0, "0 90 180", IDC_ATTACHMENT_ROTATION);

    auto *qc = new mxLabel(this, 0, 0, 0, 0, "QC String");
    m_cQCString = new mxLineEdit2(this, 0, 0, 0, 0,
                                  "$attachment \"controlpanel0_ur\" \"Vgui\" -22 -15 4 rotate 0 0 0",
                                  IDC_ATTACHMENT_QC_STRING);

    // Nudge buttons: translate X/Y/Z then rotate X/Y/Z, each large/small minus and plus.
    static const char* const labels[6][4] = {
        {"-X", "-x", "+x", "+X"}, {"-Y", "-y", "+y", "+Y"}, {"-Z", "-z", "+z", "+Z"},
        {"-XR", "-xr", "+xr", "+XR"}, {"-YR", "-yr", "+yr", "+YR"}, {"-ZR", "-zr", "+zr", "+ZR"},
    };

    auto *layout = new QGridLayout(this);
    layout->addWidget(attachment, 0, 0);
    layout->addWidget(bone, 0, 1);
    layout->addWidget(m_cAttachmentList, 1, 0);
    layout->addWidget(m_cBoneList, 1, 1);
    auto *fields = new QGridLayout;
    fields->addWidget(translation, 0, 0);
    fields->addWidget(m_cTranslation, 0, 1);
    fields->addWidget(rotation, 0, 2);
    fields->addWidget(m_cRotation, 0, 3);
    fields->addWidget(qc, 1, 0);
    fields->addWidget(m_cQCString, 1, 1, 1, 3);
    layout->addLayout(fields, 2, 0, 1, 2);

    auto *nudge = new QGridLayout;
    nudge->setAlignment(Qt::AlignTop);
    for (int row = 0; row < 6; ++row)
        for (int col = 0; col < 4; ++col)
            nudge->addWidget(new mxButton(this, 0, 0, 0, 0, labels[row][col], IDC_ATTACHMENT_NUDGE), row, col);
    layout->addLayout(nudge, 0, 2, 3, 1);
}

void CAttachmentsWindow::OnLoadModel(const MdlInfo &info) {
    Fill(m_cAttachmentList, info.attachments, "None");
    Fill(m_cBoneList, info.bones, "None");
}
