#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct QcCell { int row, column, span = 1, height = 1; };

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
    struct ListField {
        std::function<void(const std::vector<std::string> &)> set;
        std::function<void(int)> select;
        std::function<void(int, std::string_view)> update;
    };

    virtual ~QcFormView() = default;
    virtual TextField AddText(QcCell cell, const char *label, const char *initial, Text changed) = 0;
    virtual ChoiceField AddChoice(QcCell cell, const char *label, std::function<void(int)> changed) = 0;
    virtual CheckField AddCheck(QcCell cell, const char *label, std::function<void(bool)> changed) = 0;
    virtual ButtonField AddButton(QcCell cell, const char *label, std::function<void()> clicked) = 0;
    virtual SliderField AddSlider(QcCell cell, const char *label, int steps, std::function<void(float)> changed) = 0;
    virtual Text AddLabel(QcCell cell) = 0;
    virtual ListField AddList(QcCell cell, std::function<void(int)> changed) = 0;
    virtual NumberField AddNumber(QcCell cell, std::function<void(float)> changed, const char *label = "",
                                  float min = -100000, float max = 100000) = 0;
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
