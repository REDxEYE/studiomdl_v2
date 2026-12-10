#include "sfm_preview_material.h"
#include "sfm_generic_material.h"

#include <sstream>

namespace
{
struct Texture : SfmPreviewTexture
{
    enum Target { Target2D, TargetCubeMap };
    bool used = false;
    bool swizzleAvailable() const { return true; } // the host replaces alpha in decoded pixels
};

void UploadSolidColor(Texture &texture, RenderColor color)
{
    texture.fallback = color;
    texture.used = true;
}

struct Params
{
    const std::map<std::string, std::string, std::less<>> &values;
    bool baseAlpha;

    std::string getString(const char *key) const {
        const auto it = values.find(key);
        return it == values.end() ? std::string() : std::string(sfm::Trimmed(it->second));
    }
    bool has(const char *key) const { return !getString(key).empty(); }
    float getFloat(const char *key, float fallback = 0) const {
        const auto text = getString(key);
        float value;
        return sfm::ParseFloat(text, value) && std::isfinite(value) ? value : fallback;
    }
    int getInt(const char *key, int fallback = 0) const {
        const auto text = getString(key);
        int value;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        return error == std::errc{} && end == text.data() + text.size() ? value : fallback;
    }
    void getVector(const char *key, Vector4D &value) const {
        const auto text = getString(key);
        if (text.empty())
            return;
        const bool bytes = text.front() == '{';
        if (text.size() < 2 || (text.front() != '[' && !bytes) || text.back() != (bytes ? '}' : ']'))
            fail(std::format("expected [r g b] or {{r g b}} for {}", key));
        std::istringstream in(text.substr(1, text.size() - 2));
        float x, y, z;
        if (!(in >> x >> y >> z) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            fail(std::format("invalid {}", key));
        const float scale = bytes ? 1.f / 255.f : 1.f;
        value = {x * scale, y * scale, z * scale, value.w};
    }
    void loadTexture(Texture &texture, std::string_view name, bool srgb) const {
        texture.used = true;
        texture.name = name;
        texture.srgb = srgb;
        if (texture.cube)
            texture.fallback = {0, 0, 0};
        std::ranges::replace(texture.name, '\\', '/');
        if (vstd::iequals(vstd::substr_right(texture.name, 4), ".vtf"))
            texture.name.resize(texture.name.size() - 4);
    }
    void getTexture(Texture &texture, const char *key, RenderColor fallback, bool srgb,
                    bool *hasAlpha = nullptr, bool opaqueAlpha = false) const {
        loadTexture(texture, getString(key), srgb);
        texture.fallback = fallback;
        texture.opaqueAlpha = opaqueAlpha;
        if (hasAlpha)
            *hasAlpha = baseAlpha && !texture.name.empty();
    }
    void accept(std::initializer_list<const char *>) const {}
    [[noreturn]] void fail(std::string_view message) const { throw std::invalid_argument(std::string(message)); }
};

struct Material
{
    ShaderCombo combo;
    Texture base;
    std::array<Texture, 16> textures;
    std::array<Texture *, 4> wrinkleFallbacks{};
    std::map<int, Vector4D> psConstants, vsConstants;
    std::vector<std::string> ignored;
    Vector4D color, color2;
    float alpha;
    MaterialBlend blend = MaterialBlend::None;
    bool hasDetail = false, opacityFromBaseAlpha = false, alphaTest = false;
    float alphaTestReference = .7f;

