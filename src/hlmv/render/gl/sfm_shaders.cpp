// SFM stdshader_dx9 port: VertexLitGeneric/UnlitGeneric (incl. $phong), Eyes and EyeRefract. Static combo
// layouts come from tools/sfm_shader_combos.py (sfm_shader_combos.inc) and hand-derived rows
// (sfm_shader_combos_manual.inc); combo selection and constant registers follow the SFM DLL's draw functions.
// SFM runs at dxlevel 95, so every shader takes its SM3 (vs30/ps30) branch.

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <vector>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "material_system.h"
#include "sfm_generic_material.h"
#include "texture_upload.h"

namespace
{
using namespace sfm;
// Teeth_DX9 (0x10049FF0): teeth_vs30 DYNAMIC_LIGHT weight 8 (COMPRESSED_VERTS 1, fog 2, SKINNING 4, STATIC_LIGHT 16,
// MORPHING 32); teeth_bump_ps30 NUM_LIGHTS weight 2 and AMBIENT_LIGHT weight 10 (fog 1, WRITE_DEPTH_TO_DESTALPHA 20).
constexpr uint32_t teethVsDynamicLight = 8;
constexpr uint32_t teethBumpPsAmbient = 10;


// What a VertexLitGeneric/UnlitGeneric/Phong material binds on every draw, in the registers the SFM shader reads.
struct GenericMaterial : Material
{
    std::vector<std::pair<int, std::unique_ptr<GlTexture>>> textures; // sampler unit, texture
    std::map<int, Vector4D> psConstants, vsConstants;                    // pc / vc register, value
    std::array<GlTexture *, 4> wrinkleFallbacks{};
    bool opacityFromBaseAlpha = false;
    // c1's inputs before GammaToLinear, so proxies can replace $color/$color2/$alpha per frame
    Vector4D color{1, 1, 1, 1}, color2{1, 1, 1, 1};
    float alpha = 1;
    bool hasDetail = false;

    GlTexture &addTexture(int unit, GlTexture::Target target = GlTexture::Target2D)
    {
        return *textures.emplace_back(unit, std::make_unique<GlTexture>(target)).second;
    }
};


// Eyes_dx9 0x1001AD10, EyeRefract_dx9 0x10018420
struct EyeMaterial : Material
{
    GlTexture iris{GlTexture::Target2D};
    GlTexture cornea{GlTexture::Target2D};      // EyeRefract sampler 0
    GlTexture ambientOccl{GlTexture::Target2D}; // EyeRefract sampler 3
    GlTexture lightwarp{GlTexture::Target2D};   // EyeRefract sampler 4, with $lightwarptexture
    GlTexture envmap{GlTexture::TargetCubeMap}; // EyeRefract sampler 2
    Vector4D const0{0, 0, 0, 0};                                // EyeRefract c0: $dilation, $glossiness, 0, $corneabumpstrength
    Vector4D ambientOcclColor{0, 0, 0, 0};                      // EyeRefract c5: $ambientocclcolor, $ambientocclusion
    Vector4D const6{0, 0, 0, 0};                                // EyeRefract c6: 1, $eyeballradius, 1, $parallaxstrength
};

// HLMV has no procedural eye glint here; the shaders bind these instead, and white without an SSAO buffer.
struct ConstantTextures
{
    GlTexture white{GlTexture::Target2D}, black{GlTexture::Target2D};

