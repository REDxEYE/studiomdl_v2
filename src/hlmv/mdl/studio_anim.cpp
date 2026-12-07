#include "studio_anim.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdio>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <unordered_map>

#include "game_filesystem.h"

#include "studio.h"
#include "studiohdr_host.h"
#include "bone_accessor.h"
#include "studiomdl/bone_setup.h"
#include "tier1/keyvalues.h"
#include "jigglebones.h"
#include "tier1_v2/math_utils.hpp"
#include "tier1_v2/path_utils.hpp"
#include "tier1_v2/string_utils.hpp"

namespace {
    struct AlignedDelete {
        void operator()(std::byte* p) const { ::operator delete[](p, std::align_val_t(16)); }
    };

    // What mdlcache keeps per loaded model: the bytes, its .ani blocks, the autoplay list and, for models
    // with $includemodel, the merged virtual model.
    struct HostModel {
        std::unique_ptr<std::byte[], AlignedDelete> mdl;
        std::string ani;
        std::vector<unsigned short> autoplay;
        std::unique_ptr<virtualmodel_t> vmodel;
        JiggleStorage jiggles; // room after the file for jiggle rules the viewer adds
        std::string path;
        struct HostSet* set = nullptr;
        const studiohdr_t* hdr() const { return reinterpret_cast<const studiohdr_t*>(mdl.get()); }
    };

    // A viewer model and the include models FindModel pulled in for it.
    struct HostSet {
        std::string gameRoot; // folder that holds models/, for $includemodel paths
        std::vector<std::unique_ptr<HostModel> > models;
    };

    // Each animation and its includes belong to the evaluating viewer thread.
    thread_local std::unordered_map<const studiohdr_t*, HostModel*> g_hostModels;

    std::string Str(const char* s) { return s ? s : ""; }

    // Absolute, normalised, '/'-separated.
    std::string AbsolutePath(const std::string_view path) {
        auto out = vstd::paths::make_absolute_path(path);
        vstd::paths::fix_slashes(out, '/');
        return out;
    }

    // Model files case-insensitively, like the SDK filesystem; an absent optional file reads as empty.
    std::string ReadFile(const std::string &path, bool required) {
        try {
            return ReadAssetFile(path, 512 * 1024 * 1024);
        }
        catch (const std::runtime_error &) {
            if (required)
                throw;
            return {};
        }
    }

