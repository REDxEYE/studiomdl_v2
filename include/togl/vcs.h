#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// VCS file stems and combo indices of one vertex/pixel shader pair.
struct ShaderCombo
{
    std::string vs, ps;
    uint32_t vsStatic = 0, vsDynamic = 0, psStatic = 0, psDynamic = 0;
    bool wrinkle = false; // Phong PS consumes signed wrinkle in TEXCOORD5.w
    auto operator<=>(const ShaderCombo &) const = default;
};
namespace togl
{
// Returns translated GLSL for one exact combo, or throws with a diagnostic.
std::string LoadVcsShader(const std::filesystem::path &file, uint32_t staticID, uint32_t dynamicID);
// Bodies for Blender GPUShaderCreateInfo; the host declares the fixed preview interface.
std::array<std::string, 2> LoadBlenderPreviewShader(const std::filesystem::path &shaderDir, bool halfLambert);
struct BlenderMaterialShader
{
    std::string vertex, fragment;
    std::vector<std::string> varyings, lightUniforms;
    std::vector<std::pair<unsigned, bool>> samplers; // unit, cube
};
BlenderMaterialShader LoadBlenderMaterialShader(const std::filesystem::path &shaderDir, const ShaderCombo &combo);
bool ExportVcsShaders(const std::filesystem::path &file, const std::filesystem::path &output,
                      uint32_t sampleCount, std::optional<uint32_t> staticID, bool comboJson = false);
}
