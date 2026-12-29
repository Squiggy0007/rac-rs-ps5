/* The list of effects this build offers (AMD's own file also looks for newer versions in the Windows driver).
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "compat.h"
#include "api/ffx_provider.h"
#include "api/ffx_provider_fsr3upscale.h"
#include "api/ffx_provider_framegeneration.h"
static const ffxProvider* const providers[] = {&ffxProvider_FSR3Upscale::Instance, &ffxProvider_FrameGeneration::Instance};
const ffxProvider* GetffxProvider(ffxStructType_t type, uint64_t id, void*)
{
    for (const auto* p : providers) if ((!id || p->GetId() == id) && p->CanProvide(type)) return p;
    return nullptr;
}
const ffxProvider* GetAssociatedProvider(ffxContext* c) { return ((const InternalContextHeader*)*c)->provider; }
uint64_t GetProviderVersions(ffxStructType_t type, void*, uint64_t cap, uint64_t* ids, const char** names)
{
    uint64_t n = 0;
    for (const auto* p : providers)
        if (n < cap && p->CanProvide(type)) { if (ids) ids[n] = p->GetId(); if (names) names[n] = p->GetVersionName(); n++; }
    return n;
}
uint64_t GetProviderCount(ffxStructType_t type, void* d) { return GetProviderVersions(type, d, UINT64_MAX, nullptr, nullptr); }
/* the app shows the frames itself; AMD's own replacement for the display chain is not used */
#include <FidelityFX/host/ffx_interface.h>
extern "C" FfxErrorCode ffxSetFrameGenerationConfigToSwapchainVK(FfxFrameGenerationConfig const*) { return FFX_OK; }