    HostModel& LoadHostModel(HostSet &set, const std::string &path) {
        auto host = std::make_unique<HostModel>();
        const auto bytes = ReadFile(path, true);
        if (bytes.size() < sizeof(studiohdr_t))
            throw std::runtime_error(path + ": truncated MDL header");
        // Engine code reads the header and its tables in place, with SIMD loads on aligned data. The slack holds a
        // jiggle rule per bone, so the Jiggle tab can add rules without moving the model.
        const int bones = std::clamp<int>(reinterpret_cast<const studiohdr_t*>(bytes.data())->numbones, 0, MAXSTUDIOBONES);
        const size_t capacity = size_t(bytes.size()) + size_t(bones) * sizeof(mstudiojigglebone_t);
        host->mdl.reset(static_cast<std::byte*>(::operator new[](capacity, std::align_val_t(16))));
        std::memcpy(host->mdl.get(), bytes.data(), bytes.size());
        std::memset(host->mdl.get() + bytes.size(), 0, capacity - bytes.size());
        host->jiggles = {size_t(bytes.size()), capacity, {}};
        const auto* studio = host->hdr();
        if (studio->id != IDSTUDIOHEADER || studio->version != STUDIO_VERSION || studio->length < 0 ||
            size_t(studio->length) != bytes.size())
            throw std::runtime_error(path + ": expected an intact IDST MDL v49");
        // .ani blocks: the engine resolves szanimblockname under the game folder; the model's own folder holds them too.
        if (studio->numanimblocks > 1)
            host->ani = ReadFile(std::string(vstd::paths::without_extension(AbsolutePath(path))) + ".ani", false);
        for (int i = 0; i < studio->numlocalseq; ++i)
            if (HasFlag(studio->pLocalSeqdesc(i)->flags, StudioSequenceFlags::Autoplay))
                host->autoplay.push_back(static_cast<unsigned short>(i));
        host->path = AbsolutePath(path);
        host->set = &set;
        g_hostModels[studio] = host.get();
        set.models.push_back(std::move(host));
        return *set.models.back();
    }

// Host side of the engine's studiohdr_t <-> mdlcache link (engine: datacache/mdlcache.cpp), installed by
// StudioAnimation; headers the viewer did not load get null/0, like studiomdl's compile without a host.
virtualmodel_t* HostVirtualModel(const studiohdr_t *hdr) {
    const auto host = g_hostModels.find(hdr);
    return host == g_hostModels.end() ? nullptr : host->second->vmodel.get();
}

// $includemodel names are relative to the game folder ("models/player/anims.mdl").
const studiohdr_t* HostFindModel(const studiohdr_t *hdr, void** cache, char const* modelname) {
    const auto host = g_hostModels.find(hdr);
    if (host == g_hostModels.end())
        return nullptr;
    auto &set = *host->second->set;
    const auto path = AbsolutePath(set.gameRoot + '/' + Str(modelname));
    for (const auto &model: set.models)
        if (vstd::iequals(model->path, path))
            return static_cast<const studiohdr_t*>(*cache = const_cast<studiohdr_t*>(model->hdr()));
    try {
        const auto* found = LoadHostModel(set, path).hdr();
        *cache = const_cast<studiohdr_t*>(found);
        return found;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "Include model not loaded: %s\n", error.what());
        return nullptr;
    }
}

uint8_t* HostAnimBlock(const studiohdr_t *hdr, int i) {
    const auto host = g_hostModels.find(hdr);
    if (host == g_hostModels.end() || i <= 0 || i >= hdr->numanimblocks)
        return nullptr;
    const auto* block = hdr->pAnimBlock(i);
    auto &ani = host->second->ani;
    if (block->datastart < 0 || block->dataend < block->datastart || block->dataend > ani.size())
        return nullptr;
    return reinterpret_cast<uint8_t*>(ani.data()) + block->datastart;
}

int HostAutoplayList(const studiohdr_t *hdr, unsigned short** pOut) {
    const auto host = g_hostModels.find(hdr);
    if (host == g_hostModels.end())
        return 0;
    // mdlcache: a virtual model's merged list, else the model's own autoplay sequences
    if (const auto &vmodel = host->second->vmodel) {
        if (pOut)
            *pOut = vmodel->m_autoplaySequences.data();
        return vmodel->m_autoplaySequences.size();
    }
    if (pOut)
        *pOut = host->second->autoplay.data();
    return int(host->second->autoplay.size());
}

constexpr StudioHdrHost g_studioHdrHost{HostVirtualModel, HostFindModel, HostAnimBlock, HostAutoplayList};
} // namespace

struct alignas(16) StudioAnimation::Impl {
    struct Layer {
        int sequence = 0;
        float cycle = 0, weight = 0, playbackrate = 1;
        int priority = 0;
    };

    HostSet hosts;
    CStudioHdr hdr;
    float poseparameter[MAXSTUDIOPOSEPARAM] = {};
    float controller[MAXSTUDIOBONECTRLS] = {};
    int sequence = 0, prevsequence = 0;
    float cycle = 0, prevcycle = 0, sequencetime = 0, blendtime = DefaultBlendTime;
    Layer layers[MaxLayers];
    float realtime = 0, autoplaytime = 0;
    int framecounter = 0;
    float prevIKCycles[5] = {};
    CIKContext ik;
    CJiggleBones jiggle;
    // Repaints between clock ticks (camera drags) must not step the simulation: CJiggleBones clamps a zero
    // time step up to 1 ms, so each extra step turns the camera's motion into huge velocities.
    std::array<float, MAXSTUDIOBONES> jiggleTime;
    std::bitset<MAXSTUDIOBONES> jiggleUsesY;
    matrix3x4a_t jiggleOffset[MAXSTUDIOBONES]; // goal-to-jiggled, from the last step
    BoneVector pos[MAXSTUDIOBONES];
    BoneQuaternionAligned q[MAXSTUDIOBONES];
    matrix3x4a_t boneToWorld[MAXSTUDIOBONES];

