/*
 * mem_api.h - C interface exported by plugin `mem` (via lube->provide / lube->require)
 * so `ffi`, `sys`, and `sync` interoperate seamlessly with `mem.Ptr` and `mem.Buffer`.
 */
#ifndef LUBE_MEM_API_H
#define LUBE_MEM_API_H

#include "../lube_plugin.h"

typedef struct LubeMemAPI {
    LubeType *ptr_type;
    LubeValue (*make_ptr)(LubeVM *vm, void *addr, size_t len, int owned);
    int (*get_ptr)(LubeValue v, void **addr_out, size_t *len_out);
    int (*is_ptr)(LubeValue v);
    /* Extracts raw writable/readable span from Buffer or Slice (returns 1 if valid, 0 if not or invalidated). */
    int (*get_buf)(LubeValue v, unsigned char **data_out, size_t *len_out);
} LubeMemAPI;

#endif
