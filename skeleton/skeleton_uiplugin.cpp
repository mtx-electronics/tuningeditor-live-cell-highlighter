// SPDX-License-Identifier: 0BSD
//
// skeleton_uiplugin.cpp — the smallest TuningEditor UI/extension plugin that
// loads cleanly and adds one menu command.
//
// It implements only the six mandatory exports and contributes a single
// "Hello" command that writes to the status bar.  Copy this file, change the
// descriptor, add menu items, and start filling in te_uiplugin_invoke.  See
// ../PLUGIN_DEVELOPMENT.md for the full contract and ../src for a real example
// (the Live Cell Highlighter).
//
// Build (standalone, non-Windows):
//   c++ -std=c++17 -fPIC -fvisibility=hidden -shared -I../../../TuningEditor/src/plugin
//       skeleton_uiplugin.cpp -o skeleton_uiplugin.so

#include "te_uiplugin.h"

namespace {
const TEUiHostApi *g_host = nullptr;
void              *g_ctx  = nullptr;

const TEUiMenuItem kItems[] = {
    { "Skeleton", "Hello", 1, nullptr, TE_UICAP_NONE },
};
const TEUiPluginDescriptor kDesc = {
    TE_UIPLUGIN_ABI_MAJOR,
    TE_UIPLUGIN_ABI_MINOR,
    "skeleton-uiplugin",
    "Skeleton UI Plugin",
    "TuningEditor Examples",
    "1.0.0",
    TE_UICAP_NONE,
    kItems,
    (uint32_t)(sizeof kItems / sizeof kItems[0]),
};
} // namespace

extern "C" {

TE_UIPLUGIN_EXPORT uint32_t TE_UIPLUGIN_CALL te_uiplugin_abi_version(void)
{
    return TE_UIPLUGIN_ABI_MAJOR;
}

TE_UIPLUGIN_EXPORT const TEUiPluginDescriptor* TE_UIPLUGIN_CALL te_uiplugin_describe(void)
{
    return &kDesc;
}

TE_UIPLUGIN_EXPORT int TE_UIPLUGIN_CALL te_uiplugin_init(const TEUiHostApi *host, void *host_ctx)
{
    if (!host) return TE_UI_ERR_BAD_INPUT;
    if (host->struct_size < sizeof(TEUiHostApi)) return TE_UI_ERR_ABI;
    g_host = host;
    g_ctx  = host_ctx;
    return TE_UI_OK;
}

TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_invoke(uint32_t command_id)
{
    if (command_id == 1 && g_host && g_host->set_status)
        g_host->set_status(g_ctx, "Hello from the skeleton UI plugin.");
}

TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_event(const TEUiEvent *event)
{
    (void)event;   // nothing to do
}

TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_shutdown(void)
{
    g_host = nullptr;
    g_ctx  = nullptr;
}

} // extern "C"
