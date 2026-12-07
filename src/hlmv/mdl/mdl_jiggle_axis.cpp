#include "mdl_jiggle.h"
#include "studio.h"
#include "tier1_v2/string_utils.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <span>
#include <type_traits>
#include <cstring>
#include <stdexcept>

namespace
{
[[noreturn]] void Unsupported(const char *reason)
{
    throw std::runtime_error(std::string("Cannot bake jiggle axis: ") + reason);
}

template <class T>
std::span<T> Table(std::string &mdl, int64_t base, int offset, int count)
{
    if (count == 0)
        return {};
    const auto start = base + offset;
    if (count < 0 || offset < 0 || start < 0 || uint64_t(start) > mdl.size() ||
        size_t(count) > (mdl.size() - size_t(start)) / sizeof(T) || start % alignof(T) != 0)
        Unsupported("invalid MDL table");
    return {reinterpret_cast<T *>(mdl.data() + start), size_t(count)};
}

Vector ToNewBasis(const Vector &v) { return {v.x, -v.z, v.y}; }

// Use memcpy: RLE payloads need not be aligned for the packed quaternion type.
template <class Packed, class Transform>
void Rewrite(std::string &mdl, size_t offset, size_t limit, Transform transform)
{
    if (offset > limit || sizeof(Packed) > limit - offset)
        Unsupported("truncated animation value");
    Packed packed = std::bit_cast<Packed>(std::array<std::byte, sizeof(Packed)>{});
    std::memcpy(&packed, mdl.data() + offset, sizeof(Packed));
    packed = transform(packed);
    std::memcpy(mdl.data() + offset, &packed, sizeof(Packed));
}
}

