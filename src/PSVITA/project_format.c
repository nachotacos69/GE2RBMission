#include "project_format.h"
#include "vendor/miniz/miniz_tdef.h"
#include "vendor/miniz/miniz_tinfl.h"

#include <stdlib.h>
#include <string.h>

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint8_t *rb_project_pack(const void *records, uint32_t count, size_t record_size,
                         size_t *packed_size)
{
    if ((!records && count) || !record_size || !packed_size ||
        record_size > UINT32_MAX || count > UINT32_MAX / record_size)
        return NULL;
    size_t raw_size = (size_t)count * record_size;
    size_t compressed_size = 0;
    void *compressed = NULL;
    if (raw_size) {
        /* Level 6 is the balanced default: project data is highly repetitive,
         * while higher levels cost substantially more CPU for tiny gains. */
        compressed = tdefl_compress_mem_to_heap(records, raw_size, &compressed_size,
            TDEFL_WRITE_ZLIB_HEADER | TDEFL_DEFAULT_MAX_PROBES);
        if (!compressed || compressed_size > UINT32_MAX) {
            free(compressed);
            return NULL;
        }
    }
    if (compressed_size > SIZE_MAX - RB_PROJECT_HEADER_SIZE) {
        free(compressed);
        return NULL;
    }
    size_t total = RB_PROJECT_HEADER_SIZE + compressed_size;
    uint8_t *out = calloc(1, total);
    if (!out) {
        free(compressed);
        return NULL;
    }
    memcpy(out, "GE2RBD09", 8);
    out[8] = 1;                 /* project schema version */
    out[9] = 1;                 /* zlib/DEFLATE codec */
    out[10] = RB_PROJECT_HEADER_SIZE;
    put32(out + 12, count);
    put32(out + 16, (uint32_t)raw_size);
    put32(out + 20, (uint32_t)compressed_size);
    if (compressed_size) memcpy(out + RB_PROJECT_HEADER_SIZE, compressed, compressed_size);
    free(compressed);
    *packed_size = total;
    return out;
}

uint8_t *rb_project_unpack(const void *file_data, size_t file_size,
                           uint32_t expected_count, size_t expected_record_size,
                           size_t *records_size)
{
    if (!file_data || file_size < RB_PROJECT_HEADER_SIZE || !expected_record_size ||
        !records_size || expected_record_size > UINT32_MAX ||
        expected_count > UINT32_MAX / expected_record_size)
        return NULL;
    const uint8_t *in = file_data;
    if (memcmp(in, "GE2RBD09", 8) || in[8] != 1 || in[9] != 1 ||
        in[10] != RB_PROJECT_HEADER_SIZE || in[11] != 0 ||
        get32(in + 12) != expected_count)
        return NULL;
    uint32_t raw_size = get32(in + 16);
    uint32_t compressed_size = get32(in + 20);
    size_t expected_raw = (size_t)expected_count * expected_record_size;
    if (raw_size != expected_raw || compressed_size != file_size - RB_PROJECT_HEADER_SIZE)
        return NULL;
    uint8_t *out = malloc(raw_size ? raw_size : 1);
    if (!out) return NULL;
    if (!raw_size) {
        if (compressed_size) { free(out); return NULL; }
    } else {
        tinfl_decompressor decomp;
        tinfl_init(&decomp);
        size_t consumed = compressed_size, produced = raw_size;
        tinfl_status result = tinfl_decompress(&decomp,
            in + RB_PROJECT_HEADER_SIZE, &consumed, out, out, &produced,
            TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_COMPUTE_ADLER32 |
            TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if (result != TINFL_STATUS_DONE || produced != raw_size || consumed != compressed_size) {
            free(out);
            return NULL;
        }
    }
    *records_size = raw_size;
    return out;
}
