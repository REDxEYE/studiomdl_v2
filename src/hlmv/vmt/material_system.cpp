#include "material_system.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <stdexcept>
#include <map>
#include <mutex>
#include <print>
#include <sstream>

#include "material_proxies.h"
#include "texture_upload.h"
#include "tier0/dbg.h"
#include "tier1/keyvalues.h"
#include "tier1_v2/string_utils.hpp"
#include "vmt_patch.h"
#include "tier1_v2/path_utils.hpp"

#include <filesystem>

MaterialParams::MaterialParams(std::string vmtPath, KeyValues &kv, const GameFileSystem &files, TextureCache &textures,
                               const hlmv::TextureSnapshots &overrides)
    : m_path(std::move(vmtPath)), m_kv(kv), m_files(files), m_cache(textures), m_overrides(overrides)
{
}

std::string MaterialParams::shaderName() const { return std::string(m_kv.GetName()); }

bool MaterialParams::isShader(const char *name) const { return vstd::iequals(m_kv.GetName(), name); }

void MaterialParams::fail(std::string_view reason) const { ThrowAssetError(m_path, reason); }

bool MaterialParams::has(const char *key) { return !getString(key).empty(); }

int MaterialParams::getInt(const char *key, int fallback)
{
    m_read.insert(LowerAscii(key));
    return m_kv.GetInt(key, fallback);
}

float MaterialParams::getFloat(const char *key, float fallback)
{
    m_read.insert(LowerAscii(key));
    return m_kv.GetFloat(key, fallback);
}

std::string MaterialParams::getString(const char *key)
{
    m_read.insert(LowerAscii(key));
    return std::string(m_kv.GetString(key));
}

