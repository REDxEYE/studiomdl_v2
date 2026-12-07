// studiomdl C++ wrapper: smdl_flex.h
#pragma once

#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>

#include "common.hpp"
#include "shapes.hpp"
#include "../c/smdl_flex.h"

// MeshFlexApi is a base of smdl::Mesh (body.hpp): mesh() is its mesh, ownerModel() its model.
namespace smdl {

using EyeballId = uint32_t;  // per mesh, call order
using FlexKeyId = uint32_t;  // per mesh, call order (the key index of addFlex / addFlexPair)
using EyelidId = uint32_t;   // per mesh, call order (addEyelid; addDmxEyelid has its own numbering)
using CombinationControlId = uint32_t; // per mesh, call order (addCombinationControl)

enum class BoneFlexComponent : int { TX = SMDL_BONE_FLEX_TX, TY = SMDL_BONE_FLEX_TY, TZ = SMDL_BONE_FLEX_TZ };
enum class EyelidKind : int { Upper = SMDL_EYELID_UPPER, Lower = SMDL_EYELID_LOWER };
enum class EyelidState : int { Lowerer = SMDL_EYELID_LOWERER, Neutral = SMDL_EYELID_NEUTRAL, Raiser = SMDL_EYELID_RAISER };

namespace detail {
    // A base of smdl::Model (model.hpp); model() is the model handle.
        class ModelFlexApi {
    public:
        // flexcontroller <group> range <min> <max> <name>
        FlexControllerId addFlexController(std::string_view group, std::string_view name, float min = 0.0f,
                                           float max = 1.0f);

        // Throws Error(SMDL_ERROR_NOT_FOUND) for an unknown name
        FlexControllerId findFlexController(std::string_view name) const;

        uint32_t flexControllerCount() const;

        // localvar: a flex without vertex data that rules can read
        FlexId addLocalVar(std::string_view name);

        FlexId findFlex(std::string_view name) const;

        uint32_t flexCount() const;

        // %<flex> = <expression>; throws Error(SMDL_ERROR_SYNTAX) / Error(SMDL_ERROR_NOT_FOUND), see smdl_flex.h
        void addFlexRule(std::string_view flex, std::string_view expression);

        // Same, the target flex by id (findFlex, Mesh::flexId / flexPairIds, addLocalVar)
        void addFlexRule(FlexId flex, std::string_view expression);

        // mouth <index> <flex> <bone> <x> <y> <z>
        void setMouth(uint32_t index, std::string_view flex, BoneId bone, const Vec3 &forward);

        // $boneflexdriver <bone> <tx|ty|tz> <controller> <min> <max>
        void addBoneFlexDriver(BoneId bone, BoneFlexComponent component, FlexControllerId controller, float min,
                               float max);

    private:
        smdl_model *model() const; // src/studiomdl/api/cpp_api.cpp
    };

        class MeshFlexApi {
    public:
        // eyeball <name> <bone> <x> <y> <z> <material> <diameter> <z angle> <iris material> <pupil scale>
        EyeballId addEyeball(std::string_view name, BoneId bone, const Vec3 &position, std::string_view material,
                             float diameter, float zAngleDegrees = 0.0f, float pupilScale = 1.0f) const;

        // flexcontroller <group> range <min> <max> <name> inside this mesh's $model block: a model controller like
        // Model::addFlexController, created before the mesh's DMX controls bind theirs (eyelid controls find
        // eyes_updown only if it exists by then)
        FlexControllerId addFlexController(std::string_view group, std::string_view name, float min = 0.0f,
                                           float max = 1.0f) const;

        // flex <name> frame <shape> (ShapeId, or NoId for the base shape)
        FlexKeyId addFlex(std::string_view name, ShapeId shape) const;

        // flexpair <name> <split> frame <shape>
        FlexKeyId addFlexPair(std::string_view name, float split, ShapeId shape) const;

        void setFlexPosition(FlexKeyId key, float position) const;
        void setFlexDecay(FlexKeyId key, float decay) const;
        void setFlexSplit(FlexKeyId key, float split) const;

