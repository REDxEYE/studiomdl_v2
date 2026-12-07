#pragma once

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class QcFormView;
struct RenderColor;
struct ViewportSettings;

struct MaterialBuildReport
{
    int index;
    std::string error;
    std::vector<std::string> ignored;
};

class MaterialPanel
{
public:
    struct Services {
        std::function<void()> redraw;
        std::function<void(std::string_view)> copy;
        std::function<void(std::string_view)> error;
        std::function<bool(RenderColor, const std::function<void(RenderColor)> &)> pickColor;
    };

    MaterialPanel(QcFormView &view, Services services);
    ~MaterialPanel();
    void Load(std::string_view path, const std::vector<std::string> &textures, const std::vector<std::string> &paths,
              ViewportSettings &settings, std::span<const MaterialBuildReport> reports = {});
    void Unload();
    void ReportBuild(int index, std::string_view error, const std::vector<std::string> &ignored);

private:
    struct State;
    std::unique_ptr<State> m_state;
};
