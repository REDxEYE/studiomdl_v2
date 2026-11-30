#include "material_panel.h"
#include "qc_panel.h"
#include "tier1_v2/string_utils.hpp"
#include "viewer_logic.h"
#include "viewport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>

namespace {
const std::vector<std::string> Types{"Text", "Scalar", "Bool", "Vec2", "Vec3", "Color", "Transform"};
constexpr const char *TransformLabels[]{"Rotation:", "Scale X:", "Scale Y:", "Translate X:", "Translate Y:"};
constexpr float TransformMin[]{-180, -5, -5, -2, -2};
constexpr float TransformMax[]{180, 5, 5, 2, 2};

std::array<float *, 5> TransformParts(UvTransform &t)
{
    return {&t.rotate, &t.scale[0], &t.scale[1], &t.translate[0], &t.translate[1]};
}

float Normalize(float value, float min, float max)
{
    return std::isfinite(value) ? std::clamp((value - min) / (max - min), 0.f, 1.f) : 0.f;
}
}

struct MaterialPanel::State
{
    Services services;
    std::optional<MaterialEditor> editor;
    QcFormView::ListField materials, parameters;
    QcFormView::ChoiceField type;
    QcFormView::TextField filterField, valueField;
    QcFormView::Text status;
    QcFormView::CheckField boolField;
    QcFormView::ButtonField pick, add, remove, revert, sync, copy;
    QcFormView::SliderField scalar;
    std::array<QcFormView::NumberField, 3> components;
    std::array<QcFormView::SliderField, 5> transform;
    std::vector<std::string> keys;
    std::string key, filter, name;
    int material = -1;
    MaterialParamType newType = MaterialParamType::Scalar;
    float scalarMin = 0.f, scalarMax = 1.f;
    bool all = false;

    bool HasSource() const { return material >= 0 && !editor->Entries()[material].source.vmt.empty(); }
    bool HasKey() const { return HasSource() && !key.empty(); }
    std::vector<int> Targets() const { return editor ? editor->Targets(material, all) : std::vector<int>{}; }
    std::string Value() const { return editor->Value(material, key).value_or(std::string{}); }

    void Rows()
    {
        std::vector<std::string> rows;
        if (editor) {
            rows.reserve(editor->Count());
            for (int i = 0; i < editor->Count(); ++i)
                rows.push_back(editor->MaterialRowText(i));
        }
        materials.set(rows);
        materials.select(material);
        ParamRows();
    }

    void ParamRows()
    {
        std::vector<std::string> rows;
        keys.clear();
        if (material >= 0) {
            keys = editor->Keys(material);
            std::erase_if(keys, [this](const std::string &k) { return !editor->ParamRowMatches(material, k, filter); });
            rows.reserve(keys.size());
            for (const auto &k : keys)
                rows.push_back(editor->ParamRowText(material, k));
        }
        parameters.set(rows);
        const auto picked = std::ranges::find(keys, key);
        parameters.select(picked == keys.end() ? -1 : int(picked - keys.begin()));
    }

    void Status()
    {
        const auto unsaved = editor ? editor->UnsavedCount() : 0;
        sync.enable(unsaved != 0);
        sync.label(unsaved ? std::format("Sync to disk ({})", unsaved) : "Sync to disk");
        const auto targets = Targets();
        add.enable(!targets.empty());
        revert.enable(std::ranges::any_of(targets, [this](int i) { return !editor->Edits(i).empty(); }));
        copy.enable(HasSource());
        if (material < 0) {
            status({});
            return;
        }
        const auto &entry = editor->Entries()[material];
        std::string text = entry.sourceError.empty() ? entry.source.shader + "\n" + entry.source.vmt : entry.sourceError;
        if (!entry.buildError.empty())
            text += "\nNot applied: " + entry.buildError;
        if (const auto edits = editor->Edits(material).size())
            text += std::format("\n{} unsaved change(s) in this material", edits);
        status(text);
    }

