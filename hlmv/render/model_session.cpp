#include "model_session.h"
#include "studio_anim.h"

#include <algorithm>
#include <exception>

MdlMesh LoadViewerModel(std::string_view path, ViewportSettings &settings,
                       const std::function<void(std::string_view)> &warn)
{
    auto mesh = LoadMdlMesh(path);
    std::shared_ptr<StudioAnimation> animation;
    try
    {
        animation = std::make_shared<StudioAnimation>(path);
    }
    catch (const std::exception &error)
    {
        if (warn)
            warn(error.what());
    }
    settings.animation = std::move(animation);
    settings.bodygroups.assign(mesh.info.bodyParts.size(), 0);
    settings.skin = 0;
    settings.hitboxSets = mesh.hitboxSets;
    ResetViewerFlex(settings, mesh.flex.controllers);
    settings.materialEdits.assign(mesh.textures.size(), {});
    ++settings.materialRevision;
    return mesh;
}

float ViewerFlexRaw(const FlexController &controller, float value, bool raw)
{
    if (!raw && controller.min != controller.max)
        value = (value - controller.min) / (controller.max - controller.min);
    return std::clamp(value, 0.f, 1.f);
}

void ResetViewerFlex(ViewportSettings &settings, std::span<const FlexController> controllers)
{
    settings.flexRaw.resize(controllers.size());
    std::ranges::transform(controllers, settings.flexRaw.begin(), [](const FlexController &controller) {
        return ViewerFlexRaw(controller, 0.f);
    });
    ++settings.flexRevision;
}
