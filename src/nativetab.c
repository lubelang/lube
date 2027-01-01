/*
 * nativetab.c - the table of functions compiled to machine code, and of the
 * plugins compiled in. A plain lube has neither (its plugins are files);
 * lube --build --native or --small compiles its own tables (the C that
 * native.c generates) into the executable in place of this file.
 */
#include "lube.h"

const LubeNative lube_natives[1] = {{NULL, NULL, 0, NULL, NULL, NULL}};
const int lube_nnatives = 0;
const unsigned char *const lube_embedded_payload = NULL;
const size_t lube_embedded_size = 0;
const char *const *const lube_used_builtins = NULL;

void lube_register_stdlib(Interp *I) {
    register_builtins(I);
    register_reflection(I);
    register_isolates(I);
    register_io(I);
    register_money(I);
}

#ifdef LUBE_STATIC_PLUGINS  /* every plugin that comes with Lube, inside (make STATIC_PLUGINS=1; checking builds) */
int lube_plugin_init_fs(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_net(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_audio(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_gfx(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_gfx3d(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_array(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_math(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_cmath(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_random(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_statistics(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_nn(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_learn(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_llm(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_web(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_json(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_mem(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_ffi(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_sys(struct LubePlugin *plugin, const struct LubeAPI *api);
int lube_plugin_init_sync(struct LubePlugin *plugin, const struct LubeAPI *api);
const LubeStaticPlugin lube_static_plugins[] = {
    {"fs", lube_plugin_init_fs}, {"net", lube_plugin_init_net}, {"audio", lube_plugin_init_audio}, {"gfx", lube_plugin_init_gfx},
    {"gfx3d", lube_plugin_init_gfx3d},
    {"array", lube_plugin_init_array}, {"math", lube_plugin_init_math}, {"cmath", lube_plugin_init_cmath},
    {"random", lube_plugin_init_random}, {"statistics", lube_plugin_init_statistics}, {"nn", lube_plugin_init_nn},
    {"learn", lube_plugin_init_learn}, {"llm", lube_plugin_init_llm}, {"web", lube_plugin_init_web}, {"json", lube_plugin_init_json},
    {"mem", lube_plugin_init_mem}, {"ffi", lube_plugin_init_ffi}, {"sys", lube_plugin_init_sys},
    {"sync", lube_plugin_init_sync},
    {NULL, NULL}};
#else
const LubeStaticPlugin lube_static_plugins[] = {{NULL, NULL}};
#endif
