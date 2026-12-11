#include "jiggle_simulation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "jigglebones.h"
#include "mathlib/vmatrix.h"

static_assert(sizeof(JiggleParams) == sizeof(mstudiojigglebone_t));

void ValidateJiggleParams(const JiggleParams &p)
{
    constexpr auto flags = JiggleParams::Flexible | JiggleParams::Rigid | JiggleParams::YawConstraint |
        JiggleParams::PitchConstraint | JiggleParams::AngleConstraint | JiggleParams::LengthConstraint |
        JiggleParams::BaseSpring;
    const float values[] = {p.length, p.tipMass, p.yawStiffness, p.yawDamping, p.pitchStiffness, p.pitchDamping,
        p.alongStiffness, p.alongDamping, p.angleLimit, p.minYaw, p.maxYaw, p.yawFriction, p.yawBounce, p.minPitch,
        p.maxPitch, p.pitchFriction, p.pitchBounce, p.baseMass, p.baseStiffness, p.baseDamping, p.baseMinLeft,
        p.baseMaxLeft, p.baseLeftFriction, p.baseMinUp, p.baseMaxUp, p.baseUpFriction, p.baseMinForward,
        p.baseMaxForward, p.baseForwardFriction};
    const auto tip = p.flags & (JiggleParams::Flexible | JiggleParams::Rigid);
    if ((p.flags & ~flags) || tip == (JiggleParams::Flexible | JiggleParams::Rigid) || (tip && p.length <= 0) ||
        !std::ranges::all_of(values, [](float v) { return std::isfinite(v); }))
        throw std::invalid_argument("invalid jiggle flags, tip length, or non-finite parameter");
}

namespace
{
// MDL transforms can have scale; MatrixInvert(matrix3x4_t) assumes orthonormal axes.
matrix3x4_t InverseAffine(const matrix3x4_t &transform)
{
    VMatrix inverse;
    if (!VMatrix(transform).InverseGeneral(inverse))
        return g_MatrixIdentity;
    return inverse.As3x4();
}
} // namespace

struct JiggleSimulation::Impl
{
    CJiggleBones jiggle;
    struct Step
    {
        // Repaints between clock ticks (camera drags) must not step the simulation: CJiggleBones clamps a zero time
        // step up to 1 ms, so each extra step turns the camera's motion into huge velocities.
        float time = -1;
        matrix3x4_t offset; // goal-to-jiggled, from the last step
    };
    std::unordered_map<int, Step> steps;
    std::unordered_set<int> yForward;
};

JiggleSimulation::JiggleSimulation() : d(std::make_unique<Impl>()) {}
JiggleSimulation::~JiggleSimulation() = default;
JiggleSimulation::JiggleSimulation(JiggleSimulation &&) noexcept = default;
JiggleSimulation &JiggleSimulation::operator=(JiggleSimulation &&) noexcept = default;

matrix3x4_t JiggleSimulation::Solve(int bone, const JiggleParams &rule, float time, const matrix3x4_t &goal,
                                    const matrix3x4_t &space, std::optional<matrix3x4_t> &inverseSpace)
{
    auto &step = d->steps[bone];
    if (time != step.time) {
        if (!inverseSpace)
            inverseSpace = InverseAffine(space);
        mstudiojigglebone_t params;
        std::memcpy(&params, &rule, sizeof(params));
        matrix3x4a_t goalInSpace, result;
        ConcatTransforms(space, goal, goalInSpace);
        const bool yForward = d->yForward.contains(bone);
        if (yForward)
            for (int row = 0; row < 3; ++row) {
                std::swap(goalInSpace[row][1], goalInSpace[row][2]);
                goalInSpace[row][1] = -goalInSpace[row][1];
            }
        result = goalInSpace;
        d->jiggle.BuildJiggleTransformations(bone, time, &params, goalInSpace, result, false);
        if (yForward)
            for (int row = 0; row < 3; ++row) {
                std::swap(result[row][1], result[row][2]);
                result[row][2] = -result[row][2];
            }
        step.time = time;
        const auto jiggled = ConcatTransforms(*inverseSpace, result);
        step.offset = ConcatTransforms(MatrixInvert(goal), jiggled);
    }
    return ConcatTransforms(goal, step.offset);
}

void JiggleSimulation::SolvePose(std::span<const int> parents, std::span<const JiggleParams *const> rules, float time,
                                 std::span<const matrix3x4_t> input, std::span<matrix3x4_t> output)
{
    const size_t count = input.size();
    if (parents.size() != count || rules.size() != count || output.size() != count)
        throw std::invalid_argument("jiggle pose: parents, rules, input and output differ in length");
    std::vector<bool> affected(count);
    std::optional<matrix3x4_t> inverseSpace = g_MatrixIdentity;
    for (size_t i = 0; i < count; ++i) {
        const int parent = parents[i];
        if (parent >= int(i) || parent < -1)
            throw std::invalid_argument("jiggle pose: a parent must be -1 or come before its child");
        auto goal = input[i];
        if (parent >= 0 && affected[parent]) {
            goal = ConcatTransforms(output[parent], ConcatTransforms(InverseAffine(input[parent]), goal));
            affected[i] = true;
        }
        if (rules[i]) {
            // The solver assumes a rigid frame. Reapply the bone's scale/shear after solving its rotation.
            const auto forward = goal.GetColumn(UP_AXIS).Normalized();
            const auto left = CrossProduct(goal.GetColumn(LEFT_AXIS), forward).Normalized();
            matrix3x4_t rigid;
            rigid.Init(left, CrossProduct(forward, left), forward, goal.GetOrigin());
            const auto jiggled = Solve(int(i), *rules[i], time, rigid, g_MatrixIdentity, inverseSpace);
            output[i] = ConcatTransforms(jiggled, ConcatTransforms(MatrixInvert(rigid), goal));
            affected[i] = true;
        } else {
            output[i] = goal;
        }
    }
}

void JiggleSimulation::Reset()
{
    d->jiggle.m_jiggleBoneState.RemoveAll();
    d->steps.clear();
}

void JiggleSimulation::Reset(int bone)
{
    auto &states = d->jiggle.m_jiggleBoneState;
    FOR_EACH_LL(states, i) {
        if (states[i].bone == bone) {
            states.Remove(i);
            break;
        }
    }
    d->steps.erase(bone);
}

bool JiggleSimulation::UsesYForward(int bone) const { return d->yForward.contains(bone); }

void JiggleSimulation::SetYForward(int bone, bool enabled)
{
    if (UsesYForward(bone) == enabled)
        return;
    if (enabled)
        d->yForward.insert(bone);
    else
        d->yForward.erase(bone);
    Reset(bone);
}