        // The flex of a `flex` key (throws for a pair: use flexPairIds)
        FlexId flexId(FlexKeyId key) const;

        // The {right, left} flexes of a `flexpair` key (<name>R, <name>L)
        std::pair<FlexId, FlexId> flexPairIds(FlexKeyId key) const;

        // defaultflex frame <shape>
        void setDefaultFlex(ShapeId shape) const;

        // eyelid ...: set the three states with setEyelidState
        EyelidId addEyelid(std::string_view name, EyelidKind kind) const;

        void setEyelidState(EyelidId eyelid, EyelidState state, ShapeId shape, float target) const;

        void setEyelidSplit(EyelidId eyelid, float split) const;

        // `eyeball <name>`: only this eyeball (NoId: every eyeball)
        void setEyelidEyeball(EyelidId eyelid, EyeballId eyeball) const;

        // dmxeyelid ...: set the three states with setDmxEyelidState
        uint32_t addDmxEyelid(EyelidKind kind, EyeballId rightEyeball, EyeballId leftEyeball) const;

        void setDmxEyelidState(uint32_t dmxEyelid, EyelidState state, ShapeId shape, float target) const;

        // spherenormals <material> <x> <y> <z>
        void addSphereNormals(std::string_view material, const Vec3 &position) const;

        // noautodmxrules
        void setNoAutoDmxRules(bool enabled = true) const;

        // ---- DMX combination operator (see smdl_flex.h): every shape of the mesh's geometry becomes a delta state ----

        // A control (flex controller `name`) driven by the raw controls the shapes are named after (`a_b_c` combines
        // the raw controls a, b, c). stereo: `right_<name>` / `left_<name>` controllers and L/R flexes.
        CombinationControlId addCombinationControl(std::string_view name, std::span<const std::string_view> rawControls,
                                                   bool stereo = false) const;

        CombinationControlId addCombinationControl(std::string_view name, std::initializer_list<std::string_view> rawControls,
                                                   bool stereo = false) const {
            return addCombinationControl(name, std::span<const std::string_view>(rawControls.begin(), rawControls.size()),
                                         stereo);
        }

        // Makes the control an eyelid control (two raw controls: the lower lid's, then the upper lid's); the flex
        // controller `eyesUpDownFlex` ("" = "eyes_updown") moves the lids with the eyes
        void setCombinationControlEyelid(CombinationControlId control, std::string_view eyesUpDownFlex = {}) const;

        // The range of the control's flex controller (only used together with combination flex rules)
        void setCombinationControlRange(CombinationControlId control, float min, float max) const;

        // Domination rule: while the dominators are on, the combined shapes containing all `suppressed` raw controls
        // are suppressed
        void addCombinationDominator(std::span<const std::string_view> dominators,
                                     std::span<const std::string_view> suppressed) const;

        void addCombinationDominator(std::initializer_list<std::string_view> dominators,
                                     std::initializer_list<std::string_view> suppressed) const {
            addCombinationDominator(std::span<const std::string_view>(dominators.begin(), dominators.size()),
                                    std::span<const std::string_view>(suppressed.begin(), suppressed.size()));
        }

        // "Advanced flex" (DmeFlexRules): the flex's rule is this expression (the text of a QC `%flex = <expression>`)
        void addCombinationExpression(std::string_view flex, std::string_view expression) const;

        // The flex's rule is the value of the control of the same name (DmeFlexRulePassThrough)
        void addCombinationPassThrough(std::string_view flex) const;

        // A flex without vertex data that expressions can read (DmeFlexRuleLocalVar)
        void addCombinationLocalVar(std::string_view name) const;

        // vcafile: a vertex cache animation. `shapes` are the frames after frame 0 (the base pose); one Nway
        // controller `name` plays them as the flexes f0, f1, ... (the only flex option of the mesh)
        void addVertexCacheAnimation(std::string_view name, std::span<const ShapeId> shapes) const;

    private:
        smdl_mesh *mesh() const; // src/studiomdl/api/cpp_api.cpp
        smdl_model *ownerModel() const; // src/studiomdl/api/cpp_api.cpp
    };
}

} // namespace smdl
