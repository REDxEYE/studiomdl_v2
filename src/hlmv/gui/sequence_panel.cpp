#include "sequence_panel.h"
#include "qc_panel.h"
#include "viewer_logic.h"
#include "viewport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

struct SequencePanel::State
{
    struct Layer {
        QcFormView::ChoiceField choice;
        QcFormView::SliderField weightSlider;
        std::vector<int> sequences;
        std::string filter;
        int selected = -1;
        float weight = 0;
    };
    struct Pose {
        QcFormView::ChoiceField choice;
        QcFormView::SliderField slider;
        QcFormView::TextField text;
        int index = -1;
    };
    std::array<Layer, 5> layers;
    std::array<Pose, 8> poses;
    SequenceListOptions options;
    ViewportSettings *settings = nullptr;
    FrameDisplay display;
    std::function<void()> redraw;
    QcFormView::ChoiceField modifiers, frameLayer;
    QcFormView::SliderField speed;
    QcFormView::Text speedText, groundText, blendText;
    int layer = 0, lastBlend = -1;
    float blendTime = StudioAnimation::DefaultBlendTime;
    bool blendChanges = false;

    StudioAnimation *Anim() const
    {
        auto *anim = settings ? settings->animation.get() : nullptr;
        return anim && anim->SequenceCount() > 0 ? anim : nullptr;
    }

    void Stats() const
    {
        const auto *anim = Anim();
        const float scale = settings ? settings->speedScale : 0;
        speedText(std::format("x {:.2f} = {:.1f} fps", scale, anim ? scale * anim->GetFPS() : 0.f));
        groundText(anim ? std::format("Speed: {:.2f}", anim->GetGroundSpeed()) : std::string{});
    }

    void Frame() const
    {
        const auto *anim = Anim();
        display(anim ? anim->GetMaxFrame(layer) : 0, anim ? anim->GetFrame(layer) : 0.f);
    }

    void ApplyLayer(int slot, int index, bool restart)
    {
        auto *anim = Anim();
        auto &row = layers[slot];
        if (!anim || index < 0 || size_t(index) >= row.sequences.size())
            return;
        row.selected = row.sequences[index];
        if (slot == 0) {
            if (restart || anim->GetSequence() != row.selected)
                anim->SetSequence(row.selected);
            modifiers.set(anim->ActivityModifiers(row.selected));
            Stats();
        } else {
            anim->SetOverlaySequence(slot - 1, row.selected, row.weight);
        }
        Frame();
        redraw();
    }

    void FillLayer(int slot, const SequenceList &list)
    {
        auto &row = layers[slot];
        auto choices = list.Filter(row.filter);
        const auto selected = std::ranges::find(choices.selectionToSequence, row.selected);
        const int index = selected == choices.selectionToSequence.end() ? 0 : int(selected - choices.selectionToSequence.begin());
        row.sequences = std::move(choices.selectionToSequence);
        row.choice.set(choices.names);
        if (!row.sequences.empty()) {
            row.choice.select(index);
            ApplyLayer(slot, index, false);
        }
    }

    void Speed(float value)
    {
        if (!settings)
            return;
        settings->speedScale = value;
        speed.set(value);
        Stats();
    }

    void SyncPose(int index)
    {
        auto &pose = poses[index];
        auto *anim = Anim();
        float min, max;
        if (!anim || !anim->GetPoseParameterRange(pose.index, &min, &max))
            return;
        const float value = anim->GetPoseParameter(pose.index);
        pose.slider.set(max != min ? std::clamp((value - min) / (max - min), 0.f, 1.f) : 0.f);
        pose.text.set(std::format("{:.1f}", value));
    }

    void EditPose(int index, float value)
    {
        if (auto *anim = Anim(); anim && std::isfinite(value)) {
            anim->SetPoseParameter(poses[index].index, value);
            for (int i = 0; i < std::ssize(poses); ++i)
                if (poses[i].index == poses[index].index)
                    SyncPose(i);
            Stats();
            Frame();
            redraw();
        }
    }
};

