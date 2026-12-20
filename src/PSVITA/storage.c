#include "storage.h"
#include "log.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static bool finish(FILE *file, bool ok)
{
    if (fflush(file)) ok = false;
    if (fsync(fileno(file))) ok = false;
    if (fclose(file)) ok = false;
    return ok;
}

bool storage_write(const char *path, const void *data, size_t size)
{
    char temp[256], backup[256];
    if (snprintf(temp, sizeof(temp), "%s.tmp", path) >= (int)sizeof(temp) ||
        snprintf(backup, sizeof(backup), "%s.first", path) >= (int)sizeof(backup)) return false;
    log_debug("Stage %s bytes=%u", path, (unsigned)size);
    FILE *file = fopen(temp, "wb");
    if (!file) { log_error("Open %s errno=%d", temp, errno); return false; }
    bool ok = finish(file, fwrite(data, 1, size, file) == size);
    unsigned char buffer[4096];
    file = ok ? fopen(temp, "rb") : NULL;
    ok = ok && file;
    for (size_t at = 0; ok && at < size;) {
        size_t n = size - at < sizeof(buffer) ? size - at : sizeof(buffer);
        ok = fread(buffer, 1, n, file) == n && !memcmp(buffer, (const char *)data + at, n);
        at += n;
    }
    if (file) { if (ok && fgetc(file) != EOF) ok = false; if (fclose(file)) ok = false; }
    if (ok && access(path, F_OK) == 0 && access(backup, F_OK) != 0) {
        FILE *source = fopen(path, "rb"), *dest = fopen(backup, "wb");
        ok = source && dest;
        if (ok) {
            size_t n;
            while ((n = fread(buffer, 1, sizeof(buffer), source)))
                if (fwrite(buffer, 1, n, dest) != n) { ok = false; break; }
            if (ferror(source)) ok = false;
        }
        if (source && fclose(source)) ok = false;
        if (dest) ok = finish(dest, ok);
        if (!ok && dest) remove(backup);
    }
    if (ok && rename(temp, path)) ok = false;
    if (!ok) { log_error("Save failed: %s errno=%d; prior file retained", path, errno); remove(temp); }
    else log_write("Saved and verified %s bytes=%u", path, (unsigned)size);
    return ok;
}
