#pragma once

// Source flex rules (controllers -> descriptor weights) and software vertex deformation.

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "studio.h"

struct Vertex;

struct FlexController
{
    std::string name;
    std::string type;
    float min = 0, max = 1;
};

struct FlexRange
{
    float min = 0, max = 1;
    bool operator==(const FlexRange &) const = default;
};

struct FlexRangeEdit
{
    int index = -1;
    FlexRange range;
    bool operator==(const FlexRangeEdit &) const = default;
};

struct FlexOp
{
    StudioOpcode op;     // StudioOpcode
    int32_t index;   // for index operands
    float value;     // for StudioOpcode::Const
};

struct FlexRule
{
    int flex; // flex descriptor written by the rule
    std::vector<FlexOp> ops;
};

struct FlexVertex
{
    uint32_t vertex;     // index into MdlMesh::vertices
    float position[3];   // bind-space deltas
    float normal[3];
    float speed, side;   // 0..1
    float wrinkle;       // signed stretch (+) or compression (-)
};

struct MeshFlex
{
    int desc, pair;      // flex descriptor and stereo partner (0 = none)
    std::array<float, 4> target;     // RampFlexWeight targets
    std::vector<FlexVertex> vertices;
};

struct MdlFlexData
{
    std::vector<std::string> descs;
    std::vector<FlexController> controllers;
    std::vector<FlexRule> rules;
    std::vector<MeshFlex> flexes;
};

FlexRange ControllerRange(const MdlFlexData &flex, int index, std::span<const FlexRangeEdit> edits);

// Controller values in controller units (min..max) -> one weight per flex descriptor.
std::vector<float> RunFlexRules(const MdlFlexData &flex, std::span<const float> controllers,
                                std::span<const FlexRangeEdit> edits = {});

// Ramp the stereo pair to target weights and drop negligible morphs as studiorender does.
std::array<float, 2> FlexTargetWeights(const MeshFlex &mesh, std::span<const float> weights);

// base + weighted deltas -> out (same size as base), in bind space; skinning follows, as in studiorender.
void ApplyFlexes(const MdlFlexData &flex, std::span<const float> descWeights, std::span<const Vertex> base,
                 std::vector<Vertex> &out);
