#pragma once

#include "viewport.h"

// Accept an SFM install directory, its game directory, or the shader directory itself.
std::string FindSfmShaderDirectory(std::string_view path);

// Load the mesh, attach animation when available, and reset only the per-model settings.
MdlMesh LoadViewerModel(std::string_view path, ViewportSettings &settings,
                       const std::function<void(std::string_view)> &warn = {});
float ViewerFlexRaw(const FlexController &controller, float value, bool raw = false);
void ResetViewerFlex(ViewportSettings &settings, std::span<const FlexController> controllers);
