#pragma once

#include <array>
#include <cstdint>

#include "mathlib/vmatrix.h"
#include "mathlib/vector4d.h"

struct RenderColor {
    std::uint8_t r{}, g{}, b{}, a{255};
    constexpr int red() const { return r; }
    constexpr int green() const { return g; }
    constexpr int blue() const { return b; }
    constexpr int alpha() const { return a; }
    constexpr float redF() const { return r / 255.f; }
    constexpr float greenF() const { return g / 255.f; }
    constexpr float blueF() const { return b / 255.f; }
    constexpr bool operator==(const RenderColor&) const = default;
};

static_assert(sizeof(RenderColor) == 4);
static_assert(sizeof(Vector4D) == 4 * sizeof(float));

inline constexpr unsigned MaxViewerLights = 4;

struct ViewerLight
{
    Vector vector{0, 0, 0}; // point position or directional light's direction of travel, in model space
    Vector color{0, 0, 0};  // linear RGB
    float quadratic = 0;   // point attenuation: 1 / (1 + quadratic * distance^2)
    bool directional = false;
};

struct ViewerLighting
{
    std::array<ViewerLight, MaxViewerLights> lights;
    unsigned count = 0;
    Vector ambient{0, 0, 0};
};

void InitHlmvMath();
matrix3x4_t InverseAffine(const matrix3x4_t &transform);
matrix3x4_t ViewerLookAt(const Vector &eye, const Vector &target, const Vector &up);

// Source uses [0, 1] clip depth. Fixed-function GL uses [-1, 1] and column-major storage.
VMatrix OpenGLClipTranspose(const VMatrix &source);

inline Vector4D WithW(const Vector &xyz, float w) { return {xyz.x, xyz.y, xyz.z, w}; }