    Texture &addTexture(unsigned unit, Texture::Target target = Texture::Target2D) {
        auto &texture = textures.at(unit);
        texture.unit = unit;
        texture.cube = target == Texture::TargetCubeMap;
        return texture;
    }
};

SfmPreviewMaterial PlanEye(const Params &params, bool refract, unsigned lightCount)
{
    auto setup = sfm::BuildEyeSetup(params, refract, lightCount);
    SfmPreviewMaterial result;
    result.combo = std::move(setup.combo);
    const auto texture = [&](unsigned unit, const char *key, RenderColor fallback, bool srgb) {
        Texture t;
        t.unit = unit;
        if (key)
            params.loadTexture(t, params.getString(key), srgb);
        t.fallback = fallback;
        result.textures.push_back(std::move(t));
    };
    result.eyeVc = {{48, 0}, {50, 2}, {51, 3}};
    if (!refract)
    {
        texture(0, "$basetexture", sfm::kWhite, true);
        texture(1, "$iris", sfm::kWhite, true);
        texture(2, nullptr, sfm::kBlack, false); // shortcut: no procedural glint render target
        result.eyeVc.emplace_back(49, 1);
        result.vc = {{52, {0, 0, 0, 0}}, {53, {0, 0, 0, 0}}}; // $glintu/$glintv onto the unused glint
        result.pc = {{1, {1, 1, 1, 1}}, {30, {1, 1, 1, 1}}}; // glint damping; LDR scales
        result.cameraPc = 11;
        return result;
    }
    texture(0, "$corneatexture", sfm::kEmptyCornea, false);
    texture(1, "$iris", sfm::kWhite, true);
    Texture envmap;
    envmap.unit = 2;
    envmap.cube = true;
    sfm::LoadEnvmap(params, envmap, true);
    result.textures.push_back(std::move(envmap));
    texture(3, "$ambientoccltexture", sfm::kWhite, true);
    texture(4, setup.lightwarp ? "$lightwarptexture" : nullptr, sfm::kWhite, false);
    texture(8, nullptr, sfm::kWhite, false); // SSAO buffer, white without one
    result.occlusionUnit = 8;
    result.screenPc = 32;
    result.eyePc = {{1, 0}, {2, 2}, {3, 3}};
    result.pc = {{0, setup.const0}, {5, setup.ambientOcclColor}, {6, setup.const6}, {30, {1, 1, 1, 1}}};
    result.cameraPc = 4;
    result.lightsPc = 20;
    result.luminancePc = 10;
    return result;
}
}

SfmPreviewMaterial PlanSfmPreviewMaterial(std::string_view shader, const std::map<std::string, std::string, std::less<>> &values,
                                          bool baseAlpha, unsigned lightCount)
{
    if (lightCount > 4)
        throw std::invalid_argument("expected zero to four SFM preview lights");
    const Params params{values, baseAlpha};
    const bool eyes = vstd::iequals(shader, "Eyes");
    if (eyes || vstd::iequals(shader, "EyeRefract"))
        return PlanEye(params, !eyes, lightCount);
    const bool unlit = vstd::iequals(shader, "UnlitGeneric");
    if (!unlit && !vstd::iequals(shader, "VertexLitGeneric"))
        throw std::invalid_argument("SFM Blender preview supports VertexLitGeneric, UnlitGeneric, Eyes and EyeRefract materials");
    auto material = sfm::BuildGenericMaterial<Material>(params, unlit, lightCount, false);
    material->psConstants[30] = {1, 1, 1, 1}; // HLMV InitStandard: LDR output and envmap scales.
    if (material->combo.vs != "phong_vs30")
        material->psConstants[20] = {0, 0, 0, float(material->opacityFromBaseAlpha)};
    if (material->combo.wrinkle)
        for (size_t i = 0; i < material->wrinkleFallbacks.size(); ++i)
            if (const auto *fallback = material->wrinkleFallbacks[i]) {
                material->textures[9 + i] = *fallback;
                material->textures[9 + i].unit = 9 + i;
            }
    SfmPreviewMaterial result;
    result.combo = std::move(material->combo);
    result.vc = std::move(material->vsConstants);
    result.pc = std::move(material->psConstants);
    result.textures.push_back(std::move(material->base));
    for (auto &texture : material->textures)
        if (texture.used)
            result.textures.push_back(std::move(texture));
    constexpr const char *blends[]{"NONE", "ALPHA", "ADD", "BLEND_ADD"};
    result.blend = blends[static_cast<unsigned>(material->blend)];
    result.alpha = material->alpha;
    result.baseOpacity = material->opacityFromBaseAlpha;
    if (material->alphaTest)
        result.alphaTest = material->alphaTestReference;
    result.noCull = params.getInt("$nocull");
    result.ignoreZ = params.getInt("$ignorez");
    result.decal = params.getInt("$decal");
    if (result.combo.vs == "phong_vs30")
    {
        result.ambientPc = 4, result.cameraPc = 11, result.lightsPc = 20;
        Texture occlusion; // TOOL_MODE's SSAO buffer, white without one
        occlusion.unit = 15;
        result.textures.push_back(std::move(occlusion));
        result.occlusionUnit = 15;
        result.screenPc = 32;
    }
    else if (result.combo.vs == "vertexlit_and_unlit_generic_bump_vs30")
        result.ambientPc = 5, result.cameraPc = 20, result.lightsPc = 13;
    else
        result.cameraPc = 20;
    return result;
}
