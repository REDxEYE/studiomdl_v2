#include "model_panel.h"
#include "viewer_logic.h"
#include "viewport.h"

#include <format>
#include <random>

ModelPanelData::ModelPanelData(const MdlMesh &mesh)
    : summary(FormatModelInfo(mesh)), bodyParts(mesh.info.bodyParts), bodyModels(mesh.info.bodyModels),
      skinFamilies(mesh.info.skinFamilies), materials(mesh.textures.size()), attachments(mesh.info.attachments.size())
{
    for (auto &part : bodyModels)
        for (auto &model : part)
            if (model.empty())
                model = "blank";
}

ModelPanel::ModelPanel(ModelPanelView &view, std::function<void()> redraw)
    : m_view(view), m_redraw(std::move(redraw))
{
    m_view.AddChoice(ModelChoice::BodyPart, "Body part", [this](int part) { SelectPart(part); });
    m_view.AddChoice(ModelChoice::Submodel, "Submodel", [this](int model) {
        if (!m_settings || m_part < 0 || model < 0 || size_t(model) >= m_data.bodyModels[m_part].size())
            return;
        m_settings->bodygroups[m_part] = model;
        UpdateBodyInfo();
        m_redraw();
    });
    m_view.AddChoice(ModelChoice::Skin, "Skin", [this](int skin) {
        if (!m_settings || skin < 0 || skin >= m_data.skinFamilies)
            return;
        m_settings->skin = skin;
        m_redraw();
    });
    m_view.AddRoll("Roll bodygroups", [this] { Roll(); });
    Load({}, nullptr);
}

void ModelPanel::Load(ModelPanelData data, ViewportSettings *settings)
{
    m_data = std::move(data);
    m_settings = settings;
    m_view.SetSummary(settings ? std::string_view(m_data.summary) : "No Model.");
    m_view.SetChoice(ModelChoice::BodyPart, m_data.bodyParts, m_data.bodyParts.empty() ? -1 : 0);
    SelectPart(m_data.bodyParts.empty() ? -1 : 0);
    std::vector<std::string> skins;
    for (int i = 0; i < m_data.skinFamilies; ++i)
        skins.push_back(std::format("Skin {}", i + 1));
    m_view.SetChoice(ModelChoice::Skin, skins, settings && !skins.empty() ? settings->skin : -1);
    m_view.SetRollEnabled(settings && !settings->bodygroups.empty());
    UpdateBodyInfo();
}

void ModelPanel::SelectPart(int part)
{
    m_part = m_settings && part >= 0 && size_t(part) < m_data.bodyModels.size()
             && size_t(part) < m_settings->bodygroups.size() ? part : -1;
    if (m_part < 0) {
        m_view.SetChoice(ModelChoice::Submodel, {}, -1);
        return;
    }
    m_view.SetChoice(ModelChoice::Submodel, m_data.bodyModels[m_part], m_settings->bodygroups[m_part]);
}

void ModelPanel::UpdateBodyInfo()
{
    if (!m_settings) {
        m_view.SetBodyInfo({});
        return;
    }
    uint64_t body = 0, base = 1;
    for (size_t i = 0; i < m_data.bodyModels.size() && i < m_settings->bodygroups.size(); ++i) {
        body += m_settings->bodygroups[i] * base;
        base *= m_data.bodyModels[i].size();
    }
    m_view.SetBodyInfo(std::format("Materials: {}\nSkin Families: {}\nBodyparts: {}\nAttachments: {}\nBody index: {}",
                                  m_data.materials, m_data.skinFamilies, m_data.bodyParts.size(), m_data.attachments, body));
}

void ModelPanel::Roll()
{
    if (!m_settings)
        return;
    static thread_local std::mt19937 rng(std::random_device{}());
    for (size_t i = 0; i < m_data.bodyModels.size() && i < m_settings->bodygroups.size(); ++i)
        if (const auto count = m_data.bodyModels[i].size(); count > 1)
            m_settings->bodygroups[i] = std::uniform_int_distribution<int>(0, int(count) - 1)(rng);
    SelectPart(m_part);
    UpdateBodyInfo();
    m_redraw();
}
