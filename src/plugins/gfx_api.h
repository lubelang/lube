/*
 * gfx_api.h - internal C interface exported by plugin `gfx` (via lube->provide / lube->require)
 * so `gfx3d` renders directly onto `gfx.Image` and `gfx.Window` pixel buffers and samples
 * `gfx.Image` textures with zero copies.
 */
#ifndef LUBE_GFX_API_H
#define LUBE_GFX_API_H

#include "../lube_plugin.h"

typedef struct LubeGfxAPI {
    /* Extracts writable 0xAARRGGBB pixel buffer (top-row first) from a gfx.Image or gfx.Window. */
    int (*get_canvas)(LubeValue v, uint32_t **px_out, int *w_out, int *h_out);
    /* Extracts read-only 0xAARRGGBB pixel buffer from a gfx.Image for texture sampling. */
    int (*get_image)(LubeValue v, const uint32_t **px_out, int *w_out, int *h_out);
} LubeGfxAPI;

#endif
