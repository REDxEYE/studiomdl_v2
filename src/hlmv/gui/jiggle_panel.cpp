#include "jiggle_panel.h"
#include "qc_panel.h"
#include "viewer_logic.h"
#include "viewport.h"

#include <algorithm>
#include <format>
#include <numbers>
#include <optional>

namespace {
using Rule = JiggleParams;
constexpr float Degrees = 180.f / std::numbers::pi_v<float>;

struct TipPreset {
    const char *name;
    float stiffness, damping, degrees;
};
constexpr TipPreset Presets[] = {
    {"Soft tissue", 100, 5, 20},
    {"Ears", 150, 7, 30},
    {"Hair", 50, 5, 45},
    {"Tail segments", 80, 6, 25},
    {"Loose accessories", 40, 3, 60},
    {"Stiff antenna", 400, 12, 15},
};
}

struct JigglePanel::State
{
    JiggleEditor editor;
    ViewportSettings *settings = nullptr;
    std::function<void()> redraw;
    std::function<void(std::string_view)> error;
    std::function<bool(std::string_view)> reload;
    QcFormView::ListField list;
    QcFormView::CheckField enabled, highlight;
    QcFormView::CheckField yForward;
    QcFormView::ButtonField revert, save, copy, paste;
    QcFormView::ChoiceField preset;
    std::optional<Rule> clipboard;
    QcFormView::Text status;
    struct Field {
        QcFormView::NumberField control;
        float Rule::*member;
        float scale, step;
        uint32_t flags;
    };
    struct Toggle {
        QcFormView::CheckField control;
        uint32_t flag, parent;
    };
    std::vector<Field> fields;
    std::vector<Toggle> toggles;
    QcFormView::CheckField lengthFlex;
    std::vector<int> rows;
    std::string filter;
    int bone = -1;
    bool highlighting = false;
    bool reloadFailed = false;

    void Highlight()
    {
        if (settings && highlighting) {
            settings->highlightBone = bone;
            redraw();
        }
    }

    bool PendingAxis(int index) const
    {
        return settings && settings->animation && settings->animation->JiggleUsesYForward(index);
    }

    void Update()
    {
        rows.clear();
        std::vector<std::string> names;
        int changed = 0;
        for (int i = 0; i < editor.Count(); ++i) {
            const bool axis = PendingAxis(i);
            changed += axis || editor.Edited(i);
            if (editor.RowMatches(i, filter)) {
                rows.push_back(i);
                names.push_back(editor.RowText(i));
            }
        }
        const auto selected = std::ranges::find(rows, bone);
        list.set(names);
        list.select(selected == rows.end() ? -1 : int(selected - rows.begin()));
        if (selected == rows.end() && bone >= 0) {
            bone = -1;
            Highlight();
            Fields();
        }
        revert.enable(!reloadFailed && bone >= 0 && (editor.Edited(bone) || PendingAxis(bone)));
        save.enable(!reloadFailed && changed != 0);
        save.label(changed ? std::format("Save MDL ({})", changed) : "Save MDL");
        auto text = editor.Path();
        if (settings && !settings->animation && !text.empty())
            text += "\nNo sequences loaded: edits are saved but not previewed";
        if (changed)
            text += std::format("\n{} unsaved bone(s)", changed);
        if (reloadFailed)
            text += "\nSaved to disk, but the model could not be refreshed. Reopen it before saving again.";
        status(text);
    }

    void Fields()
    {
        const bool current = bone >= 0 && editor.Rule(bone).has_value();
        const auto rule = current ? *editor.Rule(bone) : Rule{};
        enabled.set(current);
        const bool editable = bone >= 0 && editor.State(bone) != JiggleState::OtherProcedural && !reloadFailed;
        enabled.enable(editable);
        preset.show(editable);
        copy.enable(current);
        paste.enable(editable && clipboard.has_value());
        highlight.enable(bone >= 0 || highlighting);
        yForward.set(PendingAxis(bone));
        yForward.enable(current && settings->animation && !reloadFailed);
        for (const auto &toggle : toggles) {
            toggle.control.set((rule.flags & toggle.flag) != 0);
            toggle.control.enable(current && (rule.flags & toggle.parent) == toggle.parent);
        }
        lengthFlex.set(!(rule.flags & Rule::LengthConstraint));
        lengthFlex.enable(current && (rule.flags & Rule::Flexible));
        for (const auto &field : fields) {
            field.control.set(rule.*field.member * field.scale, field.step);
            field.control.enable(current && (rule.flags & field.flags) == field.flags);
        }
    }

