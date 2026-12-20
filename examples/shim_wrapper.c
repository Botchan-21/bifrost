/* Path B, emulator/wrapper style: load libvkshim.so yourself, but ask the
 * SDK first and refuse games that need an impossible feature with a clear
 * message instead of a black screen. */
#include "bifrost/bifrost_sdk.h"

#include <dlfcn.h>
#include <stdio.h>

int main(int argc, char** argv) {
    const char* shim_path = argc > 1 ? argv[1] : "libvkshim.so";
    const char* required = argc > 2 ? argv[2] : "timeline_semaphore";

    BifrostInitInfo info = { sizeof(info), BIFROST_SDK_ABI_VERSION, NULL, NULL };
    BifrostHandle h = NULL;
    if (bifrost_init(&info, &h) != BIFROST_OK) {
        fprintf(stderr, "bifrost_init failed\n");
        return 1;
    }
    BifrostFeatureInfo f = { sizeof(f), NULL, BIFROST_EMU_IMPOSSIBLE, 0, NULL };
    BifrostResult r = bifrost_query_feature(h, required, &f);
    if (r != BIFROST_OK) {
        fprintf(stderr, "unknown feature id: %s\n", required);
        bifrost_shutdown(h);
        return 2;
    }
    if (f.cls == BIFROST_EMU_IMPOSSIBLE) {
        printf("This game needs %s, which is not supported on this GPU yet: %s\n", required, f.note);
        bifrost_shutdown(h);
        return 3;
    }
    printf("%s is class %d on this device; loading %s\n", required, (int)f.cls, shim_path);
    void* shim = dlopen(shim_path, RTLD_NOW | RTLD_LOCAL);
    if (!shim) {
        fprintf(stderr, "dlopen(%s) failed: %s\n", shim_path, dlerror());
        bifrost_shutdown(h);
        return 1;
    }
    void* gipa = dlsym(shim, "vkGetInstanceProcAddr");
    printf("libvkshim vkGetInstanceProcAddr: %p\n", gipa);
    dlclose(shim);
    bifrost_shutdown(h);
    return gipa ? 0 : 1;
}
