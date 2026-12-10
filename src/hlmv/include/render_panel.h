#pragma once

#include <functional>

struct ViewportSettings;

enum class RenderToggle { Attachments, Bones, Normals, Tangents, WireframeOverlay, Specular, Hitboxes, OriginAxis, EyeLook, AmbientOcclusion };

class RenderPanelView
{
public:
    virtual ~RenderPanelView() = default;
    virtual void AddWireframeMode(bool wireframe, std::function<void(bool)> changed) = 0;
    virtual void AddToggle(RenderToggle id, const char *label, bool checked, std::function<void(bool)> changed) = 0;
    virtual void AddFov(float value, std::function<void(float)> changed) = 0;
    virtual void AddAxisLength(float value, int min, int max, std::function<void(float)> changed) = 0;
};

// Native widgets retain these callbacks. A null settings pointer means there is no active scene.
void BuildRenderPanel(RenderPanelView &view, const ViewportSettings &initial,
                      std::function<ViewportSettings *()> settings, std::function<void()> redraw);
void CopyRenderPanelSettings(const ViewportSettings &from, ViewportSettings &to);
