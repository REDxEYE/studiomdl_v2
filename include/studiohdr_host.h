#pragma once

#include <cstdint>

struct studiohdr_t;
struct virtualmodel_t;

// The engine's studiohdr_t <-> mdlcache link (datacache/mdlcache.cpp) behind studiohdr_t::GetVirtualModel, FindModel,
// GetAnimBlock and GetAutoplayList. Without a host (what studiomdl needs while compiling) models have no include
// models, animation blocks or autoplay list. A viewer installs one host for the process; the host answers null/0 for
// headers it does not own.
struct StudioHdrHost
{
    virtualmodel_t *(*virtualModel)(const studiohdr_t *hdr);
    const studiohdr_t *(*findModel)(const studiohdr_t *hdr, void **cache, const char *name);
    std::uint8_t *(*animBlock)(const studiohdr_t *hdr, int block);
    int (*autoplayList)(const studiohdr_t *hdr, unsigned short **out);
};

void SetStudioHdrHost(const StudioHdrHost *host);
