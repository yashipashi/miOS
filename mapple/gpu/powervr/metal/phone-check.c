// SPDX-License-Identifier: GPL-3.0-or-later
// Launch the private Metal check from its owner-local graphics dependency bundle.
#include <mach-o/dyld.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include <string.h>
#include <limits.h>
#include <errno.h>

static char bundle[PATH_MAX];

static void path(char *out, size_t size, const char *suffix)
{
    int n = snprintf(out, size, "%s/%s", bundle, suffix);
    if (n < 0 || (size_t)n >= size) {
        fputs("Check bundle path too long\n", stderr);
        exit(1);
    }
}

static void environment(const char *key, const char *suffix)
{
    char value[PATH_MAX];
    path(value, sizeof value, suffix);
    if (setenv(key, value, 1)) { perror(key); exit(1); }
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "--framebuffer-fetch") && strcmp(argv[1], "--clear-upload") && strcmp(argv[1], "--surface-reuse") && strcmp(argv[1], "--texture") && strcmp(argv[1], "--surface") && strcmp(argv[1], "--padded") && strcmp(argv[1], "--storage") && strcmp(argv[1], "--system") && strcmp(argv[1], "--frames-direct") && strcmp(argv[1], "--frames-blit") && strcmp(argv[1], "--frames-layers") && strcmp(argv[1], "--frames-readback") && strcmp(argv[1], "--animation-frames") && strcmp(argv[1], "--animation-textures") && strcmp(argv[1], "--animation-packed") && strcmp(argv[1], "--animation-textures-long") && strcmp(argv[1], "--animation-effects"))) {
        fputs("usage: run-metal-check (--framebuffer-fetch|--clear-upload|--surface-reuse|--texture|--surface|--padded|--storage|--system|--frames-direct|--frames-blit|--frames-layers|--frames-readback|--animation-frames|--animation-textures|--animation-packed|--animation-textures-long|--animation-effects)\n", stderr);
        return 1;
    }
    uint32_t size = sizeof bundle;
    if (_NSGetExecutablePath(bundle, &size)) return 1;
    char *slash = strrchr(bundle, '/');
    if (!slash) return 1;
    *slash = 0;
    if (geteuid() == 0 && (setgid(501) || setuid(501))) { perror("mobile identity"); return 1; }
    environment("ACOMPAT_ROOT", "Android");
    environment("ACOMPAT_GRALLOC_HAL", "Android/vendor/lib64/hw/gralloc.rogue.so");
    environment("ACOMPAT_VULKAN_HAL", "Android/vendor/lib64/hw/vulkan.mtk.so");
    environment("HYBRIS_LINKER_DIR", "Frameworks/MappleAndroidLinker.framework");
    environment("HYBRIS_BUILD_PROP", "Android/vendor/build.prop");
    char native[PATH_MAX], vendor[PATH_MAX], hal[PATH_MAX], system[PATH_MAX], search[PATH_MAX * 4];
    path(native, sizeof native, "NativeGralloc");
    path(vendor, sizeof vendor, "Android/vendor/lib64");
    path(hal, sizeof hal, "Android/vendor/lib64/hw");
    path(system, sizeof system, "Android/system/lib64");
    snprintf(search, sizeof search, "%s:%s:%s:%s", native, vendor, hal, system);
    if (setenv("HYBRIS_LD_LIBRARY_PATH", search, 1) || setenv("ACOMPAT_DEVICE", "xnu", 1)
        || setenv("METAL2VULKAN_FLOOR", "vk11", 1) || setenv("NMB_LOG_STDERR", "1", 1)
        || unsetenv("HYBRIS_LD_PRELOAD") || unsetenv("METAL2VULKAN_FLOOR_ALLOW_PENDING")
        || unsetenv("METAL2VULKAN_FLOOR_CAPS")) { perror("graphics environment"); return 1; }
    char cache[PATH_MAX];
    if ((!strcmp(argv[1],"--framebuffer-fetch")||!strncmp(argv[1],"--frames-",9)||!strncmp(argv[1],"--animation-",12)) && setenv("SHENG_DIAG","1",1)) return 1;
    snprintf(cache, sizeof cache, "/private/var/tmp/mapple-pvr-metal-%u", geteuid());
    if (mkdir(cache, 0700) && errno != EEXIST) { perror("cache directory"); return 1; }
    char check[PATH_MAX], frontend[PATH_MAX], driver[PATH_MAX], shader[PATH_MAX];
    path(check, sizeof check, "metal-surface-check");
    path(frontend, sizeof frontend, "libMapplePVRMetal.dylib");
    path(driver, sizeof driver, "Frameworks/MappleVulkan.framework/MappleVulkan");
    path(shader, sizeof shader, "check.metallib");
    if (!strncmp(argv[1], "--animation-", 12)) {
        path(check, sizeof check, "pvr-coreanimation-check");
        const char *animation_args[] = {check, frontend, driver, cache, !strcmp(argv[1],"--animation-effects")?"--frames-effects":!strcmp(argv[1],"--animation-textures-long")?"--frames-textures-long":!strcmp(argv[1],"--animation-packed")?"--frames-packed":!strcmp(argv[1],"--animation-textures")?"--frames-textures":"--frames", NULL};
        printf("Private CoreAnimation frames as uid=%u\n", geteuid());fflush(stdout);
        execv(check, (char *const *)animation_args);perror("exec animation check");return 1;
    }
    if (!strcmp(argv[1], "--clear-upload")) {
        path(check, sizeof check, "clear-upload-check");
        const char *clear_args[] = {check, frontend, driver, cache, NULL};
        execv(check, (char *const *)clear_args);perror("exec clear upload check");return 1;
    }
    if (!strcmp(argv[1], "--framebuffer-fetch")) {
        char shader[PATH_MAX];path(shader,sizeof shader,"framebuffer-fetch.metallib");
        path(check,sizeof check,"framebuffer-fetch-check");
        const char *args[]={check,frontend,driver,cache,shader,NULL};
        execv(check,(char *const*)args);perror("exec framebuffer check");return 1;
    }
    if (!strcmp(argv[1], "--surface-reuse")) {
        path(check, sizeof check, "surface-reuse-check");
        const char *reuse_args[] = {check, frontend, driver, cache, shader, NULL};
        printf("Surface resource check as uid=%u\n", geteuid());fflush(stdout);
        execv(check, (char *const *)reuse_args);perror("exec surface resource check");return 1;
    }
    if (!strcmp(argv[1], "--system")) {
        const char *system_args[] = {check, "--devonn", "--metallib", shader, "--require-compute", NULL};
        printf("System Metal check as uid=%u\n", geteuid());fflush(stdout);
        execv(check, (char *const *)system_args);perror("exec system check");return 1;
    }
    const char *args[] = {check, "--frontend", frontend, "--loader", driver,
        "--cache", cache, "--metallib", shader, "--require-compute", NULL, NULL};
    if (!strcmp(argv[1], "--texture")) args[10] = "--texture";
    if (!strcmp(argv[1], "--padded")) args[10] = "--padded";
    if (!strcmp(argv[1], "--storage")) args[10] = "--storage";
    if (!strncmp(argv[1], "--frames-", 9)) args[10] = argv[1];
    printf("Metal check as uid=%u\n", geteuid());
    fflush(stdout);
    execv(check, (char *const *)args);
    perror("exec check");
    return 1;
}
