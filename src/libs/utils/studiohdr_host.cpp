#include "studio.h"
#include "studiohdr_host.h"

#include <atomic>

namespace
{
std::atomic<const StudioHdrHost *> g_host{nullptr};
}

void SetStudioHdrHost(const StudioHdrHost *host) { g_host.store(host); }

virtualmodel_t *studiohdr_t::GetVirtualModel() const
{
    const auto *host = g_host.load();
    return host ? host->virtualModel(this) : nullptr;
}

const studiohdr_t *virtualgroup_t::GetStudioHdr() const { return static_cast<const studiohdr_t *>(cache); }

const studiohdr_t *studiohdr_t::FindModel(void **cache, char const *modelname) const
{
    const auto *host = g_host.load();
    return host ? host->findModel(this, cache, modelname) : nullptr;
}

uint8_t *studiohdr_t::GetAnimBlock(int i, bool) const
{
    const auto *host = g_host.load();
    return host ? host->animBlock(this, i) : nullptr;
}

bool studiohdr_t::hasAnimBlockBeenPreloaded(int) const
{
    return g_host.load() != nullptr; // a host keeps whole .ani files loaded with their models
}

int studiohdr_t::GetAutoplayList(unsigned short **pOut) const
{
    const auto *host = g_host.load();
    return host ? host->autoplayList(this, pOut) : 0;
}
