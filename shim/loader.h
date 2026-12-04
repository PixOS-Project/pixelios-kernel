#pragma once
#include <stdint.h>

/* Boot the SWEETXNU payload found in the ABL ramdisk; returns only on error. */
const char *loader_boot(uintptr_t dtb);
/* loader.c board hooks (SOC_HOOK_*): included here so loader.c keeps its line numbers (SHIM_ASSERT logs __LINE__) */
#include "soc_hooks.h"
