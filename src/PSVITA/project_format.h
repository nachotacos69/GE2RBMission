#ifndef GE2RB_PROJECT_FORMAT_H
#define GE2RB_PROJECT_FORMAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RB_PROJECT_HEADER_SIZE 24u

/* Format 09 stores an exact record array in one zlib/DEFLATE stream. The
 * record layout is owned by the caller so older project versions can keep
 * their existing migration path. Returned memory is heap-owned by caller. */
uint8_t *rb_project_pack(const void *records, uint32_t count, size_t record_size,
                         size_t *packed_size);
uint8_t *rb_project_unpack(const void *file_data, size_t file_size,
                           uint32_t expected_count, size_t expected_record_size,
                           size_t *records_size);

#endif
