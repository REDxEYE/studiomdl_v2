#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <initializer_list>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include "material_blend.h"
#include <utility>

#include "render_math.h"
#include "togl/vcs.h"
#include "tier1_v2/string_utils.hpp"


namespace sfm
{
struct ComboSlot
{
    const char *name;
    uint32_t weight;
    uint32_t count;
};

struct ComboLayout
{
    const char *shader;
    uint32_t staticCount;
    uint32_t dynamicCount;
    std::span<const ComboSlot> combos;
};

#include "gl/sfm_shader_combos.inc"
#include "gl/sfm_shader_combos_manual.inc"

// Every layout must cover exactly its VCS static count with weights that are running products of counts.
constexpr bool Consistent(const ComboLayout &layout)
{
    uint32_t weight = 1;
    for (const auto &slot : layout.combos)
    {
        if (slot.weight != weight || slot.count == 0)
            return false;
        weight *= slot.count;
    }
    return weight == layout.staticCount;
}
static_assert(std::ranges::all_of(k_extractedLayouts, Consistent) && std::ranges::all_of(k_manualLayouts, Consistent));

static inline const ComboLayout *FindLayout(const std::string_view shader)
{
    for (const auto &layouts : {std::span<const ComboLayout>(k_extractedLayouts), std::span<const ComboLayout>(k_manualLayouts)})
        if (const auto it = std::ranges::find(layouts, shader, &ComboLayout::shader); it != layouts.end())
            return &*it;
    return nullptr;
}

// Static combo id of `shader` with the named combos set; unnamed combos are 0.
static inline uint32_t StaticComboId(std::string_view shader, std::initializer_list<std::pair<std::string_view, uint32_t>> values)
{
    const auto *layout = FindLayout(shader);
    if (!layout)
        throw std::runtime_error(std::format("no combo layout for {}", shader));
    uint32_t id = 0;
    for (const auto &[name, value] : values)
    {
        const auto slot = std::ranges::find_if(layout->combos, [&](const ComboSlot &s) { return s.name && name == s.name; });
        if (slot == layout->combos.end())
            throw std::runtime_error(std::format("{} has no combo {}", shader, name));
        if (value >= slot->count)
            throw std::runtime_error(std::format("{} combo {} = {} is outside 0..{}", shader, name, value, slot->count - 1));
        id += slot->weight * value;
    }
    return id;
}

// Dynamic combos for the viewport's draws: one directional light, no flashlight, no fog, uncompressed
// pre-skinned vertices. Values from the same DLL's dynamic GetIndex functions:
// vertexlit_and_unlit_generic_vs30 (0x10054190): COMPRESSED_VERTS 1, DYNAMIC_LIGHT 2, SKINNING 4, ...
// phong_ps30: NUM_LIGHTS has weight 4 (one light => 4).
constexpr uint32_t genericVsDynamicLight = 2;
constexpr uint32_t phongPsLightStride = 4;
constexpr uint32_t bumpPsAmbient = 10;
// Eyes_dx9 (0x1001AD10) VS dynamic: DYNAMIC_LIGHT weight 8 (COMPRESSED_VERTS 1, SKINNING 2, fog 4 below it).
constexpr uint32_t eyesVsDynamicLight = 8;
// EyeRefract_dx9 (0x10018420) VS dynamic: DYNAMIC_LIGHT weight 8, NUM_LIGHTS weight 16; PS dynamic NUM_LIGHTS weight 2.
constexpr uint32_t eyeRefractVsDynamicLight = 8, eyeRefractVsLightStride = 16, eyeRefractPsLightStride = 2;
// Default and stand-in texture colours (Source's white, gray, flat-normal and empty-cornea textures).
const RenderColor kWhite{255, 255, 255}, kBlack{0, 0, 0}, kGray{160, 160, 164}, kFlatNormal{128, 128, 255}, kEmptyCornea{128, 128, 0, 0};
inline float GammaToLinear(float gamma)
{
    gamma = std::clamp(gamma, 0.f, 1.f);
    return gamma <= 0.04045f ? gamma / 12.92f : std::pow((gamma + 0.055f) / 1.055f, 2.4f);
}

inline Vector4D GammaToLinear(const Vector4D &color)
{
    return {GammaToLinear(color.x), GammaToLinear(color.y), GammaToLinear(color.z), color.w};
}

// $envmap into `texture`; HLMV binds hlmv/cubemap as the local cubemap env_cubemap resolves to. False without $envmap
// unless `required` (EyeRefract always samples one).
bool LoadEnvmap(auto &params, auto &texture, bool required = false)
{
    auto name = params.getString("$envmap");
    if (name.empty() && !required)
        return false;
    if (name.empty() || vstd::iequals(name, "env_cubemap"))
        name = "hlmv/cubemap";
    params.loadTexture(texture, name, true);
    return true;
}

// BaseVSShader::EvaluateBlendRequirements(BASETEXTURE): blend for alpha modulation (`alpha` < 1), $vertexalpha, or
// base alpha that means translucency (CBaseShader::TextureIsTranslucent: an alpha channel, $translucent or $alphatest,
// alpha not used for self-illumination or envmap masking) unless alpha tested; $additive picks the additive pair.
bool EvaluateBlend(auto &params, auto &material, bool baseAlpha, float alpha)
{
    const bool alphaTest = params.getInt("$alphatest") != 0;
    const bool alphaUsedElsewhere =
        (params.getInt("$selfillum") && !params.has("$selfillummask")) || params.getInt("$basealphaenvmapmask");
    const bool textureTranslucent = baseAlpha && !params.getInt("$opaquetexture") && !alphaUsedElsewhere &&
                                    (params.getInt("$translucent") || alphaTest);
    const bool blend = alpha < 1 || params.getInt("$vertexalpha") || (textureTranslucent && !alphaTest);
    material.blend = params.getInt("$additive") ? (blend ? MaterialBlend::BlendAdd : MaterialBlend::Add)
                     : blend ? MaterialBlend::Blend : MaterialBlend::None;
    material.alphaTest = alphaTest;
    if (const float reference = params.getFloat("$alphatestreference"); reference > 0)
        material.alphaTestReference = reference;
    return textureTranslucent;
}

inline std::string_view Trimmed(std::string_view text)
{
    constexpr auto space = " \t\n\v\f\r";
    const auto first = text.find_first_not_of(space);
    return first == std::string_view::npos ? std::string_view{} : text.substr(first, text.find_last_not_of(space) - first + 1);
}

inline bool ParseFloat(std::string_view text, float &value)
{
    if (text.starts_with('+'))
        text.remove_prefix(1);
    const auto [end, error] = vstd::from_chars_float(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size();
}

// A colour parameter written as [r g b], {r g b} or one float for all channels (Source's material var parser
// accepts both); keeps `value.w`.
Vector4D GetColor(auto &params, const char *key, Vector4D value)
{
    const std::string raw = params.getString(key);
    const auto text = Trimmed(raw);
    if (text.empty())
        return value;
    if (text.front() == '[' || text.front() == '{')
    {
        params.getVector(key, value);
        return value;
    }
    const float scalar = params.getFloat(key);
    return {scalar, scalar, scalar, value.w};
}

// $detailscale as one float or [x y]; Source's default is 4.
Vector2D DetailScale(auto &params)
{
    const std::string raw = params.getString("$detailscale");
    auto text = Trimmed(raw);
    if (text.empty())
        return {4, 4};
    if (text.front() == '[' || text.front() == '{')
        text = text.substr(1, text.size() - 2);
    auto parts = vstd::split(text, " ");
    std::erase_if(parts, [](std::string_view part) { return part.empty(); });
    float x = 0, y = 0;
    const bool okX = !parts.empty() && ParseFloat(parts[0], x);
    const bool okY = parts.size() < 2 ? (y = x, true) : ParseFloat(parts[1], y);
    if (!okX || !okY || parts.size() > 2 || !std::isfinite(x) || !std::isfinite(y))
        params.fail("invalid $detailscale");
    return {x, y};
}
    // VertexLitGeneric/UnlitGeneric and $phong. Registers and samplers follow the SFM shaders (SDK 2013 layout,
    // checked against the translated GLSL); parameter handling ports CS:GO's vertexlitgeneric_dx9_helper.cpp and
    // phong_dx9_helper.cpp. No flashlight, seamless mapping or distance alpha.
    template<class Output>
    std::unique_ptr<Output> BuildGenericMaterial(auto &params, bool unlit, unsigned lightCount = 1, bool fog = true)
    {
        const bool phong = !unlit && params.getInt("$phong");
        auto out = std::make_unique<Output>();
        const bool bump = !phong && !unlit && params.has("$bumpmap");
        const bool diffuseWarp = !phong && !unlit && params.has("$lightwarptexture");
        auto &ps = out->psConstants;
        // Source binds its white texture when $basetexture is absent (SFM HLMV renders such meshes white).
        bool baseAlpha = false;
        params.getTexture(out->base, "$basetexture", kWhite, true, &baseAlpha);
        params.accept({"$model", "$surfaceprop", "$nodecal"});

        // c1 (SetModulationPixelShaderDynamicState_LinearColorSpace): GammaToLinear($color * $color2), $alpha.
        out->color = GetColor(params, "$color", {1, 1, 1, 1});
        out->color2 = GetColor(params, "$color2", {1, 1, 1, 1});
        out->alpha = std::clamp(params.getFloat("$alpha", 1), 0.f, 1.f);
        const auto modulation = WithW((out->color * out->color2).AsVector3D(), out->alpha);
        // Materials sharing a program must reset the transform after another draw's TextureScroll.
        out->vsConstants[48] = {1, 0, 0, 0};
        out->vsConstants[49] = {0, 1, 0, 0};
        ps[1] = GammaToLinear(modulation);

        out->opacityFromBaseAlpha = EvaluateBlend(params, *out, baseAlpha, modulation.w);

        const auto texture = [&](int unit, const char *key, RenderColor fallback, bool srgb) {
            if (!params.has(key))
                return false;
            params.getTexture(out->addTexture(unit), key, fallback, srgb);
            return true;
        };
        // $detail on sampler `unit`; $detailscale scales the base UVs into vc[52..53]
        // (SetVertexShaderTextureScaledTransform). Returns the blend mode, or -1 without a detail texture.
        const auto detail = [&](int unit, int modes) {
            if (!params.has("$detail"))
                return -1;
            const int mode = params.getInt("$detailblendmode");
            if (mode < 0 || mode >= modes)
                params.fail(std::format("unsupported $detailblendmode {}", mode));
            // IsSRGBDetailTexture: detail over base, fade and base over detail blend colours.
            texture(unit, "$detail", kGray, mode == 2 || mode == 3 || mode == 4);
            const auto scale = DetailScale(params);
            out->vsConstants[52] = {scale.x, 0, 0, 0};
            out->vsConstants[53] = {0, scale.y, 0, 0};
            out->hasDetail = true;
            return mode;
        };
        const bool halfLambert = params.getInt("$halflambert") != 0;
        const bool pixelFog = fog && params.getInt("$vertexfog") == 0; // !( $flags & MATERIAL_VAR_VERTEXFOG )
        const bool selfIllum = params.getInt("$selfillum") != 0;
        const auto selfIllumTint = GetColor(params, "$selfillumtint", {1, 1, 1, 0});
        const float tintFactor = params.getInt("$notint") ? -1.f : params.getInt("$blendtintbybasealpha") ? 0.f : 1.f;
        const auto loadEnvmap = [&](int unit) {
            using Texture = decltype(out->base);
            return params.has("$envmap") && LoadEnvmap(params, out->addTexture(unit, Texture::TargetCubeMap));
        };
        auto &combo = out->combo;
        if (bump || diffuseWarp)
        {
            const int detailMode = detail(2, 7);
            const bool selfIllumFresnel = selfIllum && detailMode < 0 && params.getInt("$selfillumfresnel") != 0;
            const bool envmapFromNormal = bump && !selfIllumFresnel && params.getInt("$normalmapalphaenvmapmask") != 0;
            // An explicit or base-alpha mask cannot be sampled by the bump variant; normal alpha takes precedence.
            const bool envmap = (!bump || envmapFromNormal ||
                                 (!params.getInt("$basealphaenvmapmask") && !params.has("$envmapmask"))) && loadEnvmap(1);
            const bool lightwarp = diffuseWarp && !selfIllumFresnel && texture(9, "$lightwarptexture", kWhite, false);
            params.getTexture(out->addTexture(3), "$bumpmap", kFlatNormal, false);
            if (envmap)
            {
                ps[0] = GammaToLinear(GetColor(params, "$envmaptint", {1, 1, 1, 0}));
                const float contrast = params.getFloat("$envmapcontrast");
                ps[2] = {contrast, contrast, contrast, 0};
                ps[3] = GetColor(params, "$envmapsaturation", {1, 1, 1, 0});
            }
            ps[4] = WithW(selfIllumTint.AsVector3D(), detailMode >= 0 ? params.getFloat("$detailblendfactor", 1) : 1);
            if (selfIllumFresnel)
            {
                Vector4D minMaxExp{0, 1, 1, 0};
                params.getVector("$selfillumfresnelminmaxexp", minMaxExp);
                const float bias = minMaxExp.y != 0 ? minMaxExp.x / minMaxExp.y : 0;
                ps[11] = {1 - bias, bias, minMaxExp.z, minMaxExp.y};
            }
            ps[12] = {tintFactor, 0, 0, 0};
            combo.vs = "vertexlit_and_unlit_generic_bump_vs30";
            combo.ps = "vertexlit_and_unlit_generic_bump_ps30";
            combo.vsStatic = StaticComboId(combo.vs, {{"HALFLAMBERT", halfLambert}, {"USE_WITH_2B", 1},
                                                       {"DECAL", params.getInt("$decal") != 0}, {"DOPIXELFOG", pixelFog}});
            combo.psStatic = StaticComboId(combo.ps, {
                {"CUBEMAP", envmap}, {"DIFFUSELIGHTING", 1}, {"LIGHTWARPTEXTURE", lightwarp},
                {"SELFILLUM", selfIllum && (baseAlpha || selfIllumFresnel)}, {"SELFILLUMFRESNEL", selfIllumFresnel},
                {"NORMALMAPALPHAENVMAPMASK", envmap && envmapFromNormal}, {"HALFLAMBERT", halfLambert},
                {"DETAILTEXTURE", detailMode >= 0}, {"DETAIL_BLEND_MODE", uint32_t(std::max(detailMode, 0))}, {"DOPIXELFOG", pixelFog}});
            combo.psDynamic = bumpPsAmbient + 2 * lightCount;
            return out;
        }
        if (!phong)
        {
            const int detailMode = detail(2, 10);
            const bool envmap = loadEnvmap(1);
            const bool envmapMask = texture(4, "$envmapmask", kWhite, false);
            const bool selfIllumMask = selfIllum && texture(11, "$selfillummask", kWhite, false);
            if (selfIllum && !selfIllumMask)
                UploadSolidColor(out->addTexture(11), kBlack);
            const bool selfIllumInEnvmapMask = selfIllum && envmapMask && params.getInt("$selfillum_envmapmask_alpha") != 0;
            // SFM has no permutation with both ENVMAPMASK and BASEALPHAENVMAPMASK.
            const bool baseAlphaEnvmapMask = !envmapMask && params.getInt("$basealphaenvmapmask") != 0;
            if (envmap)
            {
                ps[0] = GammaToLinear(GetColor(params, "$envmaptint", {1, 1, 1, 0}));
                const float contrast = params.getFloat("$envmapcontrast");
                ps[2] = {contrast, contrast, contrast, 0};
            }
            ps[3] = WithW(GetColor(params, "$envmapsaturation", {1, 1, 1, 0}).AsVector3D(), selfIllumMask);
            ps[4] = WithW(selfIllumTint.AsVector3D(), detailMode >= 0 ? params.getFloat("$detailblendfactor", 1) : 1);
            if (detailMode >= 0)
                ps[10] = GammaToLinear(GetColor(params, "$detailtint", {1, 1, 1, 0}));
            ps[11] = {params.getFloat("$selfillummaskscale", 1), 0, 0, 0};
            ps[12] = {tintFactor, 0, 0, 0}; // shader controls: tint by base alpha, no depth/fog alpha, no vertex alpha
            combo.vs = "vertexlit_and_unlit_generic_vs30";
            combo.ps = "vertexlit_and_unlit_generic_ps30";
            combo.vsStatic = StaticComboId(combo.vs, {{"CUBEMAP", envmap}, {"HALFLAMBERT", halfLambert && !unlit}, {"DOPIXELFOG", pixelFog}});
            combo.vsDynamic = unlit ? 0 : genericVsDynamicLight;
            combo.psStatic = StaticComboId(combo.ps, {
                {"DETAILTEXTURE", detailMode >= 0}, {"DETAIL_BLEND_MODE", uint32_t(std::max(detailMode, 0))}, {"CUBEMAP", envmap},
                {"DIFFUSELIGHTING", !unlit}, {"ENVMAPMASK", envmapMask && (envmap || selfIllumInEnvmapMask)},
                {"BASEALPHAENVMAPMASK", baseAlphaEnvmapMask && envmap}, {"SELFILLUM", selfIllum},
                {"SELFILLUM_ENVMAPMASK_ALPHA", selfIllumInEnvmapMask}, {"DOPIXELFOG", pixelFog}});
            return out;
        }

        // SFM phong draw (0x100380F0): bPhongHalfLambert is true unless $phongdisablehalflambert is set.
        const bool phongHalfLambert = params.getInt("$phongdisablehalflambert") == 0;
        const bool exponentTexture = params.has("$phongexponenttexture");
        params.getTexture(out->addTexture(7), "$phongexponenttexture", kWhite, false);
        const bool lightwarp = texture(2, "$lightwarptexture", kWhite, false);
        const bool phongWarp = texture(1, "$phongwarptexture", kWhite, false);
        const int detailMode = detail(13, 7);
        const bool envmap = loadEnvmap(8);
        const bool normalAlphaEnvmapMask = envmap && params.getInt("$normalmapalphaenvmapmask") != 0;
        const bool baseAlphaPhongMask = params.getInt("$basemapalphaphongmask") != 0;
        const bool baseLuminancePhongMask = params.getInt("$basemapluminancephongmask") != 0;
        // SFM reads the Phong mask from normal alpha by default. TF materials that disable it get opaque normal alpha when
        // nothing else reads that channel and GL can swizzle.
        bool opaqueNormalAlpha = false;
        if (params.getInt("$bumpmapalphaphongmask", 1) == 0 && !baseAlphaPhongMask && !baseLuminancePhongMask && params.has("$bumpmap"))
        {
            if (!normalAlphaEnvmapMask && out->base.swizzleAvailable())
                opaqueNormalAlpha = true;
            else
                out->ignored.push_back("$bumpmapalphaphongmask (SFM cannot separate Phong and envmap normal alpha, or GL lacks swizzle)");
        }
        auto &normal = out->addTexture(3);
        params.getTexture(normal, "$bumpmap", kFlatNormal, false, nullptr, opaqueNormalAlpha);
        // The SFM Phong pixel shader samples compression at negative weights and stretch at positive weights.
        for (const auto &[unit, key, fallback] : {
                 std::tuple{9, "$compress", &out->base}, std::tuple{10, "$stretch", &out->base},
                 std::tuple{11, "$bumpcompress", &normal}, std::tuple{12, "$bumpstretch", &normal}})
            if (params.has(key))
            {
                params.getTexture(out->addTexture(unit), key, unit < 11 ? kWhite : kFlatNormal, unit < 11,
                                  nullptr, unit >= 11 && opaqueNormalAlpha);
                combo.wrinkle = true;
            }
            else
                out->wrinkleFallbacks[unit - 9] = fallback;
        const bool selfIllumMask = selfIllum && texture(14, "$selfillummask", kWhite, false);
        if (selfIllum && !selfIllumMask)
            UploadSolidColor(out->addTexture(14), kBlack);
        const bool selfIllumFresnel = selfIllum && params.getInt("$selfillumfresnel") != 0;
        const bool rimLight = params.getInt("$rimlight") != 0;

        const float exponent = params.getFloat("$phongexponent");
        Vector4D fresnelBoost{0, 0.5f, 1, params.getFloat("$phongboost", 1)};
        if (!std::isfinite(exponent) || exponent < 0 || !std::isfinite(fresnelBoost.w))
            params.fail("invalid Phong exponent or boost");
        params.getVector("$phongfresnelranges", fresnelBoost);
        auto tint = GetColor(params, "$phongtint", {0, 0, 0, 4});
        if (rimLight)
            tint.w = std::max(params.getFloat("$rimlightexponent", 4), 1.f);
        const bool albedoTint = params.getInt("$phongalbedotint") != 0;
        if (tint.AsVector3D() == vec3_origin) // no constant tint: the exponent map's albedo tint, or white
            tint = albedoTint && exponentTexture ? Vector4D(-1, 0, 0, tint.w) : Vector4D(1, 1, 1, tint.w);

        ps[0] = WithW(selfIllumTint.AsVector3D(),
                          detailMode >= 0 ? params.getFloat("$detailblendfactor", 1) : params.getFloat("$phongalbedoboost", 1));
        if (envmap)
            ps[2] = WithW(GetColor(params, "$envmaptint", {1, 1, 1, 0}).AsVector3D(), normalAlphaEnvmapMask);
        if (selfIllumFresnel)
        {
            Vector4D minMaxExp{0, 1, 1, 0};
            params.getVector("$selfillumfresnelminmaxexp", minMaxExp);
            const float bias = minMaxExp.y != 0 ? minMaxExp.x / minMaxExp.y : 0;
            ps[3] = {1 - bias, bias, minMaxExp.z, minMaxExp.y};
        }
        ps[10] = {envmap ? params.getFloat("$envmapfresnel") : 0, float(baseLuminancePhongMask), exponent,
                  float(selfIllumMask)};
        if (rimLight)
            ps[13] = {float(exponentTexture && params.getInt("$rimmask") != 0), 0, 0, 0};
        // TOOL_MODE's SSAO strength in w; the renderer fills xyz with the camera (GetWorldSpaceCameraPosition).
        // SFM's Phong init defaults $ambientocclusion to 1 under -tools (0 in games), and SFM always runs -tools.
        ps[11] = {0, 0, 0, std::clamp(params.getFloat("$ambientocclusion", 1), 0.f, 1.f)};
        ps[14] = {1, 1, 1, rimLight ? params.getFloat("$rimlightboost", 1) : 1};
        ps[19] = fresnelBoost;
        ps[26] = tint;
        ps[27] = {float(baseAlphaPhongMask), 0, tintFactor, float(params.getInt("$invertphongmask") != 0)};
        combo.vs = "phong_vs30";
        combo.ps = "phong_ps30";
        combo.vsStatic = StaticComboId(combo.vs, {{"DOPIXELFOG", pixelFog}});
        combo.psStatic = StaticComboId(combo.ps, {
            {"CUBEMAP", envmap}, {"SELFILLUM", selfIllum}, {"SELFILLUMFRESNEL", selfIllumFresnel}, {"LIGHTWARPTEXTURE", lightwarp},
            {"PHONGWARPTEXTURE", phongWarp}, {"WRINKLEMAP", combo.wrinkle}, {"DETAIL_BLEND_MODE", uint32_t(std::max(detailMode, 0))},
            {"DETAILTEXTURE", detailMode >= 0},
            {"RIMLIGHT", rimLight}, {"PHONG_HALFLAMBERT", phongHalfLambert},
            {"TOOL_MODE", 1}}); // SFM draws in tool mode, whose combos add the SSAO buffer
        combo.psDynamic = phongPsLightStride * lightCount;
        return out;
    }

// Eyes_dx9 / EyeRefract_dx9 SM3 combos and EyeRefract's parameter constants (dynamic state 0x10018420 and its
// defaults) for `lightCount` dynamic lights.
struct EyeSetup
{
    ShaderCombo combo;
    Vector4D const0{0, 0, 0, 0};           // EyeRefract c0: $dilation, $glossiness, 0, $corneabumpstrength
    Vector4D ambientOcclColor{0, 0, 0, 0}; // EyeRefract c5: $ambientocclcolor, $ambientocclusion
    Vector4D const6{0, 0, 0, 0};           // EyeRefract c6: 1, $eyeballradius, 1, $parallaxstrength
    bool lightwarp = false;
};

inline EyeSetup BuildEyeSetup(auto &params, bool refract, unsigned lightCount)
{
    EyeSetup out;
    const bool halfLambert = params.getInt("$halflambert") != 0;
    auto &combo = out.combo;
    if (!refract)
    {
        combo.vs = "eyes_vs30";
        combo.ps = "eyes_ps30";
        combo.vsStatic = StaticComboId(combo.vs, {{"HALFLAMBERT", halfLambert}, {"DOPIXELFOG", 1}});
        combo.vsDynamic = eyesVsDynamicLight; // Keep vertex lighting active for the ambient cube even with no local lights.
        return out;
    }
    out.lightwarp = params.has("$lightwarptexture");
    out.const0 = {params.getFloat("$dilation", 0.5f), params.getFloat("$glossiness", 1), 0, params.getFloat("$corneabumpstrength", 1)};
    out.ambientOcclColor = {0.33f, 0.33f, 0.33f, std::clamp(params.getFloat("$ambientocclusion", 0), 0.f, 1.f)};
    params.getVector("$ambientocclcolor", out.ambientOcclColor);
    out.const6 = {1, params.getFloat("$eyeballradius", 0.5f), 1, params.getFloat("$parallaxstrength", 0.25f)};
    combo.vs = "eye_refract_vs30";
    combo.ps = "eye_refract_ps30";
    combo.vsStatic = StaticComboId(combo.vs, {{"HALFLAMBERT", halfLambert}, {"LIGHTWARPTEXTURE", out.lightwarp}, {"DOPIXELFOG", 1}});
    combo.vsDynamic = lightCount ? eyeRefractVsDynamicLight + eyeRefractVsLightStride * lightCount : 0;
    combo.psStatic = StaticComboId(combo.ps, {{"LIGHTWARPTEXTURE", out.lightwarp},
        {"SPHERETEXKILLCOMBO", params.getInt("$spheretexkillcombo") != 0}, {"RAYTRACESPHERE", params.getInt("$raytracesphere") != 0}});
    combo.psDynamic = eyeRefractPsLightStride * lightCount;
    return out;
}
} // namespace sfm