    Impl() { jiggleTime.fill(-1); }

    void ResetJiggle(int bone) {
        auto &states = jiggle.m_jiggleBoneState;
        FOR_EACH_LL(states, i) {
            if (states[i].bone == bone) {
                states.Remove(i);
                break;
            }
        }
        jiggleTime[bone] = -1;
    }

    void SolveJiggle(int bone, const mstudiobone_t &rule, const matrix3x4_t &goal, const matrix3x4_t &space,
                     std::optional<matrix3x4_t> &inverseSpace) {
        if (realtime != jiggleTime[bone]) {
            if (!inverseSpace)
                inverseSpace = InverseAffine(space);
            matrix3x4a_t goalInSpace, result, inverseGoal;
            ConcatTransforms(space, goal, goalInSpace);
            const bool yForward = jiggleUsesY.test(bone);
            if (yForward)
                for (int row = 0; row < 3; ++row) {
                    std::swap(goalInSpace[row][1], goalInSpace[row][2]);
                    goalInSpace[row][1] = -goalInSpace[row][1];
                }
            result = goalInSpace;
            jiggle.BuildJiggleTransformations(bone, realtime, static_cast<const mstudiojigglebone_t*>(rule.pProcedure()),
                                              goalInSpace, result, false);
            if (yForward)
                for (int row = 0; row < 3; ++row) {
                    std::swap(result[row][1], result[row][2]);
                    result[row][2] = -result[row][2];
                }
            jiggleTime[bone] = realtime;
            const auto jiggled = ConcatTransforms(*inverseSpace, result);
            MatrixInvert(goal, inverseGoal);
            ConcatTransforms(inverseGoal, jiggled, jiggleOffset[bone]);
        }
        ConcatTransforms(goal, jiggleOffset[bone], boneToWorld[bone]);
    }

    ~Impl() {
        for (const auto &model: hosts.models)
            g_hostModels.erase(model->hdr());
    }

    float Duration(int seq) const { return Studio_Duration(&hdr, seq, poseparameter); }
    int MaxFrame(int seq) const { return Studio_MaxFrame(&hdr, seq, poseparameter); }

    // upstream StudioModel::GetMovement(prevcycle[5], ...)
    void GetMovement(float prevcycle[5], Vector &vecPos, QAngle &vecAngles) {
        vecPos.Init();
        vecAngles.Init();
        // assume that changes < -0.5 are loops....
        if (cycle - prevcycle[0] < -0.5)
            prevcycle[0] = prevcycle[0] - 1.0;
        Studio_SeqMovement(&hdr, sequence, prevcycle[0], cycle, poseparameter, vecPos, vecAngles);
        prevcycle[0] = cycle;
        for (int i = 0; i < 4; i++) {
            Vector vecTmp;
            QAngle angTmp;
            if (layers[i].cycle - prevcycle[i + 1] < -0.5)
                prevcycle[i + 1] = prevcycle[i + 1] - 1.0;
            if (layers[i].weight > 0.0) {
                vecTmp.Init();
                angTmp.Init();
                if (Studio_SeqMovement(&hdr, layers[i].sequence, prevcycle[i + 1], layers[i].cycle, poseparameter,
                                       vecTmp, angTmp))
                    vecPos = vecPos * (1.0 - layers[i].weight) + vecTmp * layers[i].weight;
            }
            prevcycle[i + 1] = layers[i].cycle;
        }
    }
};