    void create()
    {
        if (!white.isCreated())
            UploadSolidColor(white, kWhite);
        if (!black.isCreated())
            UploadSolidColor(black, kBlack);
    }
};

enum class Inputs { Generic, Phong, Bump, Eye, Teeth, TeethBump };

// Vertex inputs and the constants every SFM program starts with: Source math constants, an identity
// view-projection for the probe quad, HLMV's default lights, and sampler units.
void InitStandard(ShaderProgram &state, Inputs inputs, bool lights)
{
    auto &program = state.gl;
    const bool phong = inputs == Inputs::Phong, eye = inputs == Inputs::Eye;
    const bool tangents = phong || inputs == Inputs::Bump; // same vertex layout: uv v2, normal v1, tangent v4
    const bool teeth = inputs == Inputs::Teeth || inputs == Inputs::TeethBump, teethBump = inputs == Inputs::TeethBump;
    state.position = program.attributeLocation("v0");
    state.uv = program.attributeLocation(tangents ? "v2" : eye ? "v1" : teeth ? "v2" : "v3");
    state.normal = eye ? -1 : program.attributeLocation("v1");
    state.tangent = tangents ? program.attributeLocation("v4") : teethBump ? program.attributeLocation("v3") : -1;
    state.color = inputs == Inputs::Generic ? program.attributeLocation("v2") : -1;
    state.wrinkle = program.attributeLocation("hlmvWrinkle");
    // Flex delta streams (POSITION1, NORMAL1): vertices arrive already flexed.
    state.delta = eye ? program.attributeLocation("v2") : teeth ? program.attributeLocation(teethBump ? "v4" : "v3") : -1;
    state.deltaNormal = teeth ? program.attributeLocation(teethBump ? "v5" : "v4") : -1;
    if (inputs == Inputs::Bump)
    {
        state.delta = program.attributeLocation("v5");
        state.deltaNormal = program.attributeLocation("v6");
    }
    if (state.position < 0 || state.uv < 0 || ((tangents || teethBump) && state.tangent < 0))
        throw std::runtime_error("Shader does not have the expected SFM vertex inputs");

    const int lightCount = program.uniformLocation("i0");
    state.lit = lightCount >= 0;
    state.specular = phong;
    std::array<Vector4D, 97> vc;
    vc.fill({0, 0, 0, 0});
    vc[0] = {0, 1, 2, 0.5f}; // Source math constants, including the D3D-to-GL Z fixup.
    if (lights || state.lit)
    {
        // HLMV defaults: six equal ambient faces and one white directional light at yaw 180°.
        std::fill_n(vc.begin() + 21, 6, Vector4D(0.3f, 0.3f, 0.3f, 1));
        // eye_refract_vs30 evaluates four light slots unconditionally: give the unused ones no colour.
        for (int light = 0; light < 4; ++light)
        {
            const int base = 27 + 5 * light;
            vc[base] = light ? Vector4D(0, 0, 0, 1) : Vector4D(1, 1, 1, 1); // RGB, directional flag.
            vc[base + 1] = {-1, 0, 0, 0}; // Direction of travel, spot flag.
            vc[base + 2] = {0, 0, 0, 1};  // Position (unused for directional lights).
            vc[base + 3] = {0, 1, 1, 1};  // Non-spot defaults.
            vc[base + 4] = {1, 0, 0, 0};  // Constant attenuation.
        }
        if (state.lit)
            program.setUniformValue(lightCount, 1);
        if (program.uniformLocation("b0") >= 0) // static control flow light switches: one light
            program.setUniformValue("b0", 1);
    }
    vc[2] = {0, 0, 2, 0}; // Camera.
    vc[8] = {1, 0, 0, 0};
    vc[9] = {0, 1, 0, 0};
    vc[10] = {0, 0, 0, 0.5f}; // Put the quad halfway through the D3D clip depth range.
    vc[11] = {0, 0, 0, 1};
    vc[48] = {1, 0, 0, 0}; // Identity base-texture transform.
    vc[49] = {0, 1, 0, 0};
    vc[52] = vc[48];
    vc[53] = vc[49];
    const Vector4D bones[] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    std::array<Vector4D, 31> pc;
    pc.fill({0, 0, 0, 0});
    pc[1] = {1, 1, 1, 1};  // White modulation, opaque alpha; Eyes: glint damping (ambient luminance above 0.01).
    pc[30] = {1, 1, 1, 1}; // LDR tone-mapping scales (x output, z envmap); fog is disabled by zero VS fog constants.
    program.setUniformValueArray("vc", vc.data(), state.lit ? int(vc.size()) : 67);
    program.setUniformValueArray("vcbones", bones, 3);
    program.setUniformValue("vcscreen", Vector4D(0, 0, 0, 0));
    program.setUniformValueArray("pc", pc.data(), pc.size());
    for (int unit = 0; unit < 16; ++unit) // units match register numbers; unused names resolve to no uniform
        program.setUniformValue(std::format("sampler{}", unit).c_str(), unit);
}

// The pixel shaders express directional lights as distant points.
Vector PackedPosition(const ViewerLight &light, const Vector &center)
{
    return light.directional ? center - light.vector * 10000 : light.vector;
}

void SetPixelLights(GlProgram &program, const FrameState &frame, const char *firstRegister)
{
    // The first three lights use pairs of RGB/XYZ registers. The fourth uses their six spare w lanes.
    std::array<Vector4D, 6> packed;
    packed.fill({0, 0, 0, 0});
    for (size_t i = 0; i < std::min<size_t>(frame.lights.size(), 3); ++i)
    {
        packed[2 * i] = WithW(frame.lights[i].color, 0);
        packed[2 * i + 1] = WithW(PackedPosition(frame.lights[i], frame.center), 0);
    }
    if (frame.lights.size() == 4)
    {
        const auto &color = frame.lights[3].color;
        const auto position = PackedPosition(frame.lights[3], frame.center);
        packed[0].w = color.x;
        packed[1].w = color.y;
        packed[2].w = color.z;
        packed[3].w = position.x;
        packed[4].w = position.y;
        packed[5].w = position.z;
    }
    program.setUniformValueArray(firstRegister, packed.data(), int(packed.size()));
}

void SetStandardFrame(ShaderProgram &state, const FrameState &frame)
{
    auto &program = state.gl;
    program.setUniformValue("vc[2]", WithW(frame.camera, 0));
    program.setUniformValue("i0", int(frame.lights.size()));
    const std::array<Vector4D, 6> cube{frame.ambient, frame.ambient, frame.ambient, frame.ambient, frame.ambient, frame.ambient};
    program.setUniformValueArray("vc[21]", cube.data(), 6);
    std::array<Vector4D, MaxViewerLights * 5> rows;
    constexpr const char *enabled[] = {"b0", "b1", "b2", "b3"};
    for (size_t i = 0; i < MaxViewerLights; ++i)
    {
        const bool active = i < frame.lights.size();
        const ViewerLight unused{{1, 0, 0}, {0, 0, 0}, 0, true};
        const auto &light = active ? frame.lights[i] : unused;
        auto *reg = rows.data() + 5 * i;
        reg[0] = WithW(light.color, float(light.directional));
        reg[1] = WithW(light.directional ? light.vector : Vector(0, 0, 0), 0);
        reg[2] = WithW(PackedPosition(light, frame.center), 1);
        reg[3] = {0, 1, 1, 1};
        reg[4] = {1, 0, light.directional ? 0.f : light.quadratic, 0};
        program.setUniformValue(enabled[i], int(active));
    }
    program.setUniformValueArray("vc[27]", rows.data(), int(rows.size()));
}

// Proxy outputs that replace static values (Material::UpdateProxies ran for this frame): $color/$color2/$alpha rebuild
// c1 (SetModulationPixelShaderDynamicState_LinearColorSpace) and $basetexturetransform replaces vc48/vc49
// (SetVertexShaderTextureTransform). Only for the generic/phong/bump vertex shaders, whose vc48 is that transform.
void ApplyProxies(GlProgram &program, GenericMaterial &material, int detailRegister)
{
    if (!material.proxies)
        return;
    auto color = material.color, color2 = material.color2;
    float alpha = material.alpha;
    bool modulated = false;
    for (const auto &[key, target] : {std::pair{"$color", &color}, std::pair{"$color2", &color2}})
        if (const auto value = material.ProxyValue(key))
        {
            *target = {value->x, value->y, value->z, 1};
            modulated = true;
        }
    if (const auto value = material.ProxyValue("$alpha"))
    {
        alpha = std::clamp(value->x, 0.f, 1.f);
        modulated = true;
    }
    if (modulated)
        program.setUniformValue("pc[1]", GammaToLinear(WithW((color * color2).AsVector3D(), alpha)));
    if (const auto transform = material.ProxyTransform("$basetexturetransform"))
    {
        program.setUniformValue("vc[48]", MatrixGetRowAsVector4D(*transform, 0));
        program.setUniformValue("vc[49]", MatrixGetRowAsVector4D(*transform, 1));
    }
    if (material.hasDetail)
        if (const auto factor = material.ProxyValue("$detailblendfactor"))
        {
            auto color = material.psConstants.at(detailRegister);
            color.w = factor->x;
            program.setUniformValue(detailRegister == 0 ? "pc[0]" : "pc[4]", color);
        }
}

void BindOcclusion(ConstantTextures &constants, const FrameState &frame, int unit)
{
    (frame.ambientOcclusion ? *frame.ambientOcclusion : constants.white).bind(unit);
}

void BindMaterial(GlProgram &program, GenericMaterial &material)
{
    material.BindBaseTexture();
    for (auto &[unit, texture] : material.textures)
        material.BindTexture(*texture, unit);
    for (const auto &[reg, value] : material.psConstants)
        program.setUniformValue(std::format("pc[{}]", reg).c_str(), value);
    for (const auto &[reg, value] : material.vsConstants)
        program.setUniformValue(std::format("vc[{}]", reg).c_str(), value);
}

class GenericShader : public Shader
{
public:
    void InitProgram(ShaderProgram &program, const ProgramContext &) const override
    {
        InitStandard(program, Inputs::Generic, false);
    }