    void Fields()
    {
        const bool any = HasKey();
        const auto kind = any ? editor->Type(material, key) : MaterialParamType::Text;
        const auto value = any ? Value() : std::string{};
        type.show(any);
        type.select(int(kind));
        valueField.show(any);
        valueField.set(value);
        remove.enable(any);
        boolField.show(any && kind == MaterialParamType::Bool);
        boolField.set(ParseVmtFloat(value).value_or(0) != 0);
        scalar.show(any && kind == MaterialParamType::Scalar);
        if (kind == MaterialParamType::Scalar) {
            const float parsed = ParseVmtFloat(value).value_or(0);
            const float number = std::isfinite(parsed) ? parsed : 0.f;
            const auto limit = std::numeric_limits<float>::max() / 4;
            const float endpoint = 2 * std::clamp(number, -limit, limit);
            scalarMin = std::min(0.f, endpoint);
            scalarMax = std::max(1.f, endpoint);
            scalar.set(Normalize(number, scalarMin, scalarMax));
        }
        const bool vector = kind == MaterialParamType::Vec2 || kind == MaterialParamType::Vec3 || kind == MaterialParamType::Color;
        const auto numbers = vector ? ParseVmtNumbers(value) : std::vector<float>{};
        const float step = vector && IsVmtByteVector(value) ? 1.f : 0.05f;
        for (size_t i = 0; i < components.size(); ++i) {
            components[i].show(vector && (i < 2 || kind != MaterialParamType::Vec2));
            if (vector)
                components[i].set(i < numbers.size() && std::isfinite(numbers[i]) ? numbers[i] : 0.f, step);
        }
        pick.enable(any && kind == MaterialParamType::Color);
        const bool matrix = kind == MaterialParamType::Transform;
        auto uv = matrix ? ParseUvTransform(value) : UvTransform{};
        const auto parts = TransformParts(uv);
        for (size_t i = 0; i < transform.size(); ++i) {
            transform[i].show(matrix);
            if (matrix)
                transform[i].set(Normalize(*parts[i], TransformMin[i], TransformMax[i]));
        }
    }

    void Refresh()
    {
        Rows();
        Status();
        Fields();
    }

    void SetValue(const std::string &value, bool syncFields)
    {
        if (!HasKey())
            return;
        editor->SetParam(Targets(), key, value);
        Rows();
        Status();
        if (syncFields)
            Fields();
        else
            valueField.set(value);
        services.redraw();
    }

    void AddParameter()
    {
        const auto first = name.find_first_not_of(" \t\r\n");
        const auto last = name.find_last_not_of(" \t\r\n");
        std::string added = first == std::string::npos ? std::string{} : name.substr(first, last - first + 1);
        if (!IsValidMaterialParamName(added)) {
            status("Parameter names start with $ (or %) and have no spaces, quotes or braces.");
            return;
        }
        if (!editor)
            return;
        vstd::make_lower_ascii(added);
        editor->SetType(added, newType);
        auto missing = Targets();
        std::erase_if(missing, [&](int i) { return editor->Value(i, added).has_value(); });
        if (!missing.empty())
            editor->SetParam(missing, added, std::string(DefaultMaterialParamValue(newType)));
        key = HasSource() ? std::move(added) : std::string{};
        filter.clear();
        filterField.set({});
        Refresh();
        services.redraw();
    }

    void PickColor()
    {
        if (!HasKey())
            return;
        const auto saved = editor->Snapshot();
        bool previewed = false;
        const bool accepted = services.pickColor(ParseVmtColor(Value()), [this, &previewed](RenderColor color) {
            previewed = true;
            SetValue(FormatVmtColor(color), true);
        });
        if (!accepted && previewed && editor->Restore(saved)) {
            Refresh();
            services.redraw();
        }
    }
};

