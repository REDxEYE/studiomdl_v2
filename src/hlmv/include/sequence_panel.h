#pragma once

#include <functional>
#include <memory>
#include <vector>
#include <string>

class QcFormView;
struct ViewportSettings;

enum class SequenceOption { Activities, Hidden, Indices, Sort };

class SequencePanel
{
public:
    using FrameDisplay = std::function<void(int maxFrame, float frame)>;
    SequencePanel(QcFormView &view, FrameDisplay display, std::function<void()> redraw);
    ~SequencePanel();
    void Load(ViewportSettings *settings, const std::vector<std::string> &fallback = {});
    void SetOption(SequenceOption option, bool enabled);
    void Scrub(int frame);
    int CurrentFrame() const;
    void Tick();

private:
    struct State;
    std::unique_ptr<State> m_state;
};