    void SetFrame(ShaderProgram &program, const FrameState &frame) const override { SetStandardFrame(program, frame); }

    void SetDraw(ShaderProgram &program, Material &material, const FrameState &frame, const EyeState &) const override
    {
        auto &generic = static_cast<GenericMaterial &>(material);
        BindMaterial(program.gl, generic);
        ApplyProxies(program.gl, generic, 4);
        // The generic pixel shader uses c20.w to select texture alpha instead of 1 before modulation.
        program.gl.setUniformValue("pc[20]", WithW(frame.camera, generic.opacityFromBaseAlpha));
    }
};

// phong_ps30 TOOL_MODE: SFM's SSAO buffer at s15, sampled at gl_FragCoord * c32.xy + c32.zw, scaled by c11.w
// ($ambientocclusion) and multiplied into the colour as lerp(c46, 1, ao) with c46 zero.
class PhongShader : public Shader
{
public:
    explicit PhongShader(ConstantTextures &constants) : m_constants(constants) {}

    void InitProgram(ShaderProgram &program, const ProgramContext &context) const override
    {
        if (!context.textured || !context.hasTangents)
            throw std::runtime_error("Phong needs a textured MDL with VVD tangents");
        m_constants.create();
        InitStandard(program, Inputs::Phong, true);
    }

