#pragma once

// Game-agnostic material system: finds and parses VMTs through the game filesystem and hands the parameters
// to a ShaderSet that builds the shader-specific Material.

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "game_filesystem.h"
#include "gl/render_gl.h"
#include "render_math.h"
#include "gl/shader_api.h"
#include "vmt_patch.h"
#include "material_blend.h"
#include "material_asset.h"

class KeyValues;
class MaterialProxies;
struct MaterialAnimatedTexture;


// VTF uploads shared by every material built with the cache: a material rebuilt after an edit, or another material
// naming the same file, reuses the GL texture instead of reading and uploading the file again. The cache only observes
// textures; each lives while a material holds it.
class TextureCache
{
public:
    struct Texture
    {
        std::shared_ptr<GlTexture> texture;
        uint32_t flags = 0; // VTF flags
        int frames = 1;     // animation frames
        std::string bytes;  // the file, kept only with frames > 1 so other frames upload on demand
    };
    // The VTF at `path` uploaded for `target`, sRGB or linear, alpha read as 1 when `opaqueAlpha` (needs
    // GlTexture::swizzleAvailable). Throws std::runtime_error with the path on failure.
    Texture load(std::string_view path, GlTexture::Target target, bool srgb, bool opaqueAlpha,
                 std::shared_ptr<const hlmv::TextureContent> content = {});

private:
    struct Entry
    {
        std::weak_ptr<GlTexture> texture;
        Texture info; // texture member unset
    };
    std::map<std::tuple<std::string, int, bool, bool, std::shared_ptr<const hlmv::TextureContent>>, Entry> m_entries;
};

// What the renderer needs of every material; shader sets derive their parameter blocks from it.
class Material
{
public:
    Material();
    virtual ~Material();
    const Shader *shader = nullptr; // null: draw the missing-material checker
    ShaderCombo combo;
    MaterialBlend blend = MaterialBlend::None; // blending also disables depth writes (CBaseShader::EnableAlphaBlending)
    bool alphaTest = false;
    float alphaTestReference = 0.7f; // CShaderShadowDX8::SetDefaultState's GEQUAL reference
    // CBaseShader::SetInitialShadowState flags, read for every shader
    bool noCull = false, decal = false, ignoreZ = false;
    // studiorender draws these meshes in its second, translucent pass (R_StudioRenderModel)
    bool translucent() const { return effectiveBlend() != MaterialBlend::None; }
    // `blend`, with a proxy-written $alpha < 1 turning None into Blend and Add into BlendAdd.
    MaterialBlend effectiveBlend() const;
    GlTexture base{GlTexture::Target2D};  // $basetexture, or the 1x1 default
    std::vector<std::string> ignored;     // VMT parameters the shader did not read, and "proxy:" entries
                                          // for proxies that are unsupported or skipped

    // VMT proxies (see material_proxies.h). The parent calls UpdateProxies once per frame before drawing; the
    // others are cheap reads that do no I/O; BindTexture uploads new frames lazily from bytes read at load time.
    void UpdateProxies(double seconds);
    // Binds `texture` (any texture a shader loaded through MaterialParams::getTexture, or `base`) to `unit`: its
    // current animation frame when a proxy or the VMT selects one through $frame/$detailframe/$bumpframe/..., else
    // the texture itself. BindBaseTexture() is BindTexture(base, 0).
    void BindTexture(GlTexture &texture, int unit);
    void BindBaseTexture();
    // The GL texture a slot shows: the shared VTF upload MaterialParams loaded for it, else the slot itself.
    GlTexture &Resolve(GlTexture &slot);
    // Value a proxy wrote to `key`, e.g. "$color2": scalars replicated, vectors xyz (w = 1 under size 4).
    std::optional<Vector4D> ProxyValue(const char *key) const;
    // A proxy-written matrix such as "$basetexturetransform" (row-major, UV translation in column 3).
    std::optional<VMatrix> ProxyTransform(const char *key) const;
    bool HasTimeVaryingProxies() const;

    std::unique_ptr<MaterialProxies> proxies; // null without a "Proxies" block
    std::vector<MaterialAnimatedTexture> animated; // only textures whose frame can differ from 0
    std::vector<std::pair<const GlTexture *, std::shared_ptr<GlTexture>>> shared; // slot -> TextureCache upload
};