StudioAnimation::StudioAnimation(const std::string_view mdlPath)
    : d((InitHlmvMath(), SetStudioHdrHost(&g_studioHdrHost), std::make_unique<Impl>())) {
    const auto absolute = AbsolutePath(mdlPath);
    auto lowered = absolute;
    vstd::make_lower_ascii(lowered); // same byte offsets as `absolute`
    const auto models = lowered.rfind("/models/");
    d->hosts.gameRoot = models != std::string::npos ? absolute.substr(0, models)
                                                    : std::string(vstd::paths::parent(absolute));
    auto &host = LoadHostModel(d->hosts, absolute);
    const auto* studio = host.hdr();
    // mdlcache::GetVirtualModel: group 0 is the model itself, AppendModels pulls in every $includemodel.
    if (studio->numincludemodels > 0) {
        host.vmodel = std::make_unique<virtualmodel_t>();
        host.vmodel->m_group.AddToTail();
        host.vmodel->m_group[0].cache = const_cast<studiohdr_t*>(studio);
        host.vmodel->AppendModels(0, studio);
    }
    d->hdr.Init(studio);

    // upstream initSequenceChoices starts every pose parameter at 0; controllers start zeroed.
    for (int i = 0; i < PoseParameterCount(); ++i)
        SetPoseParameter(i, 0);
}

StudioAnimation::~StudioAnimation() = default;

int StudioAnimation::BoneCount() const { return d->hdr.numbones(); }
int StudioAnimation::SequenceCount() const { return d->hdr.GetNumSeq(); }

std::string StudioAnimation::SequenceName(int sequence) const {
    return sequence >= 0 && sequence < SequenceCount() ? Str(d->hdr.pSeqdesc(sequence).pszLabel()) : std::string();
}

std::string StudioAnimation::ActivityName(const int64_t sequence) const {
    if (sequence >= 0 && sequence < SequenceCount())
        return Str(d->hdr.pSeqdesc(vstd::as_signed_checked<int>(sequence)).pszActivityName());
    return {};
}

bool StudioAnimation::IsHidden(const int64_t sequence) const {
    return sequence >= 0 &&
           sequence < SequenceCount() &&
           HasFlag(d->hdr.pSeqdesc(vstd::as_signed_checked<int>(sequence)).flags, StudioSequenceFlags::Hidden);
}

// upstream CreateSortedSequenceList's sort key
int StudioAnimation::FacePoserType(const int64_t sequence) const {
    if (sequence < 0 || sequence >= SequenceCount())
        return 0;
    const char* text = Studio_GetKeyValueText(&d->hdr, vstd::as_signed_checked<int>(sequence));
    if (!text)
        return 0;
    int type = 0;
    auto* keyValues = new KeyValues("sort");
    if (keyValues->LoadFromBuffer("mdl", text))
        if (auto* facePoser = keyValues->FindKey("faceposer")) {
            const auto value = facePoser->GetString("type", "");
            if (vstd::iequals(value, "posture"))
                type = 2;
            else if (vstd::iequals(value, "gesture"))
                type = 1;
        }
    keyValues->deleteThis();
    return type;
}

std::vector<std::string> StudioAnimation::ActivityModifiers(int sequence) const {
    std::vector<std::string> names;
    if (sequence < 0 || sequence >= SequenceCount())
        return names;
    const auto &desc = d->hdr.pSeqdesc(sequence);
    for (int i = 0; i < desc.numactivitymodifiers; i++)
        names.push_back(Str(desc.pActivityModifier(i)->pszName()));
    return names;
}

int StudioAnimation::PoseParameterCount() const { return d->hdr.GetNumPoseParameters(); }

std::string StudioAnimation::PoseParameterName(int parameter) const {
    return parameter >= 0 && parameter < PoseParameterCount() ? Str(d->hdr.pPoseParameter(parameter).pszName())
                                                              : std::string();
}

bool StudioAnimation::GetPoseParameterRange(int parameter, float* min, float* max) const {
    *min = *max = 0;
    if (parameter < 0 || parameter >= PoseParameterCount())
        return false;
    const auto &pose = d->hdr.pPoseParameter(parameter);
    *min = pose.start;
    *max = pose.end;
    return true;
}