    void SetFrame(ShaderProgram &state, const FrameState &frame) const override
    {
        SetStandardFrame(state, frame);
        auto &program = state.gl;
        const std::array<Vector4D, 6> cube{frame.ambient, frame.ambient, frame.ambient, frame.ambient, frame.ambient, frame.ambient};
        program.setUniformValueArray("pc[4]", cube.data(), 6);
        program.setUniformValue("pc[32]", frame.screenSize);
        SetPixelLights(program, frame, "pc[20]");
    }

    void SetDraw(ShaderProgram &state, Material &base, const FrameState &frame, const EyeState &) const override
    {
        auto &material = static_cast<GenericMaterial &>(base);
        BindMaterial(state.gl, material);
        state.gl.setUniformValue("pc[11]", WithW(frame.camera, material.psConstants[11].w)); // BindMaterial zeroed xyz
        BindOcclusion(m_constants, frame, 15);
        if (material.combo.wrinkle)
            for (size_t i = 0; i < material.wrinkleFallbacks.size(); ++i)
                if (auto *texture = material.wrinkleFallbacks[i])
                    material.BindTexture(*texture, 9 + int(i));
        ApplyProxies(state.gl, material, 0);
        if (!frame.specular) // the probe's highlight check: Phong boost off
            state.gl.setUniformValue("pc[19]", WithW(material.psConstants[19].AsVector3D(), 0));
    }

private:
    ConstantTextures &m_constants;
};

// vertexlit_and_unlit_generic_bump_vs30/ps30: VertexLitGeneric with a $bumpmap or $lightwarptexture. The pixel shader
// lights per pixel: ambient cube c5..c10, one light as colour c13 and packed position c14, eye c20, fog c21 (off).
class BumpShader : public Shader
{
public:
    void InitProgram(ShaderProgram &program, const ProgramContext &context) const override
    {
        if (!context.textured || !context.hasTangents)
            throw std::runtime_error("Bumped VertexLitGeneric needs a textured MDL with VVD tangents");
        InitStandard(program, Inputs::Bump, true);
    }