    void Applied(const std::string &failure)
    {
        if (!failure.empty()) {
            status(failure);
            return;
        }
        Update();
        redraw();
    }

    void Edit(auto change)
    {
        if (bone < 0 || !editor.Rule(bone))
            return;
        auto rule = *editor.Rule(bone);
        change(rule);
        Applied(editor.Apply(bone, rule, settings->animation.get()));
    }

    void Save()
    {
        std::vector<int> bakeBones;
        for (int i = 0; i < editor.Count(); ++i)
            if (PendingAxis(i))
                bakeBones.push_back(i);
        const auto path = editor.Path();
        std::vector<std::string> notes;
        try {
            notes = editor.Save(bakeBones);
        } catch (const std::exception &failure) {
            status(failure.what());
            error(std::string("The model was not saved:\n") + failure.what());
            return;
        }
        if (!bakeBones.empty()) {
            const int selected = bone;
            reloadFailed = !reload(path);
            if (!reloadFailed && editor.Valid(selected))
                bone = selected;
            Highlight();
        }
        Update();
        Fields();
        auto text = path;
        for (const auto &note : notes)
            text += "\n" + note;
        if (reloadFailed)
            text += "\nSaved to disk, but the model could not be refreshed. Reopen it before saving again.";
        status(text);
    }
};

