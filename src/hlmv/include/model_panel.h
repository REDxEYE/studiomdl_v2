#pragma once

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct MdlMesh;
struct ViewportSettings;

enum class ModelChoice { BodyPart, Submodel, Skin };

struct ModelPanelData
{
    explicit ModelPanelData(const MdlMesh &mesh);
    ModelPanelData() = default;

    std::string summary;
    std::vector<std::string> bodyParts;
    std::vector<std::vector<std::string>> bodyModels;
    int skinFamilies = 0;
    size_t materials = 0, attachments = 0;
};

class ModelPanelView
{
public:
    virtual ~ModelPanelView() = default;
    virtual void AddChoice(ModelChoice id, const char *text, std::function<void(int)> changed) = 0;
    virtual void SetChoice(ModelChoice id, std::span<const std::string> names, int selection) = 0;
    virtual void AddRoll(const char *text, std::function<void()> clicked) = 0;
    virtual void SetRollEnabled(bool enabled) = 0;
    virtual void SetSummary(std::string_view text) = 0;
    virtual void SetBodyInfo(std::string_view text) = 0;
};

class ModelPanel
{
public:
    ModelPanel(ModelPanelView &view, std::function<void()> redraw);
    void Load(ModelPanelData data, ViewportSettings *settings);

private:
    void SelectPart(int part);
    void UpdateBodyInfo();
    void Roll();

    ModelPanelView &m_view;
    std::function<void()> m_redraw;
    ModelPanelData m_data;
    ViewportSettings *m_settings = nullptr;
    int m_part = -1;
};