    void SetFrame(ShaderProgram &state, const FrameState &frame) const override
    {
        SetStandardFrame(state, frame);
        auto &program = state.gl;
        const std::array<Vector4D, 6> cube{frame.ambient, frame.ambient, frame.ambient, frame.ambient, frame.ambient, frame.ambient};
        program.setUniformValueArray("pc[5]", cube.data(), 6);
        SetPixelLights(program, frame, "pc[13]");
    }

    void SetDraw(ShaderProgram &state, Material &base, const FrameState &frame, const EyeState &) const override
    {
        auto &material = static_cast<GenericMaterial &>(base);
        BindMaterial(state.gl, material);
        ApplyProxies(state.gl, material, 4);
        state.gl.setUniformValue("pc[20]", WithW(frame.camera, material.opacityFromBaseAlpha));
    }
};

// Eyes_dx9 / EyeRefract_dx9 dynamic state for one eyeball mesh (CStudioRender::SetEyeMaterialVars values).
void SetEyeVertexState(GlProgram &program, const EyeState &eye)
{
    program.setUniformValue("vc[48]", eye.origin);
    program.setUniformValue("vc[50]", eye.irisU);
    program.setUniformValue("vc[51]", eye.irisV);
}

class EyesShader : public Shader
{
public:
    explicit EyesShader(ConstantTextures &constants) : m_constants(constants) {}

    void InitProgram(ShaderProgram &program, const ProgramContext &) const override
    {
        m_constants.create();
        InitStandard(program, Inputs::Eye, false);
    }

    void SetFrame(ShaderProgram &state, const FrameState &frame) const override
    {
        SetStandardFrame(state, frame);
        state.gl.setUniformValue("pc[11]", WithW(frame.camera, 0));
    }

    void SetDraw(ShaderProgram &state, Material &base, const FrameState &, const EyeState &eye) const override
    {
        auto &material = static_cast<EyeMaterial &>(base);
        auto &program = state.gl;
        SetEyeVertexState(program, eye);
        material.BindBaseTexture();
        material.BindTexture(material.iris, 1);
        m_constants.black.bind(2); // shortcut: no procedural glint (studiorender's R_StudioEyeballGlint render target)
        program.setUniformValue("vc[49]", eye.up);
        program.setUniformValue("vc[52]", Vector4D(0, 0, 0, 0)); // $glintu/$glintv project onto the unused glint
        program.setUniformValue("vc[53]", Vector4D(0, 0, 0, 0));
        program.setUniformValue("pc[1]", Vector4D(1, 1, 1, 1)); // glint damping
    }

private:
    ConstantTextures &m_constants;
};

class EyeRefractShader : public Shader
{
public:
    explicit EyeRefractShader(ConstantTextures &constants) : m_constants(constants) {}

    void InitProgram(ShaderProgram &program, const ProgramContext &) const override
    {
        m_constants.create();
        InitStandard(program, Inputs::Eye, true);
    }

    void SetFrame(ShaderProgram &state, const FrameState &frame) const override
    {
        SetStandardFrame(state, frame);
        auto &program = state.gl;
        program.setUniformValue("pc[4]", WithW(frame.camera, 0)); // EyeRefract's camera register
        program.setUniformValue("pc[32]", frame.screenSize);
        SetPixelLights(program, frame, "pc[20]");
        // PI_SetPixelShaderAmbientLightCubeLuminance(10): mean Rec.601 luminance of the cube, saturated.
        const auto &a = frame.ambient;
        const float luminance = std::clamp(0.3f * a.x + 0.59f * a.y + 0.11f * a.z, 0.f, 1.f);
        program.setUniformValue("pc[10]", Vector4D(luminance, luminance, luminance, luminance));
    }

