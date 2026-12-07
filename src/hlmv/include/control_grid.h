#pragma once

#include <functional>
#include <string_view>

// A native panel owns its widgets. Programmatic updates must not fire user callbacks.
class ControlGrid
{
public:
    virtual ~ControlGrid() = default;
    virtual void AddSlider(int row, int column, std::function<void(float)> changed) = 0;
    virtual void AddColumnSeparator(int afterColumn, int rows) = 0;
    virtual void SetSlider(int index, std::string_view label, float value, bool enabled) = 0;
    virtual void AddButton(const char *text, std::function<void()> clicked) = 0;
    virtual void SetButtonEnabled(int index, bool enabled) = 0;
    virtual void AddToolbarLabel() = 0;
    virtual void SetToolbarLabel(std::string_view text) = 0;
};
