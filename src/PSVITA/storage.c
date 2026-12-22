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

static bool matches_file(const char *path, const void *data, size_t size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    unsigned char buffer[4096];
    bool same = true;
    for (size_t at = 0; same && at < size;) {
        size_t n = size - at < sizeof(buffer) ? size - at : sizeof(buffer);
        same = fread(buffer, 1, n, f) == n && !memcmp(buffer, (const char *)data + at, n);
        at += n;
    }
    if (same) same = fgetc(f) == EOF && !ferror(f);
    if (fclose(f)) same = false;
    return same;
}

static bool copy_backup(const char *source, const char *dest)
{
    char temp[256];
    if (snprintf(temp, sizeof(temp), "%s.tmp", dest) >= (int)sizeof(temp)) return false;
    FILE *in = fopen(source, "rb");
    if (!in) return false;
    FILE *out = fopen(temp, "wb");
    if (!out) { fclose(in); return false; }
    unsigned char a[4096], b[4096];
    size_t n;
    bool ok = true;
    while ((n = fread(a, 1, sizeof(a), in)) != 0)
        if (fwrite(a, 1, n, out) != n) { ok = false; break; }
    if (ferror(in)) ok = false;
    ok = finish(out, ok);
    rewind(in);
    out = ok ? fopen(temp, "rb") : NULL;
    ok = ok && out;
    while (ok && (n = fread(a, 1, sizeof(a), in)) != 0)
        ok = fread(b, 1, n, out) == n && !memcmp(a, b, n);
    if (ferror(in)) ok = false;
    if (out) {
        if (ok) ok = fgetc(out) == EOF && !ferror(out);
        if (fclose(out)) ok = false;
    }
    if (fclose(in)) ok = false;
    if (ok && rename(temp, dest)) ok = false;
    if (!ok) remove(temp);
    return ok;
}

static bool write_impl(const char *path, const void *data, size_t size, bool rotate_previous)
{
    char temp[256], backup[256], previous[256];
    if (snprintf(temp, sizeof(temp), "%s.tmp", path) >= (int)sizeof(temp) ||
        snprintf(backup, sizeof(backup), "%s.first", path) >= (int)sizeof(backup) ||
        snprintf(previous, sizeof(previous), "%s.prev", path) >= (int)sizeof(previous)) return false;
    if (matches_file(path, data, size)) {
        log_debug("Save unchanged: %s bytes=%u", path, (unsigned)size);
        return true;
    }
    log_debug("Stage %s bytes=%u", path, (unsigned)size);
    FILE *file = fopen(temp, "wb");
    if (!file) { log_error("Open %s errno=%d", temp, errno); return false; }
    bool ok = finish(file, fwrite(data, 1, size, file) == size);
    if (ok) ok = matches_file(temp, data, size);
    if (ok && access(path, F_OK) == 0 && access(backup, F_OK) != 0) {
        ok = copy_backup(path, backup);
    }
    if (ok && rotate_previous && access(path, F_OK) == 0)
        ok = copy_backup(path, previous);
    if (ok && rename(temp, path)) ok = false;
    if (!ok) { log_error("Save failed: %s errno=%d; prior file retained", path, errno); remove(temp); }
    else log_write("Saved and verified %s bytes=%u", path, (unsigned)size);
    return ok;
}

bool storage_write(const char *path, const void *data, size_t size)
{
    return write_impl(path, data, size, false);
}

bool storage_write_project(const char *path, const void *data, size_t size, bool rotate_previous)
{
    return write_impl(path, data, size, rotate_previous);
}