    void SetDraw(ShaderProgram &state, Material &base, const FrameState &frame, const EyeState &eye) const override
    {
        auto &material = static_cast<EyeMaterial &>(base);
        auto &program = state.gl;
        SetEyeVertexState(program, eye);
        material.BindTexture(material.cornea, 0);
        material.BindTexture(material.iris, 1);
        material.BindTexture(material.envmap, 2);
        material.BindTexture(material.ambientOccl, 3);
        if (auto &lightwarp = material.Resolve(material.lightwarp); lightwarp.isCreated())
            lightwarp.bind(4);
        else
            m_constants.white.bind(4);
        BindOcclusion(m_constants, frame, 8);
        program.setUniformValue("pc[0]", material.const0);
        program.setUniformValue("pc[1]", eye.origin);
        program.setUniformValue("pc[2]", eye.irisU);
        program.setUniformValue("pc[3]", eye.irisV);
        program.setUniformValue("pc[5]", material.ambientOcclColor);
        program.setUniformValue("pc[6]", material.const6);
    }

private:
    ConstantTextures &m_constants;
};

// Teeth_DX9 (0x10049FF0), SM3 branch: teeth_vs30/ps30, or teeth_bump_vs30/ps30 with $bumpmap (per-pixel lighting
// and specular). vc48 = $forward, $illumfactor from studiorender's mouth; ps c11 = camera, bump $phongexponent.
class TeethShader : public Shader
{
public:
    void InitProgram(ShaderProgram &program, const ProgramContext &context) const override
    {
        const bool bump = program.combo.vs == "teeth_bump_vs30";
        if (bump && !context.hasTangents)
            throw std::runtime_error("Bumped Teeth needs VVD tangents");
        InitStandard(program, bump ? Inputs::TeethBump : Inputs::Teeth, true);
    }

    void SetFrame(ShaderProgram &state, const FrameState &frame) const override
    {
        SetStandardFrame(state, frame);
        auto &program = state.gl;
        // The bumped pixel shader lights per pixel: ambient cube c4..c9, light c20/c21 (PI_SetPixelShader*).
        const std::array<Vector4D, 6> cube{frame.ambient, frame.ambient, frame.ambient, frame.ambient, frame.ambient, frame.ambient};
        program.setUniformValueArray("pc[4]", cube.data(), 6);
        SetPixelLights(program, frame, "pc[20]");
    }

    void SetDraw(ShaderProgram &state, Material &base, const FrameState &frame, const EyeState &) const override
    {
        auto &material = static_cast<GenericMaterial &>(base);
        auto &program = state.gl;
        BindMaterial(program, material);
        program.setUniformValue("vc[48]", frame.mouth.value_or(material.vsConstants[48]));
        program.setUniformValue("pc[11]", WithW(frame.camera, material.psConstants[11].w));
    }
};

class SfmShaderSet final : public ShaderSet
{
public:
    ShaderCombo LightCombo(const ShaderCombo &base, unsigned count) const override
    {
        auto combo = base;
        if (combo.ps == "phong_ps30")
            combo.psDynamic = phongPsLightStride * count;
        else if (combo.ps == "vertexlit_and_unlit_generic_bump_ps30")
            combo.psDynamic = bumpPsAmbient + 2 * count;
        else if (combo.ps == "eye_refract_ps30")
        {
            combo.vsDynamic = count ? eyeRefractVsDynamicLight + eyeRefractVsLightStride * count : 0;
            combo.psDynamic = eyeRefractPsLightStride * count;
        }
        else if (combo.ps == "teeth_bump_ps30")
            combo.psDynamic = teethBumpPsAmbient + 2 * count;
        // Generic, Eyes and non-bumped Teeth use i0 rather than a count combo.
        return combo;
    }

    std::unique_ptr<Material> CreateMaterial(MaterialParams &params) const override
    {
        if (params.isShader("Eyes") || params.isShader("EyeRefract"))
            return CreateEyeMaterial(params, params.isShader("EyeRefract"));
        if (params.isShader("Teeth"))
            return CreateTeethMaterial(params);
        const bool unlit = params.isShader("UnlitGeneric");
        if (!unlit && !params.isShader("VertexLitGeneric"))
            params.fail(std::format("unsupported material shader {}", params.shaderName()));
        return CreateGenericMaterial(params, unlit);
    }