void MaterialParams::getVector(const char *key, Vector4D &value)
{
    const auto text = getString(key);
    if (text.empty())
        return;
    const bool bytes = text.front() == '{';
    if (text.size() < 2 || (text.front() != '[' && !bytes) || text.back() != (bytes ? '}' : ']'))
        fail(std::format("expected [r g b] or {{r g b}} for {}", key));
    std::istringstream input(text.substr(1, text.size() - 2));
    float x, y, z;
    if (!(input >> x >> y >> z) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        fail(std::format("invalid {}", key));
    const float scale = bytes ? 1.f / 255.f : 1.f;
    value = {x * scale, y * scale, z * scale, value.w};
}

std::string MaterialParams::getTexture(GlTexture &texture, const char *key, RenderColor fallback, bool srgb, bool *hasAlpha,
                                       bool opaqueAlpha)
{
    auto name = getString(key);
    if (name.empty())
    {
        UploadSolidColor(texture, fallback, srgb);
        if (hasAlpha)
            *hasAlpha = fallback.alpha() != 255;
        return "(default)";
    }
    if (vstd::iequals(vstd::substr_right(name, 4), ".vtf"))
        name.resize(name.size() - 4);
    std::string path;
    auto loaded = upload(texture, name, srgb, opaqueAlpha, path);
    if (hasAlpha)
        *hasAlpha = VtfHasAlpha(loaded.flags);
    if (m_kv.FindKey("Proxies") || m_kv.FindKey("$frame") || m_kv.FindKey("$detailframe") ||
        m_kv.FindKey("$bumpframe") || m_kv.FindKey("$envmapmaskframe"))
        m_textures.push_back({LowerAscii(key), &texture, std::move(loaded), path, srgb});
    return path;
}

std::string MaterialParams::loadTexture(GlTexture &texture, std::string_view name, bool srgb, bool *hasAlpha)
{
    std::string path;
    const auto loaded = upload(texture, name, srgb, false, path);
    if (hasAlpha)
        *hasAlpha = VtfHasAlpha(loaded.flags);
    return path;
}

TextureCache::Texture MaterialParams::upload(GlTexture &slot, std::string_view name, bool srgb, bool opaqueAlpha, std::string &path)
{
    const auto found = m_overrides.find(name);
    auto asset = found == m_overrides.end() ? nullptr : found->second;
    using Kind = hlmv::TextureContent::Kind;
    if (asset && asset->kind == Kind::File)
        path = asset->source;
    else if (asset && (asset->kind == Kind::Vtf || asset->kind == Kind::Pixels))
        path = name;
    else
        path = m_files.FindMaterial(std::string(asset ? std::string_view(asset->source) : name) + ".vtf");
    if (path.empty())
        fail(std::format("could not find {}.vtf", asset ? std::string_view(asset->source) : name));
    if (asset && asset->kind == Kind::Pixels)
        srgb = asset->srgb;
    auto loaded = m_cache.load(path, slot.target(), srgb, opaqueAlpha, asset);
    if (asset && asset->gameSize)
        asset->gameSize->store((std::uint32_t(loaded.texture->width()) << 16) | std::uint32_t(loaded.texture->height()));
    m_shared.emplace_back(&slot, loaded.texture);
    return loaded;
}

TextureCache::Texture TextureCache::load(std::string_view path, GlTexture::Target target, bool srgb, bool opaqueAlpha,
                                          std::shared_ptr<const hlmv::TextureContent> content)
{
    std::erase_if(m_entries, [](const auto &entry) { return entry.second.texture.expired(); });
    const bool memory = content && (content->kind == hlmv::TextureContent::Kind::Vtf ||
                                    content->kind == hlmv::TextureContent::Kind::Pixels);
    const auto key = std::tuple{memory ? std::string{} : std::string(path), int(target), srgb, opaqueAlpha, content};
    if (const auto it = m_entries.find(key); it != m_entries.end())
    {
        auto out = it->second.info;
        out.texture = it->second.texture.lock();
        return out;
    }
    Texture out;
    const auto fileSnapshot = content && content->kind == hlmv::TextureContent::Kind::File ? content->fileBytes() :
                              content ? content->bytes : nullptr;
    std::string file;
    const auto &bytes = fileSnapshot ? *fileSnapshot : (file = ReadAssetFile(path, 128 * 1024 * 1024));
    out.texture = std::make_shared<GlTexture>(target);
    out.flags = UploadVtf(*out.texture, path, bytes, srgb);
    out.frames = std::max(1, VtfFrameCount(bytes));
    if (out.frames > 1)
        out.bytes = file.empty() ? bytes : std::move(file);
    if (opaqueAlpha)
        out.texture->setOpaqueAlpha();
    auto &entry = m_entries[key];
    entry.texture = out.texture;
    entry.info = out;
    entry.info.texture.reset();
    return out;
}

void MaterialParams::accept(std::initializer_list<const char *> keys)
{
    for (const auto *key : keys)
        m_read.insert(LowerAscii(key));
}

std::vector<std::string> MaterialParams::unread() const
{
    std::vector<std::string> names;
    for (auto *key = m_kv.GetFirstValue(); key; key = key->GetNextValue())
        if (auto name = LowerAscii(key->GetName()); name.starts_with('$') && !m_read.contains(name))
            names.push_back(std::move(name));
    return names;
}

// A texture animated through a frame variable, its other frames uploaded on first use from the bytes read at load.
struct MaterialAnimatedTexture
{
    GlTexture *target;
    std::string frameVar;
    std::string path;
    std::string bytes;
    bool srgb, failed = false;
    std::vector<std::unique_ptr<GlTexture>> frames; // [0] unused: the target itself is frame 0
};

Material::Material() = default;
Material::~Material() = default;

MaterialBlend Material::effectiveBlend() const
{
    const auto alpha = proxies ? proxies->alpha() : std::nullopt;
    if (!alpha || *alpha >= 1)
        return blend;
    return blend == MaterialBlend::None ? MaterialBlend::Blend : blend == MaterialBlend::Add ? MaterialBlend::BlendAdd : blend;
}

void Material::UpdateProxies(double seconds)
{
    if (proxies)
        proxies->update(seconds);
}

bool Material::HasTimeVaryingProxies() const { return proxies && proxies->timeVarying(); }
std::optional<Vector4D> Material::ProxyValue(const char *key) const { return proxies ? proxies->value(key) : std::nullopt; }
std::optional<VMatrix> Material::ProxyTransform(const char *key) const { return proxies ? proxies->transform(key) : std::nullopt; }

void Material::BindBaseTexture() { BindTexture(base, 0); }

GlTexture &Material::Resolve(GlTexture &slot)
{
    for (const auto &[from, texture] : shared)
        if (from == &slot)
            return *texture;
    return slot;
}

void Material::BindTexture(GlTexture &texture, int unit)
{
    for (auto &animation : animated)
    {
        if (animation.target != &texture || animation.failed)
            continue;
        const int count = int(animation.frames.size());
        const int frame = ((proxies->intValue(animation.frameVar.c_str()) % count) + count) % count;
        if (!frame)
            break;
        auto &shown = animation.frames[frame];
        if (!shown)
            try
            {
                auto &shared = Resolve(texture);
                auto fresh = std::make_unique<GlTexture>(shared.target());
                UploadVtf(*fresh, animation.path, animation.bytes, animation.srgb, frame);
                if (GlTexture::swizzleAvailable() && shared.opaqueAlpha())
                    fresh->setOpaqueAlpha();
                shown = std::move(fresh);
            }
            catch (const std::exception &error)
            {
                animation.failed = true; // keep showing frame 0
                std::println(stderr, "{} could not upload frame {}: {}", animation.path, frame, error.what());
                break;
            }
        return shown->bind(unit);
    }
    Resolve(texture).bind(unit);
}

namespace
{
// The SDK's mounted search paths are shared by all viewer threads.
std::mutex materialFilesystemMutex;
// CMaterial's fallback blocks (cmaterial.cpp FindBuiltinFallbackBlock, then the shader's _DX9 fallback): the first
// matching sub-block, named "<condition>" or "<shader>_<condition>", overrides the root parameters.
// shortcut: fixed SFM hardware (dxlevel 95, no gpu_level/hdr/srgb blocks); make it per-game config with other games.
void ApplyFallbackBlock(KeyValues &kv)
{
    const std::string shader(kv.GetName());
    KeyValues *block = nullptr;
    for (const std::string condition : kVmtFallbackConditions)
        if ((block = kv.FindKey(condition)) || (block = kv.FindKey(shader + '_' + condition)))
            break;
    if (!block)
        return;
    for (auto *value = block->GetFirstValue(); value; value = value->GetNextValue())
        kv.SetString(value->GetName(), value->GetString());
}

void LoadVmtText(KeyValues &kv, std::string_view path, const std::string &text)
{
    if (!kv.LoadFromBuffer(std::string(path).c_str(), text.c_str()))
        ThrowAssetError(path, "invalid VMT");
}

void LoadVmt(KeyValues &kv, std::string_view path) { LoadVmtText(kv, path, ReadAssetFile(path, 1024 * 1024)); }

// cmaterial.cpp InsertKeyValues: src's values into dst (only keys dst already has when `existing`); "replace" also
// recurses into sub-blocks both sides have.
void InsertKeyValues(KeyValues &dst, KeyValues &src, bool existing)
{
    for (auto *value = src.GetFirstValue(); value; value = value->GetNextValue())
        if (!existing || dst.FindKey(value->GetName()))
            dst.SetString(value->GetName(), value->GetString());
    if (existing)
        for (auto *block = dst.GetFirstTrueSubKey(); block; block = block->GetNextTrueSubKey())
            if (auto *from = src.FindKey(block->GetName()); from && from->GetDataType() == KeyValues::TYPE_NONE)
                InsertKeyValues(*block, *from, true);
}

// cmaterial.cpp ExpandPatchFile: a "patch" VMT includes another VMT (at most 10 deep); every patch's insert/replace
// values accumulate (included files overwrite keys, as MergeKeyValues does) and apply to the final VMT.
void ExpandPatch(KeyValues &kv, const GameFileSystem &files, const std::string &vmt)
{
    KeyValues insert("insert"), replace("replace");
    auto path = vmt;
    for (int depth = 0; vstd::iequals(kv.GetName(), "patch"); ++depth)
    {
        if (depth == 10)
            ThrowAssetError(vmt, "patch includes nest deeper than 10");
        for (auto [section, into] : {std::pair{"insert", &insert}, std::pair{"replace", &replace}})
            if (auto *from = kv.FindKey(section))
                for (auto *value = from->GetFirstValue(); value; value = value->GetNextValue())
                    into->SetString(value->GetName(), value->GetString());
        const std::string include(kv.GetString("include"));
        if (include.empty())
            ThrowAssetError(path, "patch VMT without include");
        auto next = files.Find(include);
        if (next.empty())
            ThrowAssetError(path, std::format("could not find patch include {}", include));
        path = std::move(next);
        kv.Clear();
        LoadVmt(kv, path);
    }
    InsertKeyValues(kv, insert, false);
    InsertKeyValues(kv, replace, true);
}

std::string FindVmt(const GameFileSystem &files, std::string_view modelPath, std::string_view material,
                    const std::vector<std::string> &searchPaths)
{
    for (const auto &path : searchPaths)
        if (auto vmt = files.FindMaterial((path.empty() ? std::string(material) : path + '/' + std::string(material)) + ".vmt"); !vmt.empty())
            return vmt;
    std::string dirs;
    for (const auto &dir : files.dirs())
        dirs.append(dirs.empty() ? "" : ", ").append(dir);
    ThrowAssetError(modelPath, std::format("could not find loose VMT for {} in {}", material, dirs));
}

// The VMT a material reads and its text. An inline `vmtText` replaces the file: at the material's file when one exists,
// else where its first search path puts it in the model's mod (so saving creates the VMT an MDL would load).
std::pair<std::string, std::string> MaterialFile(const GameFileSystem &files, std::string_view modelPath, std::string_view material,
                                                 const std::vector<std::string> &searchPaths, std::string_view vmtText)
{
    if (vmtText.empty())
    {
        auto vmt = FindVmt(files, modelPath, material, searchPaths);
        auto text = ReadAssetFile(vmt, 1024 * 1024);
        return {std::move(vmt), std::move(text)};
    }
    try
    {
        return {FindVmt(files, modelPath, material, searchPaths), std::string(vmtText)};
    }
    catch (const std::runtime_error &)
    {
    }
    auto mod = vstd::paths::to_fs(modelPath).parent_path();
    while (mod.has_relative_path() && !vstd::iequals(vstd::paths::to_utf8(mod.filename()), "models"))
        mod = mod.parent_path();
    const auto dir = searchPaths.empty() ? std::string() : searchPaths.front();
    const auto path = mod.parent_path() / "materials" / vstd::paths::to_fs(dir) / vstd::paths::to_fs(std::string(material) + ".vmt");
    return {vstd::paths::to_utf8(path.lexically_normal()), std::string(vmtText)};
}

// The parameters the shader sees: `text` (the VMT at `vmt`) after patch includes and the fallback block.
void ReadVmt(KeyValues &kv, const GameFileSystem &files, const std::string &vmt, const std::string &text)
{
    LoadVmtText(kv, vmt, text);
    ExpandPatch(kv, files, vmt);
    ApplyFallbackBlock(kv);
}

// KeyValues stores numeric values as numbers and prints them back as "%d"/"%f": compare and show numbers in one form.
std::string NormalizedValue(std::string_view value)
{
    float f;
    return ParseVmtFloat(value, f) ? std::format("{:.7g}", double(f)) : std::string(value);
}

// Root values by lower-case name; duplicates read as the first, like KeyValues::GetString.
std::map<std::string, std::string> RootValues(KeyValues &kv)
{
    std::map<std::string, std::string> values;
    for (auto *value = kv.GetFirstValue(); value; value = value->GetNextValue())
        values.try_emplace(LowerAscii(value->GetName()), NormalizedValue(value->GetString()));
    return values;
}
} // namespace

MaterialSource ReadMaterialSource(std::string_view modelPath, std::string_view material, const std::vector<std::string> &searchPaths,
                                  const hlmv::MaterialContent *asset)
{
    const std::lock_guard lock(materialFilesystemMutex);
    const auto files = modelPath.empty() ? GameFileSystem() : GameFileSystem::ForModel(modelPath);
    MaterialSource source;
    auto [vmt, text] = asset ? std::pair{asset->path, asset->vmt} : MaterialFile(files, modelPath, material, searchPaths, {});
    source.vmt = std::move(vmt);
    KeyValues kv("material");
    ReadVmt(kv, files, source.vmt, text);
    source.shader = std::string(kv.GetName());
    std::set<std::string> seen;
    for (auto *value = kv.GetFirstValue(); value; value = value->GetNextValue())
        if (seen.insert(LowerAscii(value->GetName())).second)
            source.params.emplace_back(std::string(value->GetName()), NormalizedValue(value->GetString()));
    return source;
}

std::pair<std::string, std::string> ReadMaterialAsset(std::string_view modelPath, std::string_view material,
                                                     const std::vector<std::string> &searchPaths)
{
    if (modelPath.empty())
        return {};
    const std::lock_guard lock(materialFilesystemMutex);
    const auto files = GameFileSystem::ForModel(modelPath);
    const auto path = MaterialFile(files, modelPath, material, searchPaths, "unused").first;
    try
    {
        return {path, ReadAssetFile(path, 1024 * 1024)};
    }
    catch (const std::runtime_error &)
    {
        return {path, {}};
    }
}

void SaveMaterialEdits(std::string_view modelPath, std::string_view vmtView, const MaterialEdits &edits, std::string_view vmtText)
{
    const std::lock_guard lock(materialFilesystemMutex);
    const std::string vmt(vmtView);
    const auto files = GameFileSystem::ForModel(modelPath);
    const auto text = vmtText.empty() ? ReadAssetFile(vmt, 1024 * 1024) : std::string(vmtText);
    KeyValues before("material");
    ReadVmt(before, files, vmt, text);
    auto expected = RootValues(before);
    for (const auto &[key, value] : edits)
        if (!value)
            expected.erase(key);
        else
            expected[key] = NormalizedValue(*value);
    std::string patched;
    try
    {
        patched = PatchVmtText(text, edits);
    }
    catch (const std::runtime_error &error)
    {
        ThrowAssetError(vmt, error.what());
    }
    // Refuse to write a file that would not read back as edited (e.g. a value an included VMT or fallback block wins).
    KeyValues after("material");
    ReadVmt(after, files, vmt, patched);
    const auto actual = RootValues(after);
    if (actual != expected || after.GetName() != before.GetName())
    {
        for (const auto &[key, value] : edits)
            if (const auto it = actual.find(key); !value ? it != actual.end() : it == actual.end() || it->second != NormalizedValue(*value))
                ThrowAssetError(vmt, std::format("{} is set elsewhere (an included VMT or a fallback block); edit it there", key));
        ThrowAssetError(vmt, "edits would change other parameters; not written");
    }
    if (!vmtText.empty())
    {
        std::error_code error;
        std::filesystem::create_directories(vstd::paths::to_fs(vmt).parent_path(), error);
    }
    WriteAssetFile(vmt, patched);
}

std::unique_ptr<Material> LoadMaterial(const ShaderSet &shaders, std::string_view modelPath, std::string_view material,
                                       const std::vector<std::string> &searchPaths, TextureCache &textures, const MaterialEdits &edits,
                                       const hlmv::MaterialContent *asset, const hlmv::TextureSnapshots &overrides)
{
    const std::lock_guard lock(materialFilesystemMutex);
    const auto files = modelPath.empty() ? GameFileSystem() : GameFileSystem::ForModel(modelPath);
    const auto [vmt, text] = asset ? std::pair{asset->path.empty() ? std::string(material) : asset->path, asset->vmt} :
        MaterialFile(files, modelPath, material, searchPaths, {});
    KeyValues kv("material");
    ReadVmt(kv, files, vmt, text);
    for (const auto &[key, value] : edits)
    {
        if (value)
            kv.SetString(key, *value);
        else
            while (auto *entry = kv.FindKey(key))
            {
                kv.RemoveSubKey(entry);
                delete entry;
            }
    }

    MaterialParams params(vmt, kv, files, textures, overrides);
    auto out = shaders.CreateMaterial(params);
    out->shared = params.sharedTextures();
    // Frame variable each texture key is animated through.
    static const std::pair<const char *, const char *> frameVars[] = {
        {"$basetexture", "$frame"}, {"$basetexture2", "$frame2"}, {"$detail", "$detailframe"}, {"$bumpmap", "$bumpframe"},
        {"$envmapmask", "$envmapmaskframe"}};
    const auto frameVarOf = [&](const std::string &key) -> const char * {
        for (const auto &[texture, frame] : frameVars)
            if (key == texture)
                return frame;
        return nullptr;
    };
    if (kv.FindKey("Proxies") || !params.loadedTextures().empty())
    {
        auto proxies = std::make_unique<MaterialProxies>(kv, [&](const std::string &var) {
            for (const auto &texture : params.loadedTextures())
                if (texture.key == var && frameVarOf(var))
                    return texture.upload.frames;
            return 0;
        });
        for (const auto &texture : params.loadedTextures())
            if (const char *frameVar = frameVarOf(texture.key);
                frameVar && (proxies->writes(frameVar) || proxies->intValue(frameVar) != 0))
            {
                if (const int count = texture.upload.frames; count > 1)
                {
                    params.accept({frameVar});
                    out->animated.push_back({texture.texture, frameVar, texture.path, texture.upload.bytes, texture.srgb, false, {}});
                    out->animated.back().frames.resize(count);
                }
            }
        if (proxies->declared() || !out->animated.empty())
        {
            const auto &unsupported = proxies->unsupported();
            out->ignored.insert(out->ignored.end(), unsupported.begin(), unsupported.end());
            out->proxies = std::move(proxies);
            out->UpdateProxies(0);
        }
    }
    // CBaseShader::SetInitialShadowState, for every shader
    out->noCull = params.getInt("$nocull") != 0;
    out->decal = params.getInt("$decal") != 0;
    out->ignoreZ = params.getInt("$ignorez") != 0;
    const auto unread = params.unread();
    out->ignored.insert(out->ignored.end(), unread.begin(), unread.end());
    return out;
}