float StudioAnimation::SetPoseParameter(int parameter, float value) {
    if (parameter < 0 || parameter >= PoseParameterCount())
        return 0.0f;
    return Studio_SetPoseParameter(&d->hdr, parameter, value, d->poseparameter[parameter]);
}

float StudioAnimation::GetPoseParameter(int parameter) const {
    if (parameter < 0 || parameter >= PoseParameterCount())
        return 0.0f;
    return Studio_GetPoseParameter(&d->hdr, parameter, d->poseparameter[parameter]);
}

int StudioAnimation::ControllerCount() const { return d->hdr.numbonecontrollers(); }

StudioAnimation::Controller StudioAnimation::GetController(int index) const {
    if (index < 0 || index >= ControllerCount())
        return {};
    const auto* controller = d->hdr.pBonecontroller(index);
    return {controller->inputfield, controller->start, controller->end};
}

float StudioAnimation::SetController(int inputfield, float value) {
    if (inputfield < 0 || inputfield >= MAXSTUDIOBONECTRLS)
        return 0.0f;
    return Studio_SetController(&d->hdr, inputfield, value, d->controller[inputfield]);
}

int StudioAnimation::SetSequence(int sequence) {
    if (sequence < 0)
        return 0;
    if (sequence > SequenceCount())
        return d->sequence;
    d->prevsequence = d->sequence;
    d->sequence = sequence;
    d->cycle = 0;
    d->sequencetime = 0.0;
    return d->sequence;
}

int StudioAnimation::GetSequence() const { return d->sequence; }

int StudioAnimation::SetOverlaySequence(int layer, int sequence, float weight) {
    if (layer < 0 || layer >= MaxLayers)
        return 0;
    if (sequence < 0 || sequence >= SequenceCount())
        sequence = 0;
    d->layers[layer].sequence = sequence;
    d->layers[layer].weight = weight;
    d->layers[layer].playbackrate = 1.0;
    return sequence;
}

int StudioAnimation::GetOverlaySequence(int layer) const {
    return layer >= 0 && layer < MaxLayers ? d->layers[layer].sequence : 0;
}

void StudioAnimation::Advance(const float realDt, const float speedScale) {
    d->realtime += realDt;
    d->autoplaytime += realDt * speedScale; // upstream GetAutoPlayTime

    // upstream StudioModel::AdvanceFrame
    float dt = realDt * speedScale;
    if (dt > 0.1)
        dt = 0.1f;
    float t = d->Duration(d->sequence);
    if (t > 0) {
        if (dt > 0) {
            d->cycle += dt / t;
            d->sequencetime += dt;
            d->cycle -= int(d->cycle); // wrap
        }
    }
    else
        d->cycle = 0;

    for (auto &layer: d->layers) {
        t = d->Duration(layer.sequence);
        if (t > 0) {
            if (dt > 0) {
                layer.cycle += (dt / t) * layer.playbackrate;
                layer.cycle -= int(layer.cycle);
            }
        }
        else
            layer.cycle = 0;
    }
}

float StudioAnimation::GetCycle(int layer) const {
    if (layer == 0)
        return d->cycle;
    if (layer <= MaxLayers)
        return d->layers[layer - 1].cycle;
    return 0;
}

float StudioAnimation::GetFrame(int layer) const { return GetCycle(layer) * GetMaxFrame(layer); }

int StudioAnimation::GetMaxFrame(int layer) const {
    if (layer == 0)
        return d->MaxFrame(d->sequence);
    if (layer <= MaxLayers)
        return d->MaxFrame(d->layers[layer - 1].sequence);
    return 0;
}

// upstream StudioModel::SetFrame(iLayer, frame)
int StudioAnimation::SetFrame(int layer, int frame) {
    if (frame <= 0)
        frame = 0;
    const int maxFrame = GetMaxFrame(layer);
    float cycle = 0;
    if (maxFrame) {
        if (frame >= maxFrame) {
            frame = maxFrame;
            cycle = 0.99999;
        }
        cycle = frame / float(maxFrame);
    }
    if (layer == 0)
        d->cycle = cycle;
    else if (layer <= MaxLayers)
        d->layers[layer - 1].cycle = cycle;
    return frame;
}

