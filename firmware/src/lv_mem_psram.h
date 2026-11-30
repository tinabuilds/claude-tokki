#pragma once
// Pulled into LVGL's builtin allocator via -DLV_MEM_POOL_INCLUDE (2.16 env):
// its 64 KB heap comes from PSRAM instead of a static internal-RAM array, which
// left ~6 KB for Wi-Fi TX buffers and TLS (Hi Claude's mic stream stalled,
// the printer's esp-aes allocs failed). Defined here because a function-like
// macro can't survive the shell in build_flags.
#include <esp_heap_caps.h>
#define LV_MEM_POOL_ALLOC(size) heap_caps_malloc((size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
