#include "game_data.h"
#include "log.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifdef __vita__
#include <psp2/appmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
static char mounted[32];
static bool attempted;
bool game_data_mount(char *message, unsigned capacity)
{
    if (mounted[0]) return true;
    if (attempted) return false;
    attempted = true;
    const char *licenses[] = {
        "ux0:patch/PCSE00789/sce_sys/package/work.bin",
        "ux0:app/PCSE00789/sce_sys/package/work.bin",
        NULL};
    int result = -1;
    for (unsigned i = 0; i < 3; ++i) {
        if (licenses[i]) {
            int fd = sceIoOpen(licenses[i], SCE_O_RDONLY, 0);
            if (fd < 0) continue;
            sceIoClose(fd);
        }
        memset(mounted, 0, sizeof(mounted));
        result = sceAppMgrGameDataMount("ux0:app/PCSE00789", "ux0:patch/PCSE00789", licenses[i], mounted);
        log_write("Decrypted game mount: license=%u result=0x%08x path=%s", i, (unsigned)result, mounted);
        if (result >= 0 && mounted[0]) return true;
    }
    mounted[0] = 0;
    /* Vita3K-style combined decrypted tree fallback. */
    FILE *probe = fopen("ux0:app/PCSE00789/package.rdp", "rb");
    if (probe) {
        fclose(probe);
        snprintf(mounted, sizeof(mounted), "ux0:app/PCSE00789");
        log_warn("Game data mount failed (0x%08x); using decrypted ux0:app/PCSE00789", (unsigned)result);
        return true;
    }
    snprintf(message, capacity,
             "Cannot open installed PCSE00789 decrypted (0x%08x). Check base/patch work.bin and see log.",
             (unsigned)result);
    return false;
}
void game_data_unmount(void)
{
    if (mounted[0] && strcmp(mounted, "ux0:app/PCSE00789") != 0) {
        int result = sceAppMgrUmount(mounted);
        log_write("Decrypted game unmount: 0x%08x", (unsigned)result);
    }
    mounted[0] = 0;
}
bool game_data_path(char *path, unsigned capacity, const char *relative)
{
    if (!mounted[0] || !relative || relative[0] == '/' || strstr(relative, "..") || strchr(relative, ':')) return false;
    unsigned n = (unsigned)strlen(mounted);
    return snprintf(path, capacity, "%s%s%s", mounted, n && mounted[n - 1] == '/' ? "" : "/", relative) < (int)capacity;
}
#else
#ifndef GAME_DATA_ROOT
#define GAME_DATA_ROOT "/storage/emulated/0/Vita3K/ux0/app/PCSE00789"
#endif
static int mounted_flag;
bool game_data_mount(char *message, unsigned capacity)
{
    (void)message; (void)capacity; mounted_flag = 1; return true;
}
void game_data_unmount(void) { mounted_flag = 0; }
bool game_data_path(char *path, unsigned capacity, const char *relative)
{
    if (!relative || relative[0] == '/' || strstr(relative, "..") || strchr(relative, ':')) return false;
    return snprintf(path, capacity, GAME_DATA_ROOT "/%s", relative) < (int)capacity;
}
#endif
bool game_data_open_read(const char *relative, FILE **out, char *opened, unsigned opened_cap)
{
    if (!game_data_mount(NULL, 0)) return false;
    char path[512];
    if (game_data_path(path, sizeof(path), relative)) {
        FILE *f = fopen(path, "rb");
        if (f) {
            if (opened) snprintf(opened, opened_cap, "%s", path);
            *out = f;
            return true;
        }
    }
#ifdef __vita__
    snprintf(path, sizeof(path), "ux0:app/PCSE00789/%s", relative);
    FILE *f = fopen(path, "rb");
    if (f) { if (opened) snprintf(opened, opened_cap, "%s", path); *out = f; return true; }
#endif
    return false;
}