float StudioAnimation::GetFPS() const { return Studio_FPS(&d->hdr, d->sequence, d->poseparameter); }
float StudioAnimation::GetDuration(int sequence) const { return d->Duration(sequence); }

float StudioAnimation::GetGroundSpeed() const {
    Vector vecMove;
    QAngle vecAngles;
    Studio_SeqMovement(&d->hdr, d->sequence, 0, 1, d->poseparameter, vecMove, vecAngles);
    const float t = d->Duration(d->sequence);
    return t > 0 ? vecMove.Length() / t : 0;
}

void StudioAnimation::SetBlendTime(float seconds) {
    if (seconds > 0.0f)
        d->blendtime = seconds;
}

void StudioAnimation::StartBlending() {
    // Switch back to old sequence (this will oscillate between this one and the last one)
    SetSequence(d->prevsequence);
}

float StudioAnimation::GetTransitionAmount() const {
    if (blendSequenceChanges && d->sequencetime < d->blendtime && d->prevsequence != d->sequence)
        return d->sequencetime / d->blendtime;
    return 0.0f;
}

// upstream StudioModel::SetUpBones without the viewer-only parts: bones stay in model space, and physics
// preview, merged models and head turn are not ported. Jiggle bones simulate in `modelToView` space, as upstream
// does through g_viewtransform, so orbiting or panning the camera swings them like moving the model.
void StudioAnimation::SetUpBones(std::vector<matrix3x4_t> &boneToModel, const matrix3x4_t &modelToView) {
    CStudioHdr* pStudioHdr = &d->hdr;
    const mstudioseqdesc_t &seqdesc = pStudioHdr->pSeqdesc(d->sequence);
    // The viewer draws bones, attachments and hitboxes at any time, so every bone is set up.
    const BoneFlags boneMask = BoneFlags::UsedByAnything;
    auto* pos = d->pos;
    auto* q = d->q;

    const QAngle a1(0, 0, 0);
    const Vector p1(0, 0, 0);
    CIKContext* pIK = nullptr;
    d->ik.Init(pStudioHdr, a1, p1, d->realtime, d->framecounter++, boneMask);
    if (enableIK)
        pIK = &d->ik;

    IBoneSetup boneSetup(pStudioHdr, boneMask, d->poseparameter);
    boneSetup.InitPose(pos, q);
    boneSetup.AccumulatePose(pos, q, d->sequence, d->cycle, 1.0, d->realtime, pIK);

    if (blendSequenceChanges && d->sequencetime < d->blendtime && d->prevsequence != d->sequence &&
        d->prevsequence < pStudioHdr->GetNumSeq() && !HasFlag(seqdesc.flags, StudioSequenceFlags::Snap)) {
        // Make sure frame is valid
        if (d->prevcycle >= 1.0)
            d->prevcycle = 0.0f;
        float s = 1.0 - (d->sequencetime / d->blendtime);
        s = 3 * s * s - 2 * s * s * s;
        boneSetup.AccumulatePose(pos, q, d->prevsequence, d->prevcycle, s, d->realtime, nullptr);
    }
    else
        d->prevcycle = d->cycle;

    int iMaxPriority = 0;
    for (const auto &layer: d->layers)
        if (layer.weight > 0)
            iMaxPriority = std::max(layer.priority, iMaxPriority);
    for (int j = 0; j <= iMaxPriority; j++)
        for (const auto &layer: d->layers)
            if (layer.priority == j && layer.weight > 0)
                boneSetup.AccumulatePose(pos, q, layer.sequence, layer.cycle, layer.weight, d->realtime, pIK);

    CIKContext auto_ik;
    auto_ik.Init(pStudioHdr, a1, p1, 0.0, 0, boneMask);
    boneSetup.CalcAutoplaySequences(pos, q, d->autoplaytime, &auto_ik);
    boneSetup.CalcBoneAdj(pos, q, d->controller);

    // Apply the local offset before IK and procedural bone evaluation so it can drive dependent bones.
    for (const auto &[bone, rotation] : previewBoneRotations)
        if (bone >= 0 && bone < pStudioHdr->numbones() && HasFlag(pStudioHdr->boneFlags(bone), boneMask))
            q[bone] = q[bone] * rotation;

    CBoneBitList boneComputed;
    if (pIK) {
        Vector deltaPos;
        QAngle deltaAngles;
        d->GetMovement(d->prevIKCycles, deltaPos, deltaAngles);
        pIK->UpdateTargets(pos, q, d->boneToWorld, boneComputed);
        for (auto & target : pIK->m_target) {
            CIKTarget* pTarget = &target;
            if (pTarget->type == IkRuleType::Ground) {
                // hack in movement; with an identity view transform the target drops straight onto its floor
                pTarget->est.pos -= deltaPos;
                pTarget->est.pos.z = pTarget->est.floor;
                pTarget->est.q.Init(0, 0, 0, 1);
            }
        }
        pIK->SolveDependencies(pos, q, d->boneToWorld, boneComputed);
    }

    const mstudiobone_t* pbones = pStudioHdr->pBone(0);
    CBoneAccessor bones(d->boneToWorld);
    ALIGN16 matrix3x4a_t bonematrix;
    std::optional<matrix3x4_t> toModel;
    for (int i = 0; i < pStudioHdr->numbones(); i++) {
        const auto preview = previewBoneRotations.find(i);
        const auto offsetOutput = [&] {
            if (preview != previewBoneRotations.end()) {
                matrix3x4a_t rotation;
                QuaternionMatrix(preview->second, rotation);
                d->boneToWorld[i] = ConcatTransforms(d->boneToWorld[i], rotation);
            }
        };
        if (!HasFlag(pStudioHdr->boneFlags(i), boneMask)) {
            // upstream writes NaN here; the viewer keeps the bone at its default pose so overlays stay drawable
            QuaternionMatrix(pbones[i].quat, pbones[i].pos, bonematrix);
            if (pbones[i].parent == -1)
                d->boneToWorld[i] = bonematrix;
            else
                ConcatTransforms(d->boneToWorld[pbones[i].parent], bonematrix, d->boneToWorld[i]);
            offsetOutput();
            continue;
        }
        if (boneComputed.IsBoneMarked(i))
            continue; // already calculated by IK
        if (CalcProceduralBone(pStudioHdr, i, bones)) {
            offsetOutput();
            continue;
        }
        QuaternionMatrix(q[i], bonematrix);
        bonematrix[0][3] = pos[i][0];
        bonematrix[1][3] = pos[i][1];
        bonematrix[2][3] = pos[i][2];
        if (HasFlag(pbones[i].flags, BoneFlags::AlwaysProcedural) && pbones[i].proctype == ProcBoneType::Jiggle) {
            // Physics-based "jiggle" bone: driven from the goal orientation the animation wants.
            matrix3x4a_t goalMX;
            if (pbones[i].parent == -1)
                goalMX = bonematrix;
            else
                ConcatTransforms(d->boneToWorld[pbones[i].parent], bonematrix, goalMX);
            d->SolveJiggle(i, pbones[i], goalMX, modelToView, toModel);
        }
        else if (pbones[i].parent == -1)
            d->boneToWorld[i] = bonematrix;
        else
            ConcatTransforms(d->boneToWorld[pbones[i].parent], bonematrix, d->boneToWorld[i]);

        if (HasFlag(pbones[i].flags, BoneFlags::WorldAlign)) {
            const Vector vecOrigin = d->boneToWorld[i].GetOrigin();
            d->boneToWorld[i].Init(Vector(1, 0, 0), Vector(0, 1, 0), Vector(0, 0, 1), vecOrigin);
            offsetOutput();
        }
    }

    boneToModel.assign(d->boneToWorld, d->boneToWorld + pStudioHdr->numbones());
}

