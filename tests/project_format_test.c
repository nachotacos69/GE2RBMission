#include "project_format.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

int main(int argc, char **argv)
{
    uint8_t records[3][4096];
    memset(records, 0, sizeof(records));
    memcpy(records[0], "mission draft title", 19);
    memcpy(records[1], "another mission title", 21);
    memcpy(records[2], "third mission title", 19);

    size_t packed_size = 0;
    uint8_t *packed = rb_project_pack(records, 3, sizeof(records[0]), &packed_size);
    assert(packed && packed_size < 3 * sizeof(records[0]));
    assert(!memcmp(packed, "GE2RBD09", 8));
    assert(packed[9] == 1 && packed[10] == RB_PROJECT_HEADER_SIZE);

    size_t raw_size = 0;
    uint8_t *decoded = rb_project_unpack(packed, packed_size, 3,
                                         sizeof(records[0]), &raw_size);
    assert(decoded && raw_size == sizeof(records));
    assert(!memcmp(decoded, records, sizeof(records)));
    free(decoded);

    assert(!rb_project_unpack(packed, packed_size, 2, sizeof(records[0]), &raw_size));
    uint8_t saved = packed[packed_size - 1];
    packed[packed_size - 1] ^= 0x40;
    assert(!rb_project_unpack(packed, packed_size, 3, sizeof(records[0]), &raw_size));
    packed[packed_size - 1] = saved;
    for (size_t len = 0; len < packed_size; ++len)
        assert(!rb_project_unpack(packed, len, 3, sizeof(records[0]), &raw_size));
    for (unsigned i = 0; i < RB_PROJECT_HEADER_SIZE; ++i) {
        packed[i] ^= 0x80;
        assert(!rb_project_unpack(packed, packed_size, 3, sizeof(records[0]), &raw_size));
        packed[i] ^= 0x80;
    }
    assert(!rb_project_unpack(packed, packed_size, UINT32_MAX, SIZE_MAX, &raw_size));
    /* Appending bytes inside the declared payload must not be accepted as
     * a second stream or ignored trailing garbage. */
    uint8_t *extra = malloc(packed_size + 1);
    assert(extra);
    memcpy(extra, packed, packed_size);
    extra[packed_size] = 42;
    put32(extra + 20, (uint32_t)(packed_size + 1 - RB_PROJECT_HEADER_SIZE));
    assert(!rb_project_unpack(extra, packed_size + 1, 3, sizeof(records[0]), &raw_size));
    free(extra);
    free(packed);

    packed = rb_project_pack(NULL, 0, sizeof(records[0]), &packed_size);
    assert(packed && packed_size == RB_PROJECT_HEADER_SIZE);
    decoded = rb_project_unpack(packed, packed_size, 0, sizeof(records[0]), &raw_size);
    assert(decoded && raw_size == 0);
    free(decoded);
    free(packed);

    /* Maximum-sized editor project, including unused capacity and arbitrary
     * bytes, not just hand-picked ASCII strings. */
    size_t record_size = 43108;
    uint8_t *many = malloc(64 * record_size);
    assert(many);
    uint32_t state = 123;
    for (size_t i = 0; i < 64 * record_size; ++i) {
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        many[i] = (uint8_t)state;
    }
    packed = rb_project_pack(many, 64, record_size, &packed_size);
    assert(packed);
    decoded = rb_project_unpack(packed, packed_size, 64, record_size, &raw_size);
    assert(decoded && raw_size == 64 * record_size && !memcmp(decoded, many, raw_size));
    free(decoded); free(packed); free(many);
    if (argc == 2) {
        FILE *f = fopen(argv[1], "rb");
        assert(f && !fseek(f, 0, SEEK_END));
        long size = ftell(f);
        assert(size >= 16);
        rewind(f);
        uint8_t *old = malloc((size_t)size);
        assert(old && fread(old, 1, (size_t)size, f) == (size_t)size);
        assert(!fclose(f) && !memcmp(old, "GE2RBD08", 8));
        uint32_t count = (uint32_t)old[12] | (uint32_t)old[13] << 8 |
                         (uint32_t)old[14] << 16 | (uint32_t)old[15] << 24;
        assert(count && ((size_t)size - 16) % count == 0);
        record_size = ((size_t)size - 16) / count;
        packed = rb_project_pack(old + 16, count, record_size, &packed_size);
        assert(packed);
        decoded = rb_project_unpack(packed, packed_size, count, record_size, &raw_size);
        assert(decoded && raw_size == (size_t)size - 16 && !memcmp(decoded, old + 16, raw_size));
        printf("Supplied project: %ld -> %zu bytes (lossless)\n", size, packed_size);
        free(old); free(packed); free(decoded);
    }
    return 0;
}
