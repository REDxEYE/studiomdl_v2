#include "qc_panel.h"
#include "viewer_logic.h"
struct IkRulePanel::State
{
    IkRuleQC rule{.chain = "lfoot", .type = "footstep", .rangeStart = "..", .rangePeak = "..",
                  .rangeTail = "..", .rangeEnd = ".."};
    std::vector<std::string> bones{"None"};
    QcFormView::ChoiceField bone;
    QcFormView::TextField attachment;
    QcFormView::Text output;

    void Update() const { output(BuildIkRuleQC(rule)); }
};

IkRulePanel::IkRulePanel(QcFormView &view, QcFrame frame) : m_state(std::make_unique<State>())
{
    auto *s = m_state.get();
    static const std::vector<std::string> chains{"lfoot", "rfoot", "lhand", "rhand"};
    static const std::vector<std::string> types{"footstep", "touch", "release", "attachment", "unlatch"};
    view.AddChoice({0, 0}, "Chain:", [s](int index) { s->rule.chain = chains[index]; s->Update(); }).set(chains);
    view.AddChoice({0, 1}, "Type:", [s](int index) {
        s->rule.type = types[index];
        s->bone.show(s->rule.type == "touch");
        s->attachment.show(s->rule.type == "attachment");
        s->Update();
    }).set(types);
    s->bone = view.AddChoice({0, 2}, "Bone:", [s](int index) {
        s->rule.touchBone = index ? s->bones[index] : std::string{};
        s->Update();
    });
    s->bone.set(s->bones);
    s->bone.show(false);
    s->attachment = view.AddText({0, 3}, "Attachment:", "", [s](std::string_view value) {
        s->rule.attachment = value;
        s->Update();
    });
    s->attachment.show(false);

    view.AddCheck({1, 0}, "Range", [s](bool value) { s->rule.range = value; s->Update(); });
    const auto frameField = [&](int row, int column, const char *label, const char *initial, std::string &value) {
        auto field = view.AddText({row, column + 1}, "", initial, [s, &value](std::string_view text) {
            value = text;
            s->Update();
        });
        view.AddButton({row, column}, label, [s, frame, set = std::move(field.set), &value] {
            if (const int current = frame(); current >= 0) {
                value = std::to_string(current);
                set(value);
                s->Update();
            }
        });
    };
    frameField(1, 1, "start", "..", s->rule.rangeStart);
    frameField(1, 3, "peak", "..", s->rule.rangePeak);
    frameField(2, 1, "tail", "..", s->rule.rangeTail);
    frameField(2, 3, "end", "..", s->rule.rangeEnd);
    view.AddCheck({3, 0}, "Contact", [s](bool value) { s->rule.contact = value; s->Update(); });
    frameField(3, 1, "frame", "", s->rule.contactFrame);
    view.AddChoice({4, 0, 3}, "Transform using:", [s](int index) {
        s->rule.usingTransform = index;
        s->Update();
    }).set({"neither", "source", "sequence"});
    s->output = view.AddText({5, 0, 5}, "QC String:", "", {}).set;
    s->Update();
}

IkRulePanel::~IkRulePanel() = default;

void IkRulePanel::SetBones(const std::vector<std::string> &bones)
{
    auto &s = *m_state;
    s.bones.resize(1);
    s.bones.insert(s.bones.end(), bones.begin(), bones.end());
    s.rule.touchBone.clear();
    s.bone.set(s.bones);
    s.Update();
}

void BuildEventPanel(QcFormView &view, QcFrame frame)
{
    struct Event {
        std::string frame = "0", sound;
        QcFormView::Text output;
        void Update() const { output(BuildEventSoundQC(frame, sound)); }
    };
    auto event = std::make_shared<Event>();
    auto field = view.AddText({0, 1}, "Frame:", "0", [event](std::string_view value) {
        event->frame = value;
        event->Update();
    });
    view.AddButton({0, 0}, "Current frame", [event, frame = std::move(frame), set = std::move(field.set)] {
        if (const int current = frame(); current >= 0) {
            event->frame = std::to_string(current);
            set(event->frame);
            event->Update();
        }
    });
    view.AddText({0, 2, 2}, "Sound:", "", [event](std::string_view value) {
        event->sound = value;
        event->Update();
    });
    event->output = view.AddText({1, 0, 4}, "QC String:", "", {}).set;
    event->Update();
}
