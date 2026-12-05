#pragma once

#include <string>
#include <string_view>

namespace togl
{
// Input is ToGL output, not arbitrary GLSL. Empty result means no changes.
std::string SplitGlslTemporaries(std::string_view glsl);
}