void StudioAnimation::ResetJiggleSimulation() {
    d->jiggle.m_jiggleBoneState.RemoveAll();
    d->jiggleTime.fill(-1);
}

void StudioAnimation::JiggleHostPose(std::span<const matrix3x4_t> input, std::vector<matrix3x4_t> &output) {
    const auto *hdr = d->hosts.models.front()->hdr();
    if (input.size() != size_t(hdr->numbones))
        throw std::invalid_argument("host pose does not match the animation skeleton");
    std::bitset<MAXSTUDIOBONES> affected;
    std::optional<matrix3x4_t> inverseSpace = g_MatrixIdentity;
    for (int i = 0; i < hdr->numbones; ++i) {
        const auto &bone = *hdr->pBone(i);
        auto goal = input[i];
        if (bone.parent >= 0 && affected.test(bone.parent)) {
            const auto local = ConcatTransforms(InverseAffine(input[bone.parent]), goal);
            goal = ConcatTransforms(d->boneToWorld[bone.parent], local);
            affected.set(i);
        }
        if (bone.proctype == ProcBoneType::Jiggle && bone.procindex &&
            HasFlag(bone.flags, BoneFlags::AlwaysProcedural)) {
            // The solver assumes a rigid frame. Reapply the host's scale/shear after solving its rotation.
            const auto forward = goal.GetColumn(UP_AXIS).Normalized();
            const auto left = CrossProduct(goal.GetColumn(LEFT_AXIS), forward).Normalized();
            matrix3x4_t rigid;
            rigid.Init(left, CrossProduct(forward, left), forward, goal.GetOrigin());
            d->SolveJiggle(i, bone, rigid, g_MatrixIdentity, inverseSpace);
            d->boneToWorld[i] = ConcatTransforms(d->boneToWorld[i], ConcatTransforms(MatrixInvert(rigid), goal));
            affected.set(i);
        } else {
            d->boneToWorld[i] = goal;
        }
    }
    output.assign(d->boneToWorld, d->boneToWorld + hdr->numbones);
}

