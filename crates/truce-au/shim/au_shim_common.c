/**
 * Shared globals and registration for AU v2 and v3 shims.
 *
 * The same compiled framework dylib serves both v2 (.component) and
 * v3 (.appex) - the appex compiles its Swift AUAudioUnit subclass
 * separately and reads g_callbacks/g_descriptor/etc. out of this
 * dylib at runtime via dynamic symbol lookup.
 */

#include "au_shim_types.h"
#include <stdio.h>

// Global state shared between v2 and v3 shims.
// visibility("default") ensures these are exported from the framework dylib
// so the appex binary (which compiles the ObjC classes separately) can access them.
__attribute__((visibility("default"))) const AuPluginDescriptor *g_descriptor = NULL;
__attribute__((visibility("default"))) const AuCallbacks *g_callbacks = NULL;
__attribute__((visibility("default"))) const AuParamDescriptor *g_param_descriptors = NULL;
__attribute__((visibility("default"))) uint32_t g_num_params = 0;

static int g_registered = 0;

/* `_v2` so a pre-2.0 Rust staticlib (which calls `truce_au_register`)
 * fails to link against a 2.x framework build instead of registering
 * an old-layout AuCallbacks that every consumer would misread. */
void truce_au_register_v2(
    const AuPluginDescriptor *descriptor,
    const AuCallbacks *callbacks,
    const AuParamDescriptor *param_descriptors,
    uint32_t num_params
) {
    if (g_registered) return;

    g_descriptor = descriptor;
    g_callbacks = callbacks;
    g_param_descriptors = param_descriptors;
    g_num_params = num_params;
    g_registered = 1;
}

// Constructor: populates globals when the dylib is loaded.
__attribute__((constructor))
static void au_shim_constructor(void) {
    truce_au_init();
}

/* Editor → host gesture hooks for AU v3.
 *
 * The v2 shim notifies with AUEventListener, and that listener isn't in
 * the appex process. Logic (and other v3 hosts) record an edit when the
 * parameter tree gets touch / value / release, which only the appex can
 * send. The appex binds one hook per Rust instance; `begin_edit` /
 * `set_param` / `end_edit` call `truce_au_v3_host_gesture`. AU v2 never
 * binds, so the call is a no-op there and the v2 listener stays the only
 * notification.
 *
 * Same threading assumption as the v2 ctx map: bind, unbind, and gesture
 * run on the host main thread (editor callbacks and AU deinit). The
 * slot count matches that map. A full table drops the bind rather than
 * grow: an AU process doesn't open 64 instances of one plug-in.
 */
#define TRUCE_AU_V3_GESTURE_SLOTS 64

typedef struct {
    void *rust_ctx;
    void *host;
    TruceAuV3GestureFn fn;
} TruceAuV3GestureSlot;

static TruceAuV3GestureSlot g_v3_gestures[TRUCE_AU_V3_GESTURE_SLOTS];

__attribute__((visibility("default")))
void truce_au_v3_host_bind(void *rust_ctx, void *host, TruceAuV3GestureFn fn) {
    int free_slot;
    int i;
    if (!rust_ctx || !fn) return;
    free_slot = -1;
    for (i = 0; i < TRUCE_AU_V3_GESTURE_SLOTS; i++) {
        if (g_v3_gestures[i].rust_ctx == rust_ctx) {
            g_v3_gestures[i].host = host;
            g_v3_gestures[i].fn = fn;
            return;
        }
        if (free_slot < 0 && !g_v3_gestures[i].rust_ctx)
            free_slot = i;
    }
    if (free_slot < 0) return;
    g_v3_gestures[free_slot].rust_ctx = rust_ctx;
    g_v3_gestures[free_slot].host = host;
    g_v3_gestures[free_slot].fn = fn;
}

__attribute__((visibility("default")))
void truce_au_v3_host_unbind(void *rust_ctx) {
    int i;
    if (!rust_ctx) return;
    for (i = 0; i < TRUCE_AU_V3_GESTURE_SLOTS; i++) {
        if (g_v3_gestures[i].rust_ctx == rust_ctx) {
            g_v3_gestures[i].rust_ctx = NULL;
            g_v3_gestures[i].host = NULL;
            g_v3_gestures[i].fn = NULL;
            return;
        }
    }
}

__attribute__((visibility("default")))
void truce_au_v3_host_gesture(void *rust_ctx, uint32_t param_id, float plain,
                              int32_t event) {
    int i;
    if (!rust_ctx) return;
    for (i = 0; i < TRUCE_AU_V3_GESTURE_SLOTS; i++) {
        if (g_v3_gestures[i].rust_ctx == rust_ctx && g_v3_gestures[i].fn) {
            g_v3_gestures[i].fn(g_v3_gestures[i].host, param_id, plain, event);
            return;
        }
    }
}

// Weak stubs for symbols the `export_au!` macro emits in the *consumer*
// cdylib. They let `truce-au` build its own (unused) cdylib target -
// which is the only way cargo stops warning about
// `rustc-link-arg-cdylib` from this rlib. Consumer-supplied strong
// definitions override these at link time in the real plugin dylib.
__attribute__((weak))
void truce_au_init(void) {}
__attribute__((weak))
void *TruceAUFactory(const void *desc) {
    (void)desc;
    return NULL;
}