MaterialPanel::MaterialPanel(QcFormView &view, Services services) : m_state(std::make_unique<State>())
{
    auto *s = m_state.get();
    s->services = std::move(services);
    view.AddLabel({0, 0, 2})("Materials:");
    view.AddLabel({0, 2, 2})("Material Parameters:");
    view.AddLabel({0, 4, 4})("Selected parameter");
    s->materials = view.AddList({1, 0, 2, 6}, [s](int row) {
        s->material = row;
        if (!s->HasKey() || !s->editor->Value(row, s->key))
            s->key.clear();
        s->Refresh();
    });
    s->filterField = view.AddText({1, 2, 2}, "Filter:", "", [s](std::string_view text) {
        s->filter = text;
        s->ParamRows();
        if (s->HasKey() && !s->editor->ParamRowMatches(s->material, s->key, s->filter)) {
            s->key.clear();
            s->Fields();
        }
    });
    s->parameters = view.AddList({2, 2, 2, 5}, [s](int row) {
        s->key = row >= 0 && size_t(row) < s->keys.size() ? s->keys[row] : std::string{};
        s->Fields();
    });
    s->type = view.AddChoice({1, 4, 3}, "Type:", [s](int row) {
        if (s->HasKey()) {
            s->editor->SetType(s->key, MaterialParamType(row));
            s->Fields();
        }
    });
    s->type.set(Types);
    s->remove = view.AddButton({1, 7}, "Remove", [s] {
        if (!s->HasKey())
            return;
        s->editor->SetParam(s->Targets(), s->key, std::nullopt);
        s->key.clear();
        s->Refresh();
        s->services.redraw();
    });
    s->valueField = view.AddText({2, 4, 4}, "Value:", "", [s](std::string_view text) { s->SetValue(std::string(text), true); });
    s->boolField = view.AddCheck({3, 4, 4}, "Enabled", [s](bool on) { s->SetValue(on ? "1" : "0", false); });
    s->scalar = view.AddSlider({4, 4, 4}, "Amount:", 1000, [s](float tick) {
        s->SetValue(FormatVmtNumber(std::lerp(s->scalarMin, s->scalarMax, tick)), false);
    });
    for (size_t i = 0; i < s->components.size(); ++i)
        s->components[i] = view.AddNumber({5, 4 + int(i)}, [s, i](float number) {
            if (!s->HasKey())
                return;
            const auto value = s->Value();
            auto parts = ParseVmtNumbers(value);
            parts.resize(s->editor->Type(s->material, s->key) == MaterialParamType::Vec2 ? 2 : 3);
            if (i < parts.size()) {
                parts[i] = number;
                s->SetValue(FormatVmtVector(parts, IsVmtByteVector(value)), false);
            }
        });
    s->pick = view.AddButton({5, 7}, "Pick color...", [s] { s->PickColor(); });
    for (size_t i = 0; i < s->transform.size(); ++i)
        s->transform[i] = view.AddSlider({6 + int(i), 4, 4}, TransformLabels[i], 100, [s, i](float tick) {
            if (!s->HasKey())
                return;
            auto uv = ParseUvTransform(s->Value());
            *TransformParts(uv)[i] = std::lerp(TransformMin[i], TransformMax[i], tick);
            s->SetValue(FormatUvTransform(uv), false);
        });
    view.AddText({7, 0, 2}, "Parameter name:", "", [s](std::string_view text) { s->name = text; });
    auto addType = view.AddChoice({7, 2}, "", [s](int i) { s->newType = MaterialParamType(i); });
    addType.set(Types);
    addType.select(int(s->newType));
    s->add = view.AddButton({7, 3}, "Add", [s] { s->AddParameter(); });
    view.AddCheck({8, 0, 4}, "Apply edits to all materials", [s](bool on) { s->all = on; s->Status(); });
    s->revert = view.AddButton({9, 0}, "Revert", [s] {
        s->editor->Revert(s->Targets());
        if (s->HasKey() && !s->editor->Value(s->material, s->key))
            s->key.clear();
        s->Refresh();
        s->services.redraw();
    });
    s->copy = view.AddButton({9, 1, 2}, "Copy to clipboard", [s] {
        try {
            if (s->HasSource())
                s->services.copy(s->editor->PatchedVmt(s->material));
        } catch (const std::exception &error) {
            s->status(error.what());
        }
    });
    s->sync = view.AddButton({9, 3}, "Sync to disk", [s] {
        const auto failures = s->editor->Sync();
        s->Refresh();
        s->services.redraw();
        if (!failures.empty()) {
            std::string text = "Some edits were not written:";
            for (const auto &failure : failures)
                text += "\n" + failure;
            s->services.error(text);
        }
    });
    s->status = view.AddLabel({11, 0, 8});
    s->Refresh();
}

MaterialPanel::~MaterialPanel() = default;

void MaterialPanel::Load(std::string_view path, const std::vector<std::string> &textures,
                         const std::vector<std::string> &paths, ViewportSettings &settings,
                         std::span<const MaterialBuildReport> reports)
{
    auto &s = *m_state;
    s.editor.emplace(settings.materialEdits, settings.materialRevision);
    s.editor->Load(path, textures, paths);
    for (const auto &report : reports)
        s.editor->ReportBuild(report.index, report.error, report.ignored);
    s.material = textures.empty() ? -1 : 0;
    s.key.clear();
    s.Refresh();
}

void MaterialPanel::Unload()
{
    auto &s = *m_state;
    if (s.editor)
        s.editor->Unload();
    s.editor.reset();
    s.material = -1;
    s.key.clear();
    s.Refresh();
}

void MaterialPanel::ReportBuild(int index, std::string_view error, const std::vector<std::string> &ignored)
{
    auto &s = *m_state;
    if (!s.editor || index < 0 || index >= s.editor->Count())
        return;
    s.editor->ReportBuild(index, error, ignored);
    s.materials.update(index, s.editor->MaterialRowText(index));
    if (index == s.material) {
        s.ParamRows();
        s.Status();
    }
}