void ReorientMdlJiggle(std::string &mdl, int selected)
{
    const auto states = ReadJiggleStates(mdl);
    if (selected < 0 || size_t(selected) >= states.size() || states[selected] != JiggleState::Jiggle)
        Unsupported("select an active jiggle bone");
    auto &hdr = *reinterpret_cast<studiohdr_t *>(mdl.data());
    // shortcut: refuse layouts whose cross-bone or external data cannot be safely rewritten in place.
    if (hdr.numincludemodels || hdr.numanimblocks || hdr.numikchains)
        Unsupported("included models, external animations, or IK chains require recompiling the model");
    auto bones = Table<mstudiobone_t>(mdl, 0, hdr.boneindex, hdr.numbones);
    const auto parentChanged = [&](int bone) { return bones[bone].parent == selected; };
    const auto affected = [&](int bone) { return bone == selected || parentChanged(bone); };
    const auto validBone = [&](int bone) { return bone >= 0 && size_t(bone) < bones.size(); };
    for (int i = 0; i < hdr.numbones; ++i) {
        const auto &bone = bones[i];
        if (bone.parent < -1 || bone.parent >= i)
            Unsupported("invalid bone parent order");
        if (states[i] == JiggleState::OtherProcedural)
            Unsupported("another procedural rule may depend on this bone");
        if (affected(i) && (HasFlag(bone.flags, BoneFlags::WorldAlign | BoneFlags::ScreenAlignSphere |
                BoneFlags::ScreenAlignCylinder | BoneFlags::PhysicallySimulated | BoneFlags::PhysicsProcedural) ||
                std::ranges::any_of(bone.bonecontroller, [](int controller) { return controller != -1; })))
            Unsupported("affected bones use alignment, physics, or bone controllers");
    }

    matrix3x4_t basis;
    basis.Init(Vector(1, 0, 0), Vector(0, 0, -1), Vector(0, 1, 0), Vector(0, 0, 0));
    const auto inverse = MatrixInvert(basis);
    const auto rotation = MatrixQuaternion(basis), invRotation = MatrixQuaternion(inverse);
    const auto localRotation = [&](int i, Quaternion q) {
        if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w))
            Unsupported("invalid animation quaternion");
        if (parentChanged(i))
            q = invRotation * q;
        if (i == selected)
            q = q * rotation;
        QuaternionNormalize(q);
        return q;
    };
    const auto offsetOf = [&](const auto &entry) { return reinterpret_cast<const char *>(&entry) - mdl.data(); };

    // RLE default values come from the bone tables. Rewrite the explicit constant rotations and
    // permute child position channels; an Euler rotation stream needs re-encoding, not a channel swap.
    std::vector<size_t> rewritten;
    for (const auto &anim : Table<mstudioanimdesc_t>(mdl, 0, hdr.localanimindex, hdr.numlocalanim)) {
        if (anim.animblock || anim.zeroframeindex || anim.numikrules || anim.numlocalhierarchy ||
            HasFlag(anim.flags, StudioSequenceFlags::FrameAnim))
            Unsupported("frame animations, zero frames, IK rules, or local hierarchy overrides require recompiling");
        if (anim.numframes < 1 || anim.sectionframes < 0)
            Unsupported("invalid animation frame count");
        const auto base = offsetOf(anim);
        const auto section = [&](int block, int start) {
            if (block || start < 0)
                Unsupported("external or invalid animation section");
            if (!start)
                return;
            for (int64_t pos = base + start;;) {
                const auto &record = Table<mstudio_rle_anim_t>(mdl, pos, 0, 1).front();
                if (record.bone == 255 && !record.nextoffset && record.flags == StudioAnimFlags::None)
                    break;
                if (!validBone(record.bone) || (record.nextoffset && record.nextoffset < int(sizeof(record))))
                    Unsupported("invalid RLE bone record");
                const size_t limit = record.nextoffset ? pos + record.nextoffset : mdl.size();
                if (limit > mdl.size())
                    Unsupported("RLE bone record outside the MDL");
                const int i = record.bone;
                if (affected(i) && std::ranges::find(rewritten, size_t(pos)) == rewritten.end()) {
                    const auto flags = record.flags;
                    if (HasFlag(flags, StudioAnimFlags::AnimRot | StudioAnimFlags::Delta) || (unsigned(flags) & ~0x3fu) ||
                        (HasFlag(flags, StudioAnimFlags::RawRot) && HasFlag(flags, StudioAnimFlags::RawRot2)) ||
                        (HasFlag(flags, StudioAnimFlags::RawPos) && HasFlag(flags, StudioAnimFlags::AnimPos)))
                        Unsupported("affected bone has a compressed Euler or additive track; recompile the model");
                    size_t payload = pos + sizeof(record);
                    const auto q = [&](Quaternion value) { return localRotation(i, value); };
                    if (HasFlag(flags, StudioAnimFlags::RawRot)) {
                        Rewrite<Quaternion48>(mdl, payload, limit, q);
                        payload += sizeof(Quaternion48);
                    } else if (HasFlag(flags, StudioAnimFlags::RawRot2)) {
                        Rewrite<Quaternion64>(mdl, payload, limit, q);
                        payload += sizeof(Quaternion64);
                    }
                    if (parentChanged(i)) {
                        if (HasFlag(flags, StudioAnimFlags::RawPos))
                            Rewrite<Vector48>(mdl, payload, limit, ToNewBasis);
                        else if (HasFlag(flags, StudioAnimFlags::AnimPos)) {
                            if (payload > limit || sizeof(mstudioanim_valueptr_t) > limit - payload)
                                Unsupported("truncated animated position");
                            auto &ptr = Table<mstudioanim_valueptr_t>(mdl, payload, 0, 1).front();
                            std::swap(ptr.offset[1], ptr.offset[2]);
                        }
                    }
                    rewritten.push_back(pos);
                }
                if (!record.nextoffset)
                    break;
                pos += record.nextoffset;
            }
        };
        if (anim.sectionframes) {
            if (!anim.sectionindex || anim.numframes / anim.sectionframes > INT_MAX - 2)
                Unsupported("invalid animation section table");
            for (const auto &s : Table<mstudioanimsections_t>(mdl, base, anim.sectionindex, anim.numframes / anim.sectionframes + 2))
                section(s.animblock, s.animindex);
        } else
            section(anim.animblock, anim.animindex);
    }

    for (int i = 0; i < hdr.numbones; ++i) {
        auto &bone = bones[i];
        if (!affected(i))
            continue;
        if (parentChanged(i)) {
            bone.pos = ToNewBasis(bone.pos);
            bone.posscale = ToNewBasis(bone.posscale);
        }
        bone.quat = localRotation(i, bone.quat);
        QuaternionAngles(bone.quat, bone.rot);
        if (HasFlag(bone.flags, BoneFlags::FixedAlignment))
            bone.qAlignment = localRotation(i, bone.qAlignment);
        if (i == selected)
            bone.poseToBone = ConcatTransforms(inverse, bone.poseToBone);
    }

    if (hdr.studiohdr2index) {
        auto &extra = Table<studiohdr2_t>(mdl, 0, hdr.studiohdr2index, 1).front();
        const auto extraBase = offsetOf(extra);
        for (const auto &driver : Table<mstudioboneflexdriver_t>(mdl, extraBase, extra.m_nBoneFlexDriverIndex, extra.m_nBoneFlexDriverCount))
            if (!validBone(driver.m_nBoneIndex) || affected(driver.m_nBoneIndex))
                Unsupported("affected bone drives flex controllers");
        if (extra.linearboneindex) {
            const auto &linear = Table<mstudiolinearbone_t>(mdl, extraBase, extra.linearboneindex, 1).front();
            if (linear.numbones != hdr.numbones)
                Unsupported("linear bone table does not match skeleton");
            const auto copy = [&](int offset, auto member) {
                using T = std::remove_cvref_t<decltype(bones.front().*member)>;
                auto values = Table<T>(mdl, offsetOf(linear), offset, hdr.numbones);
                for (int i = 0; i < hdr.numbones; ++i)
                    if (affected(i))
                        values[i] = bones[i].*member;
            };
            copy(linear.posindex, &mstudiobone_t::pos);
            copy(linear.quatindex, &mstudiobone_t::quat);
            copy(linear.rotindex, &mstudiobone_t::rot);
            copy(linear.posscaleindex, &mstudiobone_t::posscale);
            copy(linear.posetoboneindex, &mstudiobone_t::poseToBone);
            copy(linear.qalignmentindex, &mstudiobone_t::qAlignment);
        }
        const auto name = [&](int64_t start) {
            if (start <= 0 || uint64_t(start) >= mdl.size())
                Unsupported("invalid bone name offset");
            const auto end = mdl.find('\0', start);
            if (end == std::string::npos)
                Unsupported("unterminated bone name");
            return std::string_view(mdl).substr(start, end - start);
        };
        for (auto &src : Table<mstudiosrcbonetransform_t>(mdl, 0, extra.srcbonetransformindex, extra.numsrcbonetransform)) {
            const auto srcName = name(offsetOf(src) + src.sznameindex);
            for (int i = 0; i < hdr.numbones; ++i) {
                if (!affected(i) || !vstd::iequals(srcName, name(offsetOf(bones[i]) + bones[i].sznameindex)))
                    continue;
                if (parentChanged(i)) src.pretransform = ConcatTransforms(inverse, src.pretransform);
                if (i == selected) src.posttransform = ConcatTransforms(src.posttransform, basis);
            }
        }
    }

    for (auto &attachment : Table<mstudioattachment_t>(mdl, 0, hdr.localattachmentindex, hdr.numlocalattachments))
        if (attachment.localbone == selected)
            attachment.local = ConcatTransforms(inverse, attachment.local);
    for (const auto &set : Table<mstudiohitboxset_t>(mdl, 0, hdr.hitboxsetindex, hdr.numhitboxsets)) {
        for (auto &box : Table<mstudiobbox_t>(mdl, offsetOf(set), set.hitboxindex, set.numhitboxes)) {
            if (box.bone != selected)
                continue;
            if (box.angOffsetOrientation != QAngle(0, 0, 0))
                Unsupported("affected bone has an oriented hitbox");
            const auto a = ToNewBasis(box.bbmin), b = ToNewBasis(box.bbmax);
            box.bbmin = box.flCapsuleRadius > 0 ? a : Vector(a.x, b.y, a.z);
            box.bbmax = box.flCapsuleRadius > 0 ? b : Vector(b.x, a.y, b.z);
        }
    }
    for (auto &mouth : Table<mstudiomouth_t>(mdl, 0, hdr.mouthindex, hdr.nummouths))
        if (mouth.bone == selected)
            mouth.forward = ToNewBasis(mouth.forward);
    for (const auto &part : Table<mstudiobodyparts_t>(mdl, 0, hdr.bodypartindex, hdr.numbodyparts))
        for (const auto &model : Table<mstudiomodel_t>(mdl, offsetOf(part), part.modelindex, part.nummodels))
            for (auto &eye : Table<mstudioeyeball_t>(mdl, offsetOf(model), model.eyeballindex, model.numeyeballs))
                if (eye.bone == selected) {
                    eye.org = ToNewBasis(eye.org);
                    eye.up = ToNewBasis(eye.up);
                    eye.forward = ToNewBasis(eye.forward);
                }
    hdr.checksum = MdlChecksum(mdl);
}
