#ifndef GE2_VITA_STORAGE_H
#define GE2_VITA_STORAGE_H
#include <stdbool.h>
#include <stddef.h>

/* Read back staged data, preserve the first file, then atomically replace. */
bool storage_write(const char *path, const void *data, size_t size);
#endif