// One VMT's parameters for ShaderSet::CreateMaterial. Every key a shader reads (or Accepts) counts as
// applied; the rest end up in Material::ignored so unsupported features are reported, not silently dropped.
class MaterialParams
{
public:
    MaterialParams(std::string vmtPath, KeyValues &kv, const GameFileSystem &files, TextureCache &textures,
                   const hlmv::TextureSnapshots &overrides);

    const std::string &path() const { return m_path; }
    std::string shaderName() const;
    bool isShader(const char *name) const;

    bool has(const char *key);
    int getInt(const char *key, int fallback = 0);
    float getFloat(const char *key, float fallback = 0);
    std::string getString(const char *key);
    // [r g b] in 0..1 or {r g b} in 0..255, like Source's material vector parser; leaves `value` when absent.
    void getVector(const char *key, Vector4D &value);
    // Loads texture `key`, or a 1x1 `fallback` when absent (Source binds its default textures). Returns the
    // file path, or "(default)"; `hasAlpha` receives ITexture::IsTranslucent; `opaqueAlpha` reads the alpha channel as 1.
    std::string getTexture(GlTexture &texture, const char *key, RenderColor fallback, bool srgb, bool *hasAlpha = nullptr,
                           bool opaqueAlpha = false);
    // Loads materials/<name>.vtf directly, e.g. what a $envmap name resolves to; returns the file path.
    std::string loadTexture(GlTexture &texture, std::string_view name, bool srgb, bool *hasAlpha = nullptr);
    void accept(std::initializer_list<const char *> keys); // parameters without a visible effect here
    std::vector<std::string> unread() const;
    KeyValues &keyValues() { return m_kv; }
    // Every VTF getTexture loaded while the VMT can animate textures (proxies or frame parameters).
    struct LoadedTexture
    {
        std::string key;
        GlTexture *texture; // the shader's slot
        TextureCache::Texture upload;
        std::string path;
        bool srgb;
    };
    const std::vector<LoadedTexture> &loadedTextures() const { return m_textures; }
    // The slots MaterialParams filled from the TextureCache, for Material::shared.
    const auto &sharedTextures() const { return m_shared; }

    [[noreturn]] void fail(std::string_view reason) const;

private:
    std::string m_path;
    KeyValues &m_kv;
    const GameFileSystem &m_files;
    TextureCache &m_cache;
    const hlmv::TextureSnapshots &m_overrides;
    std::vector<std::pair<const GlTexture *, std::shared_ptr<GlTexture>>> m_shared;
    TextureCache::Texture upload(GlTexture &slot, std::string_view name, bool srgb, bool opaqueAlpha, std::string &path);
    std::set<std::string> m_read;
    std::vector<LoadedTexture> m_textures;
};

// Finds `material` under the model's mounted game directories (MDL cdmaterials `searchPaths`, in order) and
// builds it with `shaders`, with the Materials tab's `edits` applied over the VMT's parameters and its textures from
// `textures`. An asset replaces the VMT and can supply its own textures. Throws std::runtime_error with the
// VMT or texture path on failure.
std::unique_ptr<Material> LoadMaterial(const ShaderSet &shaders, std::string_view modelPath, std::string_view material,
                                       const std::vector<std::string> &searchPaths, TextureCache &textures,
                                       const MaterialEdits &edits = {}, const hlmv::MaterialContent *asset = nullptr,
                                       const hlmv::TextureSnapshots &overrides = {});

// What the Materials tab lists for a model material: the VMT LoadMaterial reads and its root parameters after patch
// expansion and the fallback block, first occurrence of each name, in file order.
struct MaterialSource
{
    std::string vmt, shader;
    std::vector<std::pair<std::string, std::string>> params;
};
MaterialSource ReadMaterialSource(std::string_view modelPath, std::string_view material, const std::vector<std::string> &searchPaths,
                                  const hlmv::MaterialContent *asset = nullptr);
// Raw text, including unresolved Patch and fallback blocks. A missing VMT has empty text and a default save path.
std::pair<std::string, std::string> ReadMaterialAsset(std::string_view modelPath, std::string_view material,
                                                     const std::vector<std::string> &searchPaths);

// Writes `edits` into `vmt` with PatchVmtText, keeping its layout; with an inline `vmtText` the edited inline VMT
// replaces (or creates) the file. Throws std::runtime_error, leaving the file untouched, when the patched file would
// not read back with exactly the edited parameters or cannot be written.
void SaveMaterialEdits(std::string_view modelPath, std::string_view vmt, const MaterialEdits &edits, std::string_view vmtText = {});
