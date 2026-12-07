#pragma once

#include <array>
#include <cassert>
#include <functional>
#include <cstdint>
#include <memory>
#include <string>
#include <span>
#include <string_view>
#include <vector>

struct QcCell { int row, column, span = 1, height = 1; };

enum class QcVectorSize { Vec2 = 2, Vec3 = 3, Vec4 = 4 };
inline constexpr const char *QcAxisLabels[]{"X", "Y", "Z", "W"};
inline constexpr uint32_t QcAxisColors[]{0xd94242, 0x329a38, 0x507ee0, 0}; // W is not a spatial axis

class QcFormView
{
public:
    using Text = std::function<void(std::string_view)>;
    struct TextField { Text set; std::function<void(bool)> show; };
    struct ChoiceField {
        std::function<void(const std::vector<std::string> &)> set;
        std::function<void(bool)> show;
        std::function<void(int)> select;
    };
    struct SliderField { std::function<void(float)> set; std::function<void(bool)> show; };
    struct CheckField { std::function<void(bool)> set, show, enable; };
    struct ButtonField { Text label; std::function<void(bool)> enable; };
    struct NumberField { std::function<void(float, float)> set; std::function<void(bool)> show, enable; };
    struct VectorField {
        QcVectorSize size{};
        std::array<NumberField, 4> components;
        std::function<void(bool)> show;
        void set(std::span<const float> values, float step) const {
            assert(values.size() == size_t(size));
            for (size_t i = 0; i < size_t(size); ++i)
                components[i].set(values[i], step);
        }
    };
    using VectorChanged = std::function<void(int component, float value)>;
    struct ListField {
        std::function<void(const std::vector<std::string> &)> set;
        std::function<void(int)> select;
        std::function<void(int, std::string_view)> update;
    };

    virtual ~QcFormView() = default;
    virtual TextField AddText(QcCell cell, const char *label, const char *initial, Text changed) = 0;
    virtual ChoiceField AddChoice(QcCell cell, const char *label, std::function<void(int)> changed) = 0;
    virtual CheckField AddCheck(QcCell cell, const char *label, std::function<void(bool)> changed, uint32_t rgb = 0) = 0;
    virtual ButtonField AddButton(QcCell cell, const char *label, std::function<void()> clicked) = 0;
    virtual SliderField AddSlider(QcCell cell, const char *label, int steps, std::function<void(float)> changed) = 0;
    virtual Text AddLabel(QcCell cell, uint32_t rgb = 0) = 0;
    virtual ListField AddList(QcCell cell, std::function<void(int)> changed) = 0;
    virtual NumberField AddNumber(QcCell cell, std::function<void(float)> changed, const char *label = "",
                                  float min = -100000, float max = 100000, uint32_t rgb = 0) = 0;
    virtual VectorField AddVector(QcCell cell, const char *label, QcVectorSize size, VectorChanged changed) = 0;
    virtual QcFormView &AddPage(QcCell cell, const char *title) = 0;
};

using QcFrame = std::function<int()>;

class IkRulePanel
{
public:
    IkRulePanel(QcFormView &view, QcFrame frame);
    ~IkRulePanel();
    void SetBones(const std::vector<std::string> &bones);

private:
    struct State;
    std::unique_ptr<State> m_state;
};

void BuildEventPanel(QcFormView &view, QcFrame frame);