JigglePanel::JigglePanel(QcFormView &view, std::function<void()> redraw, std::function<void(std::string_view)> error,
                         std::function<bool(std::string_view)> reload)
    : m_state(std::make_unique<State>())
{
    auto *s = m_state.get();
    s->redraw = std::move(redraw);
    s->error = std::move(error);
    s->reload = std::move(reload);
    view.AddText({0, 0, 2}, "Filter bones:", "", [s](std::string_view text) {
        s->filter = text;
        s->Update();
    });
    s->list = view.AddList({1, 0, 2, 3}, [s](int row) {
        s->bone = row >= 0 && size_t(row) < s->rows.size() ? s->rows[row] : -1;
        s->Highlight();
        s->Fields();
        s->Update();
    });
    s->enabled = view.AddCheck({0, 2}, "Jiggle bone", [s](bool on) {
        if (s->bone >= 0) {
            auto *animation = s->settings->animation.get();
            s->Applied(on ? s->editor.Enable(s->bone, animation) : s->editor.Disable(s->bone, animation));
            s->Fields();
        }
    });
    s->highlight = view.AddCheck({0, 3}, "Highlight", [s](bool on) {
        s->highlighting = on;
        if (s->settings) {
            s->settings->highlightBone = on ? s->bone : -1;
            s->redraw();
        }
        s->Fields();
    });
    s->revert = view.AddButton({0, 5}, "Revert", [s] {
        if (s->bone >= 0) {
            auto *animation = s->settings->animation.get();
            const auto failure = s->editor.Revert(s->bone, animation);
            if (failure.empty() && animation)
                animation->SetJiggleYForward(s->bone, false);
            s->Applied(failure);
            s->Fields();
        }
    });
    s->save = view.AddButton({0, 6}, "Save MDL", [s] { s->Save(); });
    s->yForward = view.AddCheck({0, 4}, "Preview +Y forward", [s](bool on) {
        if (s->settings && s->settings->animation) {
            s->settings->animation->SetJiggleYForward(s->bone, on);
            s->Fields();
            s->Update();
            s->redraw();
        }
    });

    const auto toggle = [s](QcFormView &page, QcCell cell, const char *label, uint32_t flag, uint32_t parent = 0,
                            uint32_t rgb = 0) {
        auto check = page.AddCheck(cell, label, [s, flag](bool on) {
            s->Edit([&](Rule &rule) { SetJiggleFlag(rule, flag, on); });
            s->Fields();
        }, rgb);
        s->toggles.push_back({std::move(check), flag, parent});
    };
    enum Range { Positive, Signed, Angle };
    const auto field = [s](QcFormView &page, int row, int col, const char *label, float Rule::*member,
                           float step, uint32_t flags, Range range = Positive, uint32_t rgb = 0) {
        const float scale = range == Angle ? Degrees : 1.f;
        const float min = range == Angle ? -360.f : range == Signed ? -100000.f : 0.f;
        auto spin = page.AddNumber({row, col}, [s, member, scale](float value) {
            s->Edit([&](Rule &rule) { rule.*member = value / scale; });
        }, label, min, range == Angle ? 360.f : 100000.f, rgb);
        s->fields.push_back({std::move(spin), member, scale, step, flags});
    };
    const auto tip = [&](QcFormView &page, uint32_t mode) {
        field(page, 2, 0, "Length:", &Rule::length, 1, mode);
        field(page, 3, 0, "Tip mass:", &Rule::tipMass, 1, mode);
        struct Axis { const char *name; uint32_t flag; float Rule::*min, Rule::*max, Rule::*friction, Rule::*bounce; };
        constexpr Axis axes[] = {
            {"Yaw constraint", Rule::YawConstraint, &Rule::minYaw, &Rule::maxYaw, &Rule::yawFriction, &Rule::yawBounce},
            {"Pitch constraint", Rule::PitchConstraint, &Rule::minPitch, &Rule::maxPitch, &Rule::pitchFriction, &Rule::pitchBounce},
        };
        for (int i = 0; i < 2; ++i) {
            const auto &a = axes[i];
            const auto rgb = QcAxisColors[i];
            toggle(page, {1, i + 1}, a.name, a.flag, mode, rgb);
            field(page, 2, i + 1, "Min (°):", a.min, 1, mode | a.flag, Angle, rgb);
            field(page, 3, i + 1, "Max (°):", a.max, 1, mode | a.flag, Angle, rgb);
            field(page, 4, i + 1, "Friction:", a.friction, .1f, mode | a.flag, Positive, rgb);
            field(page, 5, i + 1, "Bounce:", a.bounce, .1f, mode | a.flag, Positive, rgb);
        }
        toggle(page, {4, 0}, "Angle constraint", Rule::AngleConstraint, mode);
        field(page, 5, 0, "Limit (°):", &Rule::angleLimit, 1, mode | Rule::AngleConstraint, Angle);
    };

    s->preset = view.AddChoice({1, 2, 3}, "Flexible tip:", [s](int index) {
        s->preset.select(0);
        if (index <= 0)
            return;
        const auto &preset = Presets[index - 1];
        auto rule = s->editor.Rule(s->bone).value_or(Rule{});
        if (!(rule.flags & Rule::Flexible))
            SetJiggleFlag(rule, Rule::Flexible, true);
        rule.yawStiffness = rule.pitchStiffness = preset.stiffness;
        rule.yawDamping = rule.pitchDamping = preset.damping;
        rule.yawFriction = rule.pitchFriction = rule.yawBounce = rule.pitchBounce = 0;
        rule.flags |= Rule::AngleConstraint;
        rule.angleLimit = preset.degrees / Degrees;
        s->Applied(s->editor.Apply(s->bone, rule, s->settings->animation.get()));
        s->Fields();
    });
    std::vector<std::string> names{"Apply preset..."};
    for (const auto &preset : Presets)
        names.emplace_back(preset.name);
    s->preset.set(names);
    s->copy = view.AddButton({1, 5}, "Copy settings", [s] {
        s->clipboard = s->editor.Rule(s->bone);
        s->Fields();
    });
    s->paste = view.AddButton({1, 6}, "Paste settings", [s] {
        s->Applied(s->editor.Apply(s->bone, s->clipboard, s->settings->animation.get()));
        s->Fields();
    });

    constexpr QcCell book{2, 2, 5, 2};
    auto &flexible = view.AddPage(book, "Flexible");
    toggle(flexible, {0, 0, 4}, "Enable flexible tip", Rule::Flexible);
    flexible.AddLabel({1, 0})("Tip");
    flexible.AddLabel({1, 3})("Tip springs");
    tip(flexible, Rule::Flexible);
    field(flexible, 2, 3, "Yaw stiffness:", &Rule::yawStiffness, 1, Rule::Flexible, Positive, QcAxisColors[0]);
    field(flexible, 3, 3, "Yaw damping:", &Rule::yawDamping, .1f, Rule::Flexible, Positive, QcAxisColors[0]);
    field(flexible, 4, 3, "Pitch stiffness:", &Rule::pitchStiffness, 1, Rule::Flexible, Positive, QcAxisColors[1]);
    field(flexible, 5, 3, "Pitch damping:", &Rule::pitchDamping, .1f, Rule::Flexible, Positive, QcAxisColors[1]);
    s->lengthFlex = flexible.AddCheck({6, 3}, "Allow length flex", [s](bool on) {
        s->Edit([&](Rule &rule) { SetJiggleLengthFlex(rule, on); });
    });
    field(flexible, 7, 3, "Along stiffness:", &Rule::alongStiffness, 1, Rule::Flexible, Positive, QcAxisColors[2]);
    field(flexible, 8, 3, "Along damping:", &Rule::alongDamping, .1f, Rule::Flexible, Positive, QcAxisColors[2]);

    auto &rigid = view.AddPage(book, "Rigid");
    toggle(rigid, {0, 0, 3}, "Enable rigid tip", Rule::Rigid);
    rigid.AddLabel({1, 0})("Tip");
    tip(rigid, Rule::Rigid);

    auto &base = view.AddPage(book, "Base Spring");
    toggle(base, {0, 0, 4}, "Enable base spring", Rule::BaseSpring);
    base.AddLabel({1, 0})("Spring");
    field(base, 2, 0, "Mass:", &Rule::baseMass, 1, Rule::BaseSpring);
    field(base, 3, 0, "Stiffness:", &Rule::baseStiffness, 1, Rule::BaseSpring);
    field(base, 4, 0, "Damping:", &Rule::baseDamping, .1f, Rule::BaseSpring);
    struct Axis { const char *name; float Rule::*min, Rule::*max, Rule::*friction; };
    constexpr Axis axes[] = {
        {"Left", &Rule::baseMinLeft, &Rule::baseMaxLeft, &Rule::baseLeftFriction},
        {"Up", &Rule::baseMinUp, &Rule::baseMaxUp, &Rule::baseUpFriction},
        {"Forward", &Rule::baseMinForward, &Rule::baseMaxForward, &Rule::baseForwardFriction},
    };
    for (int i = 0; i < 3; ++i) {
        const auto &a = axes[i];
        const auto rgb = QcAxisColors[i];
        base.AddLabel({1, i + 1}, rgb)(a.name);
        field(base, 2, i + 1, "Min:", a.min, .5f, Rule::BaseSpring, Signed, rgb);
        field(base, 3, i + 1, "Max:", a.max, .5f, Rule::BaseSpring, Signed, rgb);
        field(base, 4, i + 1, "Friction:", a.friction, .1f, Rule::BaseSpring, Positive, rgb);
    }
    s->status = view.AddLabel({4, 0, 7});
    s->Fields();
    s->Update();
}

JigglePanel::~JigglePanel() = default;

void JigglePanel::Load(std::string path, std::vector<std::string> bones, ViewportSettings *settings)
{
    auto &s = *m_state;
    s.settings = settings;
    s.reloadFailed = false;
    std::string failure;
    if (settings)
        failure = s.editor.Load(std::move(path), std::move(bones));
    else
        s.editor = {};
    s.bone = s.editor.FirstRule();
    s.Update();
    s.Fields();
    s.Highlight();
    if (!failure.empty())
        s.status(failure);
}
