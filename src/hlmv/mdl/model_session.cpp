#include "model_session.h"
#include "studio_anim.h"
#include "tier1_v2/path_utils.hpp"

#include <algorithm>
#include <exception>

std::string FindSfmShaderDirectory(std::string_view path)
{
    if (path.empty())
        return {};
    const auto root = vstd::paths::to_fs(path);
    for (const auto *relative : {"game/platform/shaders/fxc", "platform/shaders/fxc", "."})
    {
        const auto shaders = root / relative;
        std::error_code error;
        if (std::filesystem::is_regular_file(shaders / "vertexlit_and_unlit_generic_vs30.vcs", error) &&
            std::filesystem::is_regular_file(shaders / "vertexlit_and_unlit_generic_ps30.vcs", error))
        {
            const auto absolute = std::filesystem::absolute(shaders, error);
            if (!error)
                return vstd::paths::to_utf8(absolute.lexically_normal());
        }
    }
    return {};
}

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
    settings.gizmoBone = -1;
    ResetViewerFlex(settings, mesh.flex.controllers);
    settings.eyeConvergence = 0.f;
    settings.eyeRestDirection = false;
    settings.eyeEdits.reset();
    settings.gizmoEye = -1;
    settings.reportEyeRotation = {};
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
