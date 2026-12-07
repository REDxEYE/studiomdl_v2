#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class QcFormView;
struct ViewportSettings;

class JigglePanel
{
public:
    JigglePanel(QcFormView &view, std::function<void()> redraw, std::function<void(std::string_view)> error,
                std::function<bool(std::string_view)> reload);
    ~JigglePanel();
    void Load(std::string path, std::vector<std::string> bones, ViewportSettings *settings);

private:
    struct State;
    std::unique_ptr<State> m_state;
};
