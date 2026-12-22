#include "storage.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void log_write(const char *fmt, ...) { (void)fmt; }
void log_debug(const char *fmt, ...) { (void)fmt; }
void log_error(const char *fmt, ...) { (void)fmt; }

static void check(const char *path, const char *expected)
{
    FILE *f = fopen(path, "rb");
    assert(f);
    char data[80] = {0};
    size_t size = strlen(expected);
    assert(fread(data, 1, sizeof(data), f) == size);
    assert(!memcmp(data, expected, size));
    assert(fclose(f) == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    char path[256], prev[256], first[256], blocker[256];
    assert(snprintf(path, sizeof(path), "%s/project.bin", argv[1]) < (int)sizeof(path));
    assert(snprintf(prev, sizeof(prev), "%s.prev", path) < (int)sizeof(prev));
    assert(snprintf(first, sizeof(first), "%s.first", path) < (int)sizeof(first));
    assert(snprintf(blocker, sizeof(blocker), "%s.tmp", prev) < (int)sizeof(blocker));

    assert(storage_write_project(path, "one", 3, false));
    check(path, "one");
    assert(storage_write_project(path, "two", 3, true));
    check(path, "two"); check(prev, "one"); check(first, "one");
    /* Saving an unchanged file must not rotate away its previous revision. */
    assert(storage_write_project(path, "two", 3, true));
    check(prev, "one");
    assert(storage_write_project(path, "three", 5, true));
    check(path, "three"); check(prev, "two"); check(first, "one");

    /* Failure while staging a backup retains BOTH earlier files. */
    assert(mkdir(blocker, 0700) == 0);
    assert(!storage_write_project(path, "four", 4, true));
    check(path, "three"); check(prev, "two");
    assert(rmdir(blocker) == 0);

    /* A recovery save must not rotate the bad primary over a good backup. */
    assert(storage_write_project(path, "recovered", 9, false));
    check(path, "recovered"); check(prev, "two"); check(first, "one");
    return 0;
}
