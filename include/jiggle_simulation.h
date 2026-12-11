#pragma once

// Source's $jigglebone simulation (CJiggleBones) on a caller's pose, without a model or a viewer. HLMV's preview runs
// its MDL rules through it; pylib's JiggleSimulation runs rules on any skeleton.

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "mathlib/mathlib.h"

// mstudiojigglebone_t field for field (angles in radians, as stored), with editor defaults for a new rule.
struct JiggleParams
{
    enum Flag : uint32_t
    {
        Flexible = 0x01, Rigid = 0x02, YawConstraint = 0x04, PitchConstraint = 0x08, AngleConstraint = 0x10,
        LengthConstraint = 0x20, BaseSpring = 0x40
    };
    uint32_t flags = Flexible | LengthConstraint;
    float length = 10, tipMass = 0;
    float yawStiffness = 100, yawDamping = 5, pitchStiffness = 100, pitchDamping = 5, alongStiffness = 100, alongDamping = 5;
    float angleLimit = 0;
    float minYaw = 0, maxYaw = 0, yawFriction = 0, yawBounce = 0;
    float minPitch = 0, maxPitch = 0, pitchFriction = 0, pitchBounce = 0;
    float baseMass = 0, baseStiffness = 100, baseDamping = 5;
    float baseMinLeft = -100, baseMaxLeft = 100, baseLeftFriction = 0;
    float baseMinUp = -100, baseMaxUp = 100, baseUpFriction = 0;
    float baseMinForward = -100, baseMaxForward = 100, baseForwardFriction = 0;
    bool operator==(const JiggleParams &) const = default;
};

// Throws std::invalid_argument for unknown or both tip flags, a tip without length, or a non-finite value.
void ValidateJiggleParams(const JiggleParams &params);

class JiggleSimulation
{
public:
    JiggleSimulation();
    ~JiggleSimulation();
    JiggleSimulation(JiggleSimulation &&) noexcept;
    JiggleSimulation &operator=(JiggleSimulation &&) noexcept;

    // `bone`'s jiggled matrix for the rigid model-space `goal`. The simulation runs in `space` (model to simulation
    // space, e.g. a camera, so moving it swings the bone) and steps once per `time` (seconds): later calls at the same
    // time reuse that step's offset from the goal. `inverseSpace` caches space's inverse across bones.
    matrix3x4_t Solve(int bone, const JiggleParams &rule, float time, const matrix3x4_t &goal,
                      const matrix3x4_t &space, std::optional<matrix3x4_t> &inverseSpace);

    // A whole model-space pose, simulated in model space: `rules[i]` (null for none) jiggles bone i, whose parent
    // `parents[i]` is -1 or a lower index. Bones under a jiggled one keep their local transform; scale and shear of a
    // jiggled bone survive (the solver turns its rigid part). `output` must not overlap `input`. Throws
    // std::invalid_argument for mismatched sizes or a parent at or after its child.
    void SolvePose(std::span<const int> parents, std::span<const JiggleParams *const> rules, float time,
                   std::span<const matrix3x4_t> input, std::span<matrix3x4_t> output);

    void Reset(); // forget all motion: bones start again from their next goal
    void Reset(int bone);

    // The rule's length axis is the bone's +Y instead of Source's +Z (SaveMdlJiggles can rebake it).
    bool UsesYForward(int bone) const;
    void SetYForward(int bone, bool enabled);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