SequencePanel::SequencePanel(QcFormView &view, FrameDisplay display, std::function<void()> redraw)
    : m_state(std::make_unique<State>())
{
    auto *s = m_state.get();
    s->display = std::move(display);
    s->redraw = std::move(redraw);
    for (int i = 0; i < std::ssize(s->layers); ++i) {
        auto &row = s->layers[i];
        row.choice = view.AddChoice({i, 0}, i == 0 ? "Sequence:" : "Overlay:", [s, i](int index) {
            s->ApplyLayer(i, index, true);
        });
        if (i > 0)
            row.weightSlider = view.AddSlider({i, 1}, "Weight:", 100, [s, i](float value) {
                auto &layer = s->layers[i];
                layer.weight = value;
                if (auto *anim = s->Anim(); anim && layer.selected >= 0) {
                    anim->SetOverlaySequence(i - 1, layer.selected, value);
                    s->redraw();
                }
            });
        else
            s->groundText = view.AddLabel({i, 1});
        view.AddText({i, 2}, "Filter:", "", [s, i](std::string_view filter) {
            s->layers[i].filter = filter;
            if (auto *anim = s->Anim())
                s->FillLayer(i, SequenceList(*anim, s->options));
        });
    }
    s->frameLayer = view.AddChoice({5, 0}, "Frame target:", [s](int layer) { s->layer = layer; s->Frame(); });
    s->frameLayer.set({"Base", "Overlay 1", "Overlay 2", "Overlay 3", "Overlay 4"});
    s->speed = view.AddSlider({5, 1}, "Speed:", 100, [s](float value) { s->Speed(value); });
    s->speedText = view.AddLabel({5, 2});
    view.AddButton({6, 0}, "Play", [s] { s->Speed(1.f); });
    view.AddButton({6, 1}, "Pause", [s] { s->Speed(0.f); });
    view.AddSlider({6, 2}, "Blend time:", 100, [s](float value) {
        s->blendTime = value;
        if (auto *anim = s->Anim())
            anim->SetBlendTime(value);
    }).set(s->blendTime);
    view.AddCheck({7, 0}, "Blend changes", [s](bool enabled) {
        s->blendChanges = enabled;
        if (auto *anim = s->Anim())
            anim->blendSequenceChanges = enabled;
    });
    view.AddButton({7, 1}, "Blend Now", [s] {
        if (auto *anim = s->Anim()) {
            anim->StartBlending();
            s->layers[0].selected = anim->GetSequence();
            s->FillLayer(0, SequenceList(*anim, s->options));
        }
    });
    s->blendText = view.AddLabel({7, 2});
    s->modifiers = view.AddChoice({8, 0, 3}, "Modifiers:", [](int) {});
    for (int i = 0; i < std::ssize(s->poses); ++i) {
        auto &pose = s->poses[i];
        pose.choice = view.AddChoice({i, 3}, "Pose:", [s, i](int index) {
            s->poses[i].index = index;
            s->SyncPose(i);
        });
        pose.slider = view.AddSlider({i, 4}, "", 1000, [s, i](float value) {
            auto *anim = s->Anim();
            float min, max;
            if (anim && anim->GetPoseParameterRange(s->poses[i].index, &min, &max))
                s->EditPose(i, std::lerp(min, max, value));
        });
        pose.text = view.AddText({i, 5}, "", "", [s, i](std::string_view text) {
            if (const auto value = ParseVmtFloat(text))
                s->EditPose(i, *value);
        });
    }
    Load(nullptr);
}

SequencePanel::~SequencePanel() = default;

void SequencePanel::Load(ViewportSettings *settings, const std::vector<std::string> &fallback)
{
    auto &s = *m_state;
    s.settings = settings;
    s.layer = 0;
    s.frameLayer.select(0);
    auto *anim = s.Anim();
    std::optional<SequenceList> list;
    std::vector<std::string> poseNames;
    if (anim) {
        list.emplace(*anim, s.options);
        anim->blendSequenceChanges = s.blendChanges;
        anim->SetBlendTime(s.blendTime);
        for (int i = 0; i < anim->PoseParameterCount(); ++i) {
            poseNames.push_back(anim->PoseParameterName(i));
            anim->SetPoseParameter(i, 0.f);
        }
    } else {
        s.modifiers.set({});
    }
    for (int i = 0; i < std::ssize(s.layers); ++i) {
        auto &row = s.layers[i];
        row.selected = -1;
        row.weight = 0;
        if (i > 0)
            row.weightSlider.set(0);
        if (list)
            s.FillLayer(i, *list);
        else {
            row.sequences.clear();
            row.choice.set(fallback);
        }
    }
    for (int i = 0; i < std::ssize(s.poses); ++i) {
        auto &pose = s.poses[i];
        const bool used = size_t(i) < poseNames.size();
        pose.index = used ? i : -1;
        pose.choice.show(used);
        pose.slider.show(used);
        pose.text.show(used);
        if (used) {
            pose.choice.set(poseNames);
            pose.choice.select(i);
            s.SyncPose(i);
        }
    }
    s.speed.set(settings ? settings->speedScale : 1.f);
    s.Stats();
    s.lastBlend = -1;
    Tick();
}

void SequencePanel::SetOption(SequenceOption option, bool enabled)
{
    auto &s = *m_state;
    switch (option) {
    case SequenceOption::Activities: s.options.showActivities = enabled; break;
    case SequenceOption::Hidden: s.options.showHidden = enabled; break;
    case SequenceOption::Indices: s.options.showIndices = enabled; break;
    case SequenceOption::Sort: s.options.sort = enabled; break;
    }
    if (auto *anim = s.Anim()) {
        const SequenceList list(*anim, s.options);
        for (int i = 0; i < std::ssize(s.layers); ++i)
            s.FillLayer(i, list);
    }
}

void SequencePanel::Scrub(int frame)
{
    auto &s = *m_state;
    if (auto *anim = s.Anim()) {
        anim->SetFrame(s.layer, frame);
        s.Speed(0);
        s.Frame();
        s.redraw();
    }
}

int SequencePanel::CurrentFrame() const
{
    const auto *anim = m_state->Anim();
    return anim ? int(anim->GetFrame(m_state->layer)) : -1;
}

void SequencePanel::Tick()
{
    auto &s = *m_state;
    s.Frame();
    const auto *anim = s.Anim();
    const int blend = anim ? int(anim->GetTransitionAmount() * 100000) : 0;
    if (blend != s.lastBlend) {
        s.lastBlend = blend;
        s.blendText(std::format("{:.3f} %", blend / 1000.f));
    }
}
