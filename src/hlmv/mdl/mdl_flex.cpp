#include "mdl_flex.h"

#include <algorithm>
#include <cmath>

#include "render_math.h"

#include "mdl_mesh.h"
#include "studio.h"

namespace
{
// studiorender CStudioRender::RampFlexWeight
float RampFlexWeight(const MeshFlex &flex, float w)
{
    const auto &t = flex.target;
    if (w <= t[0] || w >= t[3])
        return 0;
    if (w < t[1])
        return (w - t[0]) / (t[1] - t[0]);
    if (w > t[2])
        return (t[3] - w) / (t[3] - t[2]);
    return 1;
}
} // namespace

FlexRange ControllerRange(const MdlFlexData &flex, int index, std::span<const FlexRangeEdit> edits)
{
    for (const auto &edit : edits)
        if (edit.index == index)
            return edit.range;
    const auto &controller = flex.controllers[index];
    return {controller.min, controller.max};
}

std::vector<float> RunFlexRules(const MdlFlexData &flex, std::span<const float> src,
                                std::span<const FlexRangeEdit> edits)
{
    // Rule shapes and operand indices are validated at load; runtime indices taken from the stack are checked here.
    std::vector<float> dest(flex.descs.size(), 0.f);
    const auto controller = [&](float stackValue) -> const FlexController * {
        const int i = int(stackValue);
        return i >= 0 && size_t(i) < flex.controllers.size() ? &flex.controllers[i] : nullptr;
    };
    const auto normalized = [&](const FlexController *c, float min = 0.f, float max = 1.f) {
        if (!c)
            return 0.f;
        const int index = int(c - flex.controllers.data());
        const auto range = ControllerRange(flex, index, edits);
        return RemapValClamped(src[index], range.min, range.max, min, max);
    };
    for (const auto &rule : flex.rules)
    {
        float stack[32] = {};
        int k = 0;
        for (const auto &op : rule.ops)
        {
            switch (StudioOpcode(op.op))
            {
            case StudioOpcode::Add: stack[k - 2] += stack[k - 1]; k--; break;
            case StudioOpcode::Sub: stack[k - 2] -= stack[k - 1]; k--; break;
            case StudioOpcode::Mul: stack[k - 2] *= stack[k - 1]; k--; break;
            case StudioOpcode::Div:
                stack[k - 2] = stack[k - 1] > 0.0001f ? stack[k - 2] / stack[k - 1] : 0;
                k--;
                break;
            case StudioOpcode::Neg: stack[k - 1] = -stack[k - 1]; break;
            case StudioOpcode::Max: stack[k - 2] = std::max(stack[k - 2], stack[k - 1]); k--; break;
            case StudioOpcode::Min: stack[k - 2] = std::min(stack[k - 2], stack[k - 1]); k--; break;
            case StudioOpcode::Const: stack[k++] = op.value; break;
            case StudioOpcode::Fetch1: stack[k++] = src[op.index]; break;
            case StudioOpcode::Fetch2: stack[k++] = dest[op.index]; break;
            case StudioOpcode::Combo:
            {
                const int km = k - op.index;
                for (int i = km + 1; i < k; ++i)
                    stack[km] *= stack[i];
                k = km + 1;
                break;
            }
            case StudioOpcode::Dominate:
            {
                const int km = k - op.index;
                float dv = stack[km];
                for (int i = km + 1; i < k; ++i)
                    dv *= stack[i];
                stack[km - 1] *= 1.0f - dv;
                k -= op.index;
                break;
            }
            case StudioOpcode::TwoWay0: stack[k++] = RemapValClamped(src[op.index], -1, 0, 1, 0); break;
            case StudioOpcode::TwoWay1: stack[k++] = RemapValClamped(src[op.index], 0, 1, 0, 1); break;
            case StudioOpcode::NWay:
            {
                const auto *valueController = controller(stack[k - 1]);
                float value = valueController ? src[valueController - flex.controllers.data()] : 0;
                const float x = stack[k - 5], y = stack[k - 4], z = stack[k - 3], w = stack[k - 2];
                if (value <= x || value >= w)
                    value = 0;
                else if (value < y)
                    value = RemapValClamped(value, x, y, 0, 1);
                else if (value > z)
                    value = RemapValClamped(value, z, w, 1, 0);
                else
                    value = 1;
                stack[k - 5] = value * src[op.index];
                k -= 4;
                break;
            }
            case StudioOpcode::DmeLowerEyelid:
            case StudioOpcode::DmeUpperEyelid:
            {
                const float closeLidV = normalized(&flex.controllers[op.index]);
                const float closeLid = normalized(controller(stack[k - 1]));
                const float eyeUpDown = normalized(controller(stack[k - 3]), -1, 1);
                if (StudioOpcode(op.op) == StudioOpcode::DmeLowerEyelid)
                    stack[k - 3] = eyeUpDown > 0 ? (1 - eyeUpDown) * (1 - closeLidV) * closeLid : (1 - closeLidV) * closeLid;
                else
                    stack[k - 3] = eyeUpDown < 0 ? (1 + eyeUpDown) * closeLidV * closeLid : closeLidV * closeLid;
                k -= 2;
                break;
            }
            default: // Exp, Open, Close, Comma: not executed by Source either
                break;
            }
        }
        dest[rule.flex] = stack[0];
    }
    return dest;
}

std::array<float, 2> FlexTargetWeights(const MeshFlex &mesh, std::span<const float> weights)
{
    const float left = RampFlexWeight(mesh, weights[mesh.desc]);
    const float right = mesh.pair ? RampFlexWeight(mesh, weights[mesh.pair]) : left;
    return std::abs(left) < 0.001f && std::abs(right) < 0.001f ? std::array{0.f, 0.f} : std::array{left, right};
}

void ApplyFlexes(const MdlFlexData &flex, std::span<const float> weights, std::span<const Vertex> base,
                 std::vector<Vertex> &out)
{
    out.assign(base.begin(), base.end());
    std::vector<bool> touched(base.size());
    const auto delta = [](const float *d) { return Vector(d[0], d[1], d[2]); };
    for (const auto &mesh : flex.flexes)
    {
        // A static viewer has no lagged weights, so studiorender's w2/w4 equal w1/w3.
        const auto [w1, w3] = FlexTargetWeights(mesh, weights);
        if (w1 == 0.f && w3 == 0.f)
            continue;
        for (const auto &v : mesh.vertices)
        {
            const float w = w1 * (1 - v.side) + v.side * w3;
            auto &target = out[v.vertex];
            const auto dp = delta(v.position) * w;
            const auto dn = delta(v.normal) * w;
            for (int i = 0; i < 3; ++i)
            {
                target.position[i] += dp[i];
                target.normal[i] += dn[i];
                target.tangent[i] += dn[i]; // studiorender adds the normal delta to tangentS too
            }
            target.wrinkle += v.wrinkle * w;
            touched[v.vertex] = true;
        }
    }
    for (size_t i = 0; i < out.size(); ++i)
        if (touched[i])
        {
            auto &v = out[i];
            const auto n = Vector(v.normal[0], v.normal[1], v.normal[2]).Normalized();
            const auto t = Vector(v.tangent[0], v.tangent[1], v.tangent[2]).Normalized();
            for (int j = 0; j < 3; ++j)
            {
                v.normal[j] = n[j];
                v.tangent[j] = t[j];
            }
        }
}
