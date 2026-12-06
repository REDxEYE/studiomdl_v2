#include "filesystem.h"
#include "game_filesystem.h"
#include "interfaces/interfaces.h"
#include "material_system.h"
#include "tier1/keyvalues.h"
#include "tier1_v2/path_utils.hpp"

#include <filesystem>
#include <stdexcept>
#include <string>
#include <random>

namespace
{
namespace fs = std::filesystem;

void Check(bool ok, const char *message)
{
    if (!ok)
        throw std::runtime_error(message);
}

std::string Read(const std::string &text, const char *key, const char *block = nullptr)
{
    KeyValues kv("material");
    Check(kv.LoadFromBuffer("test.vmt", text.c_str()), "patched VMT does not parse");
    auto *scope = block ? kv.FindKey(block) : &kv;
    Check(scope != nullptr, "block missing");
    return std::string(scope->GetString(key, "<absent>"));
}

std::string Contents(const std::string &path) { return ReadAssetFile(path, 1024 * 1024); }

// A scratch directory removed with the test.
struct TempDir
{
    fs::path path = fs::temp_directory_path() / ("hlmv_vmt_patch_test_" + std::to_string(std::random_device{}()));
    TempDir() { fs::create_directories(path / "mod" / "materials"); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};
}

int main()
{
    const std::string vmt =
        "// keep me\r\n"
        "\"VertexLitGeneric\"\r\n"
        "{\r\n"
        "\t\"$basetexture\" \"models/a\" // base\r\n"
        "\t$phong 1\r\n"
        "\t\"$nocull\" \"1\"\r\n"
        "\t\">=DX90\"\r\n"
        "\t{\r\n"
        "\t\t\"$selfillum\" \"1\"\r\n"
        "\t}\r\n"
        "}\r\n";
    const auto out = PatchVmtText(vmt, {{"$phong", "0"}, {"$selfillum", "0"}, {"$color2", "[1 0.5 0]"}, {"$nocull", std::nullopt}});
    Check(out.starts_with("// keep me\r\n") && out.contains("// base"), "comments lost");
    Check(Read(out, "$phong") == "0" && Read(out, "$color2") == "[1 0.5 0]", "root edits not written");
    Check(Read(out, "$selfillum", ">=DX90") == "0", "fallback block value was not edited where it wins");
    Check(Read(out, "$nocull") == "<absent>" && !out.contains("$nocull"), "removed line kept");
    Check(!out.contains("\r\n\n") && out.contains("\t\"$color2\" \"[1 0.5 0]\"\r\n}"),
          "new parameter not indented with the file's line endings");

    const auto patch = PatchVmtText("patch\n{\n\tinclude \"materials/base.vmt\"\n}\n", {{"$alpha", "0.5"}});
    Check(std::stof(Read(patch, "$alpha", "insert")) == 0.5f && Read(patch, "include") == "materials/base.vmt",
          "patch edit did not go into a new insert block");

    bool rejected = false;
    try
    {
        PatchVmtText(vmt, {{"$basetexture", "a\"b"}});
    }
    catch (const std::runtime_error &)
    {
        rejected = true;
    }
    Check(rejected, "quote in value was written");

    // Sync: written through the material system's own reader, refused when the edit would not read back.
    const TempDir temp;
    const auto mod = vstd::paths::to_utf8(temp.path / "mod");
    const auto model = mod + "/models/test.mdl";
    const auto plain = mod + "/materials/plain.vmt";
    WriteAssetFile(plain, "\"VertexLitGeneric\"\n{\n\t// tint\n\t\"$basetexture\" \"a\"\n}\n");
    SaveMaterialEdits(model, plain, {{"$alpha", "0.25"}, {"$color2", "[1 0 0]"}});
    Check(Contents(plain) == "\"VertexLitGeneric\"\n{\n\t// tint\n\t\"$basetexture\" \"a\"\n\t\"$alpha\" \"0.25\"\n\t\"$color2\" \"[1 0 0]\"\n}\n",
          "sync did not write the edit in place");
    for (const auto &entry : fs::directory_iterator(temp.path / "mod" / "materials"))
        Check(entry.path().filename().string().find(".tmp") == std::string::npos, "atomic write left its temporary file");

    WriteAssetFile(mod + "/materials/base.vmt", "VertexLitGeneric\n{\n\t>=DX90\n\t{\n\t\t$alpha 1\n\t}\n}\n");
    const auto patched = mod + "/materials/patched.vmt";
    const std::string patchText = "patch\n{\n\tinclude materials/base.vmt\n}\n";
    WriteAssetFile(patched, patchText);
    rejected = false;
    try
    {
        SaveMaterialEdits(model, patched, {{"$alpha", "0.5"}});
    }
    catch (const std::runtime_error &)
    {
        rejected = true;
    }
    Check(rejected && Contents(patched) == patchText, "sync wrote an edit the base VMT's fallback block overrides");

    // A model of the mounted mod still finds its VMTs after something else reset the shared search paths (an
    // in-process compile does).
    Check(!GameFileSystem::ForModel(model).FindMaterial("plain.vmt").empty(), "mounted mod does not find its VMT");
    g_pFullFileSystem->RemoveAllSearchPaths();
    Check(!GameFileSystem::ForModel(model).FindMaterial("plain.vmt").empty(),
          "same mod was not remounted after its search paths were removed");
}