std::optional<JiggleParams> StudioAnimation::GetJiggle(int bone) const {
    const auto* hdr = d->hosts.models.front()->hdr(); // the viewer model; includes come after it
    if (bone < 0 || bone >= hdr->numbones)
        return std::nullopt;
    const auto* pbone = hdr->pBone(bone);
    if (!pbone->procindex || pbone->proctype != ProcBoneType::Jiggle)
        return std::nullopt;
    JiggleParams params;
    std::memcpy(&params, pbone->pProcedure(), sizeof(params));
    return params;
}

bool StudioAnimation::SetJiggle(int bone, const std::optional<JiggleParams> &params) {
    auto &host = *d->hosts.models.front();
    const bool added = params && !GetJiggle(bone);
    if (!ApplyJiggle(host.mdl.get(), host.jiggles, bone, params))
        return false;
    // CStudioHdr copies the bone flags at Init; these setters also rewrite the bytes ApplyJiggle just set.
    if (params)
        d->hdr.setBoneFlags(bone, BoneFlags::AlwaysProcedural);
    else
        d->hdr.clearBoneFlags(bone, BoneFlags::AlwaysProcedural);
    if (!params) {
        d->jiggleUsesY.reset(bone);
        d->ResetJiggle(bone);
    } else if (added)
        d->ResetJiggle(bone);
    return true;
}

bool StudioAnimation::JiggleUsesYForward(int bone) const {
    return bone >= 0 && bone < d->hdr.numbones() && d->jiggleUsesY.test(bone);
}

void StudioAnimation::SetJiggleYForward(int bone, bool enabled) {
    if (!GetJiggle(bone) || JiggleUsesYForward(bone) == enabled)
        return;
    d->jiggleUsesY.set(bone, enabled);
    d->ResetJiggle(bone);
}
