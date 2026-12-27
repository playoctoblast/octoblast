// E6 shim of runner/src/savestate.h (only what layer A uses).
#pragma once
#include <cstdint>
#include <string>
#include "state.h"
using NdsSavestateEligibilityHook = bool (*)(void* context, std::string* error);
void nds_savestate_add_eligibility_hook(NdsSavestateEligibilityHook hook, void* context);
