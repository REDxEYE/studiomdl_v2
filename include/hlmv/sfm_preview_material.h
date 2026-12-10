#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "render_math.h"
#include "togl/vcs.h"

struct SfmPreviewTexture
{
    unsigned unit = 0;
    std::string name;
    RenderColor fallback{255, 255, 255};
    bool srgb = false, cube = false, opaqueAlpha = false;
};

struct SfmPreviewMaterial
{
    ShaderCombo combo;
    std::vector<SfmPreviewTexture> textures;
    std::map<int, Vector4D> vc, pc;
    const char *blend = "NONE";
    std::optional<float> alphaTest;
    float alpha = 1.f;
    bool baseOpacity = false;
    bool noCull = false, ignoreZ = false, decal = false;
    // Pixel registers of per-frame state: camera xyz, six-face ambient cube, Source's packed local lights
    // (color/position pairs, the fourth light in their w), ambient cube luminance.
    std::optional<int> cameraPc, ambientPc, lightsPc, luminancePc;
    // SFM's SSAO buffer: its sampler unit (planned white) and the cScreenSize register mapping window position to it.
    std::optional<int> occlusionUnit, screenPc;
    // Eyeball meshes: (register, row of CompiledPreview.eyes: origin, up, iris U, iris V) set per eyeball.
    std::vector<std::pair<int, int>> eyeVc, eyePc;
};

SfmPreviewMaterial PlanSfmPreviewMaterial(std::string_view shader, const std::map<std::string, std::string, std::less<>> &params,
                                          bool baseAlpha, unsigned lightCount);