    const Shader &FallbackShader() const override { return m_generic; }

private:
    // Teeth_DX9 (0x10049FF0) static/dynamic state; the shader's own params are $illumfactor, $forward, $bumpmap and
    // $phongexponent (studiorender overwrites the first two for models with a mouth).
    std::unique_ptr<Material> CreateTeethMaterial(MaterialParams &params) const
    {
        auto out = std::make_unique<GenericMaterial>();
        out->shader = &m_teeth;
        bool baseAlpha = false;
        params.getTexture(out->base, "$basetexture", kWhite, true, &baseAlpha);
        params.accept({"$model", "$surfaceprop", "$nodecal", "$clientshader"});
        const bool bump = params.has("$bumpmap");
        if (bump)
            params.getTexture(out->addTexture(1), "$bumpmap", kFlatNormal, false);
        Vector4D forward{1, 0, 0, 0};
        params.getVector("$forward", forward);
        out->vsConstants[48] = WithW(forward.AsVector3D(), params.getFloat("$illumfactor", 1));
        out->psConstants[11] = {0, 0, 0, bump ? params.getFloat("$phongexponent", 100) : 0};
        EvaluateBlend(params, *out, baseAlpha, std::clamp(params.getFloat("$alpha", 1), 0.f, 1.f));
        auto &combo = out->combo;
        combo.vs = bump ? "teeth_bump_vs30" : "teeth_vs30";
        combo.ps = bump ? "teeth_bump_ps30" : "teeth_ps30";
        combo.vsStatic = StaticComboId(combo.vs, {{"DOPIXELFOG", 1}});
        combo.vsDynamic = bump ? 0 : teethVsDynamicLight;
        combo.psDynamic = bump ? teethBumpPsAmbient + 2 : 0;
        return out;
    }

    std::unique_ptr<Material> CreateGenericMaterial(MaterialParams &params, bool unlit) const
    {
        auto out = BuildGenericMaterial<GenericMaterial>(params, unlit);
        if (out->combo.vs == "phong_vs30")
            out->shader = &m_phong;
        else if (out->combo.vs == "vertexlit_and_unlit_generic_bump_vs30")
            out->shader = &m_bump;
        else
            out->shader = &m_generic;
        return out;
    }

    // SM3 branches only; no intro, flashlight or world-normal pass.
    std::unique_ptr<Material> CreateEyeMaterial(MaterialParams &params, bool refract) const
    {
        auto out = std::make_unique<EyeMaterial>();
        out->shader = refract ? static_cast<const Shader *>(&m_eyeRefract) : &m_eyes;
        params.getTexture(out->base, "$basetexture", kWhite, true);
        params.getTexture(out->iris, "$iris", kWhite, true);
        params.accept({"$model", "$surfaceprop", "$nodecal"});
        auto setup = BuildEyeSetup(params, refract, 1);
        out->combo = std::move(setup.combo);
        if (!refract)
            return out;
        params.getTexture(out->cornea, "$corneatexture", kEmptyCornea, false);
        params.getTexture(out->ambientOccl, "$ambientoccltexture", kWhite, true);
        LoadEnvmap(params, out->envmap, true);
        if (setup.lightwarp)
            params.getTexture(out->lightwarp, "$lightwarptexture", kWhite, false);
        out->const0 = setup.const0;
        out->ambientOcclColor = setup.ambientOcclColor;
        out->const6 = setup.const6;
        return out;
    }

    mutable ConstantTextures m_constants;
    GenericShader m_generic;
    BumpShader m_bump;
    PhongShader m_phong{m_constants};
    EyesShader m_eyes{m_constants};
    EyeRefractShader m_eyeRefract{m_constants};
    TeethShader m_teeth;
};
} // namespace

std::unique_ptr<ShaderSet> CreateSfmShaderSet() { return std::make_unique<SfmShaderSet>(); }
