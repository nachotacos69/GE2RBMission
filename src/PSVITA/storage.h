#ifndef GE2_VITA_STORAGE_H
#define GE2_VITA_STORAGE_H
#include <stdbool.h>
#include <stddef.h>

/* Read back staged data, preserve the first file, then atomically replace. */
bool storage_write(const char *path, const void *data, size_t size);

/* As above, but rotate the prior file into a verified .prev backup only after
 * staging succeeds. Disable rotation after recovery from a backup so a broken
 * primary file cannot replace the known-good backup. */
bool storage_write_project(const char *path, const void *data, size_t size, bool rotate_previous);
#endif
