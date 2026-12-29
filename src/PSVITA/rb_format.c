#include "rb_format.h"
#include "log.h"
#include "vendor/miniz/miniz.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const uint16_t rb_string_offsets[RB_STR_FIELDS] = {0x124, 0x128, 0x12c, 0x130, 0x134};
const uint16_t rb_string_caps[RB_STR_FIELDS] = {64, 800, 80, 80, 80};
const char *const rb_string_names[RB_STR_FIELDS] = {
    "Mission title", "Mission briefing", "Field name", "Objective label", "Context label"};

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* ---------------- MD5 (RFC 1321) ---------------- */
typedef struct { uint32_t a, b, c, d; uint64_t bytes; uint8_t buf[64]; } Md5;
static uint32_t rol(uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); }
static void md5_block(Md5 *m, const uint8_t *p)
{
    static const uint32_t K[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
    static const uint8_t S[64] = {
        7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
        5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
        6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
    uint32_t M[16];
    for (int i = 0; i < 16; ++i) M[i] = rd32(p + i * 4);
    uint32_t a = m->a, b = m->b, c = m->c, d = m->d;
    for (int i = 0; i < 64; ++i) {
        uint32_t f, g;
        if (i < 16) { f = (b & c) | (~b & d); g = (uint32_t)i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (uint32_t)(5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d; g = (uint32_t)(3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = (uint32_t)(7 * i) & 15; }
        uint32_t tmp = d; d = c; c = b;
        b = b + rol(a + f + K[i] + M[g], S[i]); a = tmp;
    }
    m->a += a; m->b += b; m->c += c; m->d += d;
}
static void md5_init(Md5 *m) { m->a = 0x67452301; m->b = 0xefcdab89; m->c = 0x98badcfe; m->d = 0x10325476; m->bytes = 0; }
static void md5_update(Md5 *m, const uint8_t *p, size_t n)
{
    size_t used = (size_t)(m->bytes & 63);
    m->bytes += n;
    if (used) {
        size_t take = 64 - used; if (take > n) take = n;
        memcpy(m->buf + used, p, take); p += take; n -= take; used += take;
        if (used == 64) { md5_block(m, m->buf); used = 0; }
    }
    while (n >= 64) { md5_block(m, p); p += 64; n -= 64; }
    if (n) memcpy(m->buf, p, n);
}
static void md5_finish(Md5 *m, uint8_t out[16])
{
    uint64_t bits = m->bytes * 8;
    size_t used = (size_t)(m->bytes & 63);
    uint8_t pad[128]; memset(pad, 0, sizeof(pad)); pad[0] = 0x80;
    size_t padlen = used < 56 ? 56 - used : 120 - used;
    for (int i = 0; i < 8; ++i) pad[padlen + i] = (uint8_t)(bits >> (8 * i));
    md5_update(m, pad, padlen + 8);
    uint32_t v[4] = {m->a, m->b, m->c, m->d};
    for (int i = 0; i < 4; ++i) wr32(out + i * 4, v[i]);
}
static void md5_bytes(const uint8_t *p, size_t n, uint8_t out[16])
{
    Md5 m; md5_init(&m); md5_update(&m, p, n); md5_finish(&m, out);
}

/* ---------------- blz4 ---------------- */
bool rb_blz4_is(const uint8_t *src, size_t size)
{
    return size >= 32 && !memcmp(src, "blz4", 4);
}
uint8_t *rb_blz4_decode(const uint8_t *src, size_t src_size, size_t expected)
{
    if (!rb_blz4_is(src, src_size)) return NULL;
    int32_t esize = (int32_t)rd32(src + 4);
    if (esize <= 0 || (expected && (size_t)esize != expected)) return NULL;
    const uint8_t *chunk[256]; uint16_t clen[256]; unsigned n = 0;
    size_t at = 32;
    while (at < src_size) {
        if (n >= 256 || at + 2 > src_size) return NULL;
        uint16_t len = rd16(src + at); at += 2;
        if (!len || at + len > src_size) return NULL;
        chunk[n] = src + at; clen[n] = len; ++n; at += len;
    }
    if (!n) return NULL;
    uint8_t *out = malloc((size_t)esize);
    if (!out) return NULL;
    size_t done = 0;
    for (unsigned k = 1; k <= n; ++k) {
        unsigned idx = k % n;
        /* Inflate straight into the bounded final buffer: avoid a growing
         * temporary heap allocation and copy for every compressed block. */
        size_t got = tinfl_decompress_mem_to_mem(out + done, (size_t)esize - done,
            chunk[idx], clen[idx], TINFL_FLAG_PARSE_ZLIB_HEADER);
        if (got == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED) { free(out); return NULL; }
        done += got;
    }
    if (done != (size_t)esize) { free(out); return NULL; }
    uint8_t digest[16]; md5_bytes(out, done, digest);
    if (memcmp(digest, src + 16, 16)) { free(out); return NULL; }
    return out;
}
uint8_t *rb_blz4_encode(const uint8_t *src, size_t src_size, size_t *out_size)
{
    if (!src_size) return NULL;
    size_t first = src_size % 0x10000u; if (!first) first = 0x10000u;
    size_t count = (src_size - first) / 0x10000u + 1;
    uint8_t **parts = calloc(count, sizeof(*parts));
    size_t *plen = calloc(count, sizeof(*plen));
    if (!parts || !plen || count > 256) { free(parts); free(plen); return NULL; }
    int ok = 1;
    for (size_t logical = 0; logical < count && ok; ++logical) {
        size_t start = logical ? first + (logical - 1) * 0x10000u : 0;
        size_t n = logical ? 0x10000u : first;
        size_t clen = 0;
        parts[logical] = tdefl_compress_mem_to_heap(src + start, n, &clen,
            TDEFL_WRITE_ZLIB_HEADER | TDEFL_DEFAULT_MAX_PROBES);
        if (!parts[logical] || clen > 65535) ok = 0;
        plen[logical] = clen;
    }
    if (!ok) {
        for (size_t i = 0; i < count; ++i) free(parts[i]);
        free(parts); free(plen); return NULL;
    }
    size_t total = 32;
    for (size_t i = 0; i < count; ++i) total += 2 + plen[i];
    uint8_t *out = malloc(total);
    if (!out) { for (size_t i = 0; i < count; ++i) free(parts[i]); free(parts); free(plen); return NULL; }
    memset(out, 0, 32);
    memcpy(out, "blz4", 4);
    wr32(out + 4, (uint32_t)src_size);
    md5_bytes(src, src_size, out + 16);
    size_t at = 32;
    for (size_t k = 0; k < count; ++k) {
        size_t logical = (k + count - 1) % count; /* stored [last, first, middle...] */
        wr16(out + at, (uint16_t)plen[logical]); at += 2;
        memcpy(out + at, parts[logical], plen[logical]); at += plen[logical];
        free(parts[logical]);
    }
    free(parts); free(plen);
    if (out_size) *out_size = total;
    return out;
}

/* ---------------- Pres in-memory reader ---------------- */
static uint32_t table_for_lang(const RbRes *res, uint32_t lang)
{
    if (res->shared) return 0;
    return lang < res->stored_tables ? lang : lang % res->stored_tables;
}
bool rb_res_parse(uint8_t *data, size_t size, RbRes *out)
{
    if (!data || size < 0x40 || memcmp(data, "Pres", 4)) return false;
    memset(out, 0, sizeof(*out));
    out->data = data; out->size = size;
    out->total_languages = rd32(data + 0x0c);
    out->data_start = rd32(data + 0x10);
    out->link_loc = rd32(data + 0x14);
    out->link_size = rd32(data + 0x18);
    out->stored_tables = rd32(data + 0x1c);
    if (out->total_languages < 1 || out->total_languages > 6 ||
        out->stored_tables < 1 || out->stored_tables > 6 || out->data_start > size) return false;
    if (out->stored_tables == 1) {
        out->shared = true;
        out->table_off[0] = 0x20;
        out->table_size[0] = out->data_start > 0x20 ? out->data_start - 0x20 : 0;
        if (out->table_off[0] + 0x40 > size) return false;
    } else {
        if (0x20 + out->stored_tables * 8 > out->data_start) return false;
        for (uint32_t i = 0; i < out->stored_tables; ++i) {
            out->table_off[i] = rd32(data + 0x20 + i * 8);
            out->table_size[i] = rd32(data + 0x24 + i * 8);
            if (!out->table_off[i] || out->table_size[i] < 0x40 ||
                out->table_off[i] + 0x40 > out->data_start || out->table_size[i] > out->data_start) return false;
        }
    }
    return true;
}
static bool read_name(const RbRes *res, uint32_t names_ptr, uint32_t parts, uint32_t part,
                      char *out, size_t cap)
{
    out[0] = 0;
    if (part >= parts || part >= 16 || names_ptr + (part + 1) * 4 > res->data_start) return false;
    uint32_t ptr = rd32(res->data + names_ptr + part * 4);
    if (ptr >= res->data_start) return false;
    uint32_t end = ptr;
    while (end < res->data_start && res->data[end]) ++end;
    if (end >= res->data_start) return false;
    size_t n = end - ptr;
    if (n >= cap) n = cap - 1;
    memcpy(out, res->data + ptr, n); out[n] = 0;
    return true;
}
static bool entry_label(const RbRes *res, uint32_t toc_off, char *out, size_t cap)
{
    uint32_t names_ptr = rd32(res->data + toc_off + 8);
    uint32_t parts = rd32(res->data + toc_off + 12);
    char a[128], b[128];
    if (!read_name(res, names_ptr, parts, 0, a, sizeof(a))) return false;
    if (parts >= 2) {
        if (!read_name(res, names_ptr, parts, 1, b, sizeof(b))) return false;
        snprintf(out, cap, "%s.%s", a, b);
    } else snprintf(out, cap, "%s", a);
    return true;
}
static bool find_match(const RbRes *res, uint32_t lang, int group, const char *pattern, int mode, RbEntry *out)
{
    uint32_t ti = table_for_lang(res, lang);
    if (ti >= res->stored_tables) return false;
    uint32_t base = res->table_off[ti];
    if (base + 0x40 > res->data_start) return false;
    int g0 = group < 0 ? 0 : group, g1 = group < 0 ? 7 : group;
    for (int g = g0; g <= g1; ++g) {
        uint32_t dir = rd32(res->data + base + g * 8);
        uint32_t count = rd32(res->data + base + g * 8 + 4);
        for (uint32_t slot = 0; slot < count; ++slot) {
            uint32_t toc = dir + slot * 32;
            if (toc + 32 > res->data_start) return false;
            char name[160];
            if (!entry_label(res, toc, name, sizeof(name))) continue;
            bool hit = mode == 0 ? !strcmp(name, pattern) :
                       mode == 1 ? !strncmp(name, pattern, strlen(pattern)) :
                       (strlen(name) >= strlen(pattern) && !strcmp(name + strlen(name) - strlen(pattern), pattern));
            if (hit) {
                if (out) {
                    memset(out, 0, sizeof(*out));
                    out->toc_off = toc; out->group = (uint32_t)g; out->slot = slot; out->table_index = ti;
                    out->location = rd32(res->data + toc); out->units = rd32(res->data + toc + 4);
                    out->names_ptr = rd32(res->data + toc + 8); out->parts = rd32(res->data + toc + 12);
                    out->expanded = rd32(res->data + toc + 28);
                }
                return true;
            }
        }
    }
    return false;
}
bool rb_res_find(const RbRes *res, uint32_t lang, int group, const char *label, RbEntry *out)
{
    return find_match(res, lang, group, label, 0, out);
}
bool rb_res_find_prefix(const RbRes *res, uint32_t lang, int group, const char *prefix, RbEntry *out)
{
    return find_match(res, lang, group, prefix, 1, out);
}
bool rb_res_find_endswith(const RbRes *res, uint32_t lang, int group, const char *suffix, RbEntry *out)
{
    return find_match(res, lang, group, suffix, 2, out);
}
bool rb_res_get_entry(const RbRes *res, uint32_t lang, int group, uint32_t slot, RbEntry *out)
{
    uint32_t ti = table_for_lang(res, lang);
    if (ti >= res->stored_tables || group < 0 || group > 7) return false;
    uint32_t base = res->table_off[ti];
    if (base + 0x40 > res->data_start) return false;
    uint32_t dir = rd32(res->data + base + (uint32_t)group * 8);
    uint32_t count = rd32(res->data + base + (uint32_t)group * 8 + 4);
    if (slot >= count) return false;
    uint32_t toc = dir + slot * 32;
    if (toc + 32 > res->data_start) return false;
    if (out) {
        memset(out, 0, sizeof(*out));
        out->toc_off = toc; out->group = (uint32_t)group; out->slot = slot; out->table_index = ti;
        out->location = rd32(res->data + toc); out->units = rd32(res->data + toc + 4);
        out->names_ptr = rd32(res->data + toc + 8); out->parts = rd32(res->data + toc + 12);
        out->expanded = rd32(res->data + toc + 28);
    }
    return true;
}
bool rb_res_label(const RbRes *res, const RbEntry *entry, char *out, size_t cap)
{
    return entry_label(res, entry->toc_off, out, cap);
}
bool rb_res_patch(uint8_t *data, const RbEntry *entry, uint32_t location, uint32_t units, uint32_t expanded)
{
    uint32_t loc = (rd32(data + entry->toc_off) & 0xF0000000u) | (location & 0x0FFFFFFFu);
    if ((location >> 28) != 0) loc = location;
    wr32(data + entry->toc_off, loc);
    wr32(data + entry->toc_off + 4, units);
    wr32(data + entry->toc_off + 28, expanded);
    return true;
}
bool rb_res_patch_all(uint8_t *data, const RbRes *res, int group, const char *label,
                      uint32_t location, uint32_t units, uint32_t expanded)
{
    bool any = false;
    for (uint32_t lang = 0; lang < res->total_languages; ++lang) {
        RbEntry e;
        if (!rb_res_find(res, lang, group, label, &e)) continue;
        /* Avoid double-patching a shared table. */
        if (res->shared && lang > 0) break;
        rb_res_patch(data, &e, location, units, expanded);
        any = true;
    }
    return any;
}
bool rb_res_patch_slot_all(uint8_t *data, const RbRes *res, int group, uint32_t slot,
                           uint32_t location, uint32_t units, uint32_t expanded)
{
    bool any = false;
    uint32_t tables = res->shared ? 1 : res->stored_tables;
    for (uint32_t l = 0; l < tables; ++l) {
        RbEntry e;
        if (!rb_res_get_entry(res, l, group, slot, &e)) continue;
        rb_res_patch(data, &e, location, units, expanded);
        any = true;
    }
    return any;
}
bool rb_res_rename_slot_all(uint8_t *data, const RbRes *res, int group, uint32_t slot,
                            const char *new_name, char *error, size_t error_cap)
{
    if (!new_name || !rb_res_get_entry(res, 0, group, slot, NULL)) {
        snprintf(error, error_cap, "Invalid resource slot %u:%u", (unsigned)group, (unsigned)slot);
        return false;
    }
    size_t new_len = strlen(new_name);
    uint32_t tables = res->shared ? 1 : res->stored_tables;
    bool any = false;
    for (uint32_t l = 0; l < tables; ++l) {
        RbEntry e;
        if (!rb_res_get_entry(res, l, group, slot, &e)) continue;
        if (!e.parts || e.names_ptr + 4 > res->data_start) continue;
        uint32_t ptr = rd32(res->data + e.names_ptr);
        if (ptr >= res->data_start) continue;
        size_t old_len = 0;
        while (ptr + old_len < res->data_start && data[ptr + old_len]) ++old_len;
        if (ptr + old_len >= res->data_start) continue;
        if (new_len > old_len) {
            snprintf(error, error_cap, "New resource name is longer than slot buffer (%s)",
                     new_name);
            return false;
        }
        memcpy(data + ptr, new_name, new_len);
        memset(data + ptr + new_len, 0, old_len - new_len + 1);
        any = true;
    }
    if (!any) snprintf(error, error_cap, "No resource name slot found to rename");
    return any;
}
bool rb_res_rename_label(uint8_t *data, const RbRes *res, const char *old_label,
                         const char *new_label, char *error, size_t error_cap)
{
    if (!data || !res || !old_label || !new_label) return false;
    const char *od = strrchr(old_label, '.');
    const char *nd = strrchr(new_label, '.');
    if (!od || !nd) return rb_res_rewrite_names(data, res, old_label, new_label, error, error_cap);
    size_t oa = (size_t)(od - old_label), ob = strlen(od + 1);
    size_t na = (size_t)(nd - new_label), nb = strlen(nd + 1);
    if (na > oa || nb > ob) {
        snprintf(error, error_cap, "Replacement resource label is too long");
        return false;
    }
    uint32_t tables = res->shared ? 1 : res->stored_tables;
    bool changed = false;
    for (uint32_t ti = 0; ti < tables; ++ti) {
        uint32_t base = res->table_off[ti];
        if (base + 0x40 > res->data_start) continue;
        for (int g = 0; g < 8; ++g) {
            uint32_t dir = rd32(res->data + base + (uint32_t)g * 8);
            uint32_t count = rd32(res->data + base + (uint32_t)g * 8 + 4);
            for (uint32_t slot = 0; slot < count; ++slot) {
                uint32_t toc = dir + slot * 32;
                if (toc + 32 > res->data_start) continue;
                uint32_t names_ptr = rd32(res->data + toc + 8);
                uint32_t parts = rd32(res->data + toc + 12);
                if (parts < 2 || names_ptr + 8 > res->data_start) continue;
                uint32_t ptrs[2] = { rd32(res->data + names_ptr),
                                     rd32(res->data + names_ptr + 4) };
                if (ptrs[0] >= res->data_start || ptrs[1] >= res->data_start) continue;
                size_t lens[2] = {0, 0};
                for (int k = 0; k < 2; ++k) {
                    while (ptrs[k] + lens[k] < res->data_start &&
                           data[ptrs[k] + lens[k]]) ++lens[k];
                    if (ptrs[k] + lens[k] >= res->data_start) { lens[k] = (size_t)-1; break; }
                }
                if (lens[0] == (size_t)-1 || lens[1] == (size_t)-1) continue;
                if (lens[0] != oa || lens[1] != ob ||
                    memcmp(data + ptrs[0], old_label, oa) ||
                    memcmp(data + ptrs[1], od + 1, ob)) continue;
                size_t old_cap[2] = {lens[0], lens[1]};
                const char *ns[2] = { new_label, nd + 1 };
                size_t nl[2] = { na, nb };
                for (int k = 0; k < 2; ++k) {
                    memcpy(data + ptrs[k], ns[k], nl[k]);
                    memset(data + ptrs[k] + nl[k], 0, old_cap[k] - nl[k] + 1);
                }
                changed = true;
                if (res->shared) break;
            }
        }
        if (res->shared && changed) break;
    }
    if (!changed) {
        snprintf(error, error_cap, "Resource label not found in module directory");
        return false;
    }
    return true;
}
bool rb_res_rewrite_names(uint8_t *data, const RbRes *res, const char *old_text,
                          const char *new_text, char *error, size_t error_cap)
{
    size_t old_len = strlen(old_text), new_len = strlen(new_text);
    if (!old_len || new_len > old_len) {
        snprintf(error, error_cap, "Replacement resource identifier is too long");
        return false;
    }
    uint32_t tables = res->shared ? 1 : res->stored_tables;
    bool changed = false;
    for (uint32_t ti = 0; ti < tables; ++ti) {
        uint32_t base = res->table_off[ti];
        if (base + 0x40 > res->data_start) continue;
        for (int g = 0; g < 8; ++g) {
            uint32_t dir = rd32(res->data + base + (uint32_t)g * 8);
            uint32_t count = rd32(res->data + base + (uint32_t)g * 8 + 4);
            for (uint32_t slot = 0; slot < count; ++slot) {
                uint32_t toc = dir + slot * 32;
                if (toc + 32 > res->data_start) continue;
                uint32_t names_ptr = rd32(res->data + toc + 8);
                uint32_t parts = rd32(res->data + toc + 12);
                for (uint32_t k = 0; k < parts && k < 16; ++k) {
                    if (names_ptr + (k + 1) * 4 > res->data_start) break;
                    uint32_t ptr = rd32(res->data + names_ptr + k * 4);
                    if (ptr >= res->data_start) continue;
                    size_t cap = 0;
                    while (ptr + cap < res->data_start && data[ptr + cap]) ++cap;
                    if (ptr + cap >= res->data_start) continue;
                    /* Check current contents so a shared/rewritten string is not touched twice. */
                    bool found = false;
                    for (size_t i = 0; i + old_len <= cap; ++i)
                        if (!memcmp(data + ptr + i, old_text, old_len)) { found = true; break; }
                    if (!found) continue;
                    char replaced[1024];
                    size_t out = 0;
                    for (size_t i = 0; i < cap;) {
                        if (i + old_len <= cap && !memcmp(data + ptr + i, old_text, old_len)) {
                            if (out + new_len >= sizeof(replaced)) {
                                snprintf(error, error_cap, "Rewritten resource name is too long");
                                return false;
                            }
                            memcpy(replaced + out, new_text, new_len); out += new_len; i += old_len;
                        } else {
                            if (out + 1 >= sizeof(replaced)) {
                                snprintf(error, error_cap, "Rewritten resource name is too long");
                                return false;
                            }
                            replaced[out++] = (char)data[ptr + i]; ++i;
                        }
                    }
                    if (out > cap) {
                        snprintf(error, error_cap, "Rewritten resource name exceeds buffer");
                        return false;
                    }
                    memcpy(data + ptr, replaced, out);
                    memset(data + ptr + out, 0, cap - out + 1);
                    changed = true;
                }
            }
        }
        if (res->shared) break;
    }
    (void)changed;
    return true;
}
uint8_t *rb_res_read_inline(const RbRes *res, const RbEntry *entry, size_t *out_size)
{
    uint32_t tag = entry->location >> 28;
    if (tag != 12 && tag != 13 && tag != 11) return NULL;
    uint32_t rel = entry->location & 0x0FFFFFFFu;
    uint32_t stored = entry->group == 5 ? entry->units * 4u : entry->units;
    if (rel > res->size || stored > res->size - rel) return NULL;
    const uint8_t *src = res->data + rel;
    if (rb_blz4_is(src, stored)) {
        uint8_t *dec = rb_blz4_decode(src, stored, entry->expanded);
        if (!dec) return NULL;
        if (out_size) *out_size = entry->expanded;
        return dec;
    }
    uint8_t *copy = malloc(stored ? stored : 1);
    if (!copy) return NULL;
    if (stored) memcpy(copy, src, stored);
    if (out_size) *out_size = stored;
    return copy;
}

/* ---------------- KST ---------------- */
bool rb_kst_parse(uint8_t *data, size_t size, RbKst *out)
{
    if (!data || size < 32 || memcmp(data, "kst1", 4)) return false;
    memset(out, 0, sizeof(*out));
    out->data = data; out->size = size;
    out->stride = rd32(data + 8); out->count = rd32(data + 12);
    out->bm_off = rd32(data + 16); out->rows_off = rd32(data + 20);
    if (out->stride < 2 || out->stride > 4096 || out->bm_off < 24 ||
        out->bm_off + 8 > out->rows_off || out->rows_off > size) return false;
    out->pages = rd32(data + out->bm_off); out->max_id = rd32(data + out->bm_off + 4);
    if (out->pages < 1 || out->pages > 256 || out->max_id > 65535 ||
        out->bm_off + 8 + out->pages * 36 > out->rows_off) return false;
    if ((uint64_t)out->rows_off + (uint64_t)out->count * out->stride > size) return false;
    return true;
}
static bool kst_rank(const RbKst *kst, uint16_t id, uint32_t *rank_out)
{
    if (id > kst->max_id) return false;
    uint32_t page = id >> 8, within = id & 255;
    if (page >= kst->pages) return false;
    const uint8_t *p = kst->data + kst->bm_off + 8 + page * 36;
    uint32_t first = rd32(p);
    uint32_t word = within >> 5, bitpos = 31 - (within & 31);
    const uint8_t *masks = p + 4;
    uint32_t m = rd32(masks + word * 4);
    if (!(m & (1u << bitpos))) return false;
    uint32_t rank = first;
    for (uint32_t w = 0; w < word; ++w) rank += (uint32_t)__builtin_popcount(rd32(masks + w * 4));
    if (bitpos < 31) rank += (uint32_t)__builtin_popcount(m >> (bitpos + 1));
    *rank_out = rank;
    return true;
}
bool rb_kst_row(const RbKst *kst, uint16_t id, const uint8_t **row, uint32_t *rank)
{
    uint32_t r;
    if (!kst_rank(kst, id, &r) || r >= kst->count) return false;
    const uint8_t *p = kst->data + kst->rows_off + (size_t)r * kst->stride;
    if (rd16(p) != id) return false;
    if (row) *row = p;
    if (rank) *rank = r;
    return true;
}
const char *rb_kst_text(const RbKst *kst, uint16_t id, uint32_t field_off,
                        char *scratch, size_t scratch_size)
{
    const uint8_t *row;
    if (!scratch || scratch_size < 2) return "";
    scratch[0] = 0;
    if (!rb_kst_row(kst, id, &row, NULL)) return scratch;
    uint32_t ptr = rd32(row + field_off);
    if (ptr + 2 > kst->size) return scratch;
    uint16_t n = rd16(kst->data + ptr);
    if (ptr + 2 + n > kst->size) return scratch;
    size_t copy = n < scratch_size - 1 ? n : scratch_size - 1;
    memcpy(scratch, kst->data + ptr + 2, copy);
    scratch[copy] = 0;
    return scratch;
}

typedef struct { uint8_t *data; size_t size, cap; } Buf;
static bool buf_reserve(Buf *b, size_t extra)
{
    if (b->size + extra <= b->cap) return true;
    size_t cap = b->cap ? b->cap * 2 : 4096;
    while (cap < b->size + extra) cap *= 2;
    uint8_t *p = realloc(b->data, cap);
    if (!p) return false;
    b->data = p; b->cap = cap;
    return true;
}
static bool buf_append(Buf *b, const void *p, size_t n)
{
    if (!buf_reserve(b, n)) return false;
    memcpy(b->data + b->size, p, n); b->size += n; return true;
}
static bool buf_u16(Buf *b, uint16_t v) { uint8_t p[2]; wr16(p, v); return buf_append(b, p, 2); }
static bool buf_pad16(Buf *b) { while (b->size & 15) { uint8_t z = 0; if (!buf_append(b, &z, 1)) return false; } return true; }

static int collect_ids(const RbKst *kst, uint16_t *ids, int cap)
{
    int n = 0;
    for (uint32_t page = 0; page < kst->pages; ++page) {
        const uint8_t *p = kst->data + kst->bm_off + 8 + page * 36;
        const uint8_t *masks = p + 4;
        for (uint32_t w = 0; w < 8; ++w) {
            uint32_t m = rd32(masks + w * 4);
            for (int bit = 31; bit >= 0; --bit) {
                if (m & (1u << bit)) {
                    uint16_t id = (uint16_t)(page * 256 + w * 32 + (31 - bit));
                    if (n < cap) ids[n++] = id;
                }
            }
        }
    }
    return n;
}
static int cmp_u16(const void *a, const void *b)
{
    uint16_t x = *(const uint16_t *)a, y = *(const uint16_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}
static const RbEdit *find_edit(const RbEdit *edits, unsigned count, uint16_t id)
{
    for (unsigned i = 0; i < count; ++i) if (edits[i].id == id) return edits + i;
    return NULL;
}
static const uint16_t var_offsets[7] = {0x11c, 0x120, 0x124, 0x128, 0x12c, 0x130, 0x134};
static const uint32_t var_units[7] = {2, 2, 1, 1, 1, 1, 1};

/* Editor-built custom missions use type 2 / variant 4 / category 7. Linked
 * Survival phases use category 249 (256 - 7), flag 1 and no further phases.
 * Stock category-249 phases use type 3, so retain the type/variant guard.
 * Match signatures rather than ID ranges to also discard legacy clone IDs
 * left in an active input tree by an earlier build. */
bool rb_kst_row_is_custom_clone(const RbKst *kst, uint16_t id)
{
    const uint8_t *row = NULL;
    if (!kst || kst->stride != 312 || id > kst->max_id || !rb_kst_row(kst, id, &row, NULL)) return false;
    if (row[4] != 2 || row[5] != 4) return false;
    uint16_t category = rd16(row + 0xf0);
    return category == 7 || (category == 249 && row[0x112] == 1 && rd16(row + 0x110) == 0);
}
/* PCSE00789 stores a story-mission version and a free-mission version for
 * many missions in the same module slot (for example 560/20560 and
 * 31298/21298).  Free-mission rows live in the 20000..29999 range with
 * +0xea == 0; story rows live below 10000 or at 30000+ and carry story flags
 * (+0x0a = 0xFF on base story rows), story scenario pointers (+0xcc) and
 * story-localized briefings.  Always resolve clone defaults/strings against
 * the free row, preferring the exact same module index (+0xe0). */
static bool kst_row_is_free(uint16_t id, const uint8_t *row)
{
    return id >= 20000 && id < 30000 && row && row[0xea] == 0;
}
uint16_t rb_kst_free_reference_id(const RbKst *kst, uint16_t donor_id)
{
    if (!kst || !donor_id) return 0;
    const uint8_t *drow = NULL;
    if (!rb_kst_row(kst, donor_id, &drow, NULL)) return 0;
    uint16_t dmod = rd16(drow + 0xe0);
    uint16_t dcat = rd16(drow + 0xf0);
    uint8_t dtype = drow[4], dvar = drow[5], dfield = drow[7];
    uint16_t best = 0;
    int best_score = 0;
    for (uint32_t r = 0; r < kst->count; ++r) {
        const uint8_t *row = kst->data + kst->rows_off + (size_t)r * kst->stride;
        uint16_t id = rd16(row);
        if (id == donor_id || !kst_row_is_free(id, row)) continue;
        int score = 0;
        if (rd16(row + 0xe0) == dmod) score += 1000;
        uint16_t cat = rd16(row + 0xf0);
        if (row[7] == dfield && cat == dcat && row[4] == dtype && row[5] == dvar) score += 100;
        else if (row[7] == dfield && cat == dcat) score += 50;
        else if (row[7] == dfield) score += 10;
        if (row[0x0a] == 0) score += 5;
        if (score > best_score) { best_score = score; best = id; }
    }
    return best;
}
bool rb_kst_build(const RbKst orig[RB_LOCALES], const RbEdit *edits, unsigned edit_count,
                  const uint16_t *clone_module_refs, const uint16_t *lsd_device_overrides,
                  uint8_t *out[RB_LOCALES], size_t out_size[RB_LOCALES],
                  char *error, size_t error_cap)
{
    /* Intern identical length-prefixed pool blocks, as stock KST tables do.
     * This is byte equality, not text normalization: all locale bytes and
     * NPC pair flags remain exactly unchanged. */
    typedef struct { uint32_t hash, offset, size; } PoolBlock;
    PoolBlock *pool_blocks = NULL;
    memset(out, 0, sizeof(uint8_t *) * RB_LOCALES);
    memset(out_size, 0, sizeof(size_t) * RB_LOCALES);
    if (orig[0].stride != 312) { snprintf(error, error_cap, "Unexpected mission KST stride"); return false; }
    uint16_t raw_ids[1024], ids[1024];
    int raw_n = collect_ids(&orig[0], raw_ids, 1024), n = 0;
    for (int i = 0; i < raw_n; ++i)
        if (!rb_kst_row_is_custom_clone(&orig[0], raw_ids[i])) ids[n++] = raw_ids[i];
    if (n <= 0) { snprintf(error, error_cap, "Empty stock mission KST"); return false; }
    /* Mission Order's sort key (+0xe2) and the save-data clear flag (+0x16)
     * are unique per mission.  New clones are placed after the last stock
     * mission index instead of duplicating their donor's keys. */
    uint32_t max_order = 0, max_clear = 0;
    for (int i = 0; i < n; ++i) {
        const uint8_t *row = NULL;
        if (!rb_kst_row(&orig[0], ids[i], &row, NULL)) continue;
        uint32_t o = rd16(row + 0xe2), c = rd16(row + 0x16);
        if (o > max_order) max_order = o;
        if (c > max_clear) max_clear = c;
    }
    uint16_t clone_order[RB_MAX_EDITS], clone_clear[RB_MAX_EDITS];
    memset(clone_order, 0, sizeof(clone_order));
    memset(clone_clear, 0, sizeof(clone_clear));
    typedef struct { uint16_t id; int edit; } CloneId;
    CloneId clone_ids[RB_MAX_EDITS];
    int clone_n = 0;
    for (unsigned i = 0; i < edit_count; ++i) {
        if (!edits[i].is_clone) continue;
        if (edits[i].id < 20000 || edits[i].id >= 30000) {
            snprintf(error, error_cap, "Clone ID %u is outside the supported 20000..29999 free-mission range", edits[i].id);
            return false;
        }
        bool exists = false;
        for (int k = 0; k < n; ++k) if (ids[k] == edits[i].id) exists = true;
        for (int k = 0; k < clone_n; ++k) if (clone_ids[k].id == edits[i].id) exists = true;
        if (exists) { snprintf(error, error_cap, "Clone ID %u already exists", edits[i].id); return false; }
        clone_ids[clone_n].id = edits[i].id;
        clone_ids[clone_n].edit = (int)i;
        ++clone_n;
    }
    /* Assign order/clear flag in ascending clone ID order. */
    for (int a = 0; a < clone_n; ++a)
        for (int b = a + 1; b < clone_n; ++b)
            if (clone_ids[b].id < clone_ids[a].id) { CloneId tmp = clone_ids[a]; clone_ids[a] = clone_ids[b]; clone_ids[b] = tmp; }
    for (int k = 0; k < clone_n; ++k) {
        if (max_order >= 65534 || max_clear >= 65534) {
            snprintf(error, error_cap, "No mission order/clear flag values remain"); return false;
        }
        int ei = clone_ids[k].edit;
        clone_order[ei] = (uint16_t)(max_order + 1 + (uint32_t)k);
        clone_clear[ei] = (uint16_t)(max_clear + 1 + (uint32_t)k);
        ids[n++] = clone_ids[k].id;
    }
    qsort(ids, (size_t)n, sizeof(uint16_t), cmp_u16);
    uint16_t clone_ref_ids[RB_MAX_EDITS];
    memset(clone_ref_ids, 0, sizeof(clone_ref_ids));
    for (unsigned i = 0; i < edit_count; ++i) {
        if (!edits[i].is_clone) continue;
        uint16_t donor = edits[i].donor ? edits[i].donor : edits[i].id;
        if (!rb_kst_row(&orig[0], donor, NULL, NULL)) continue;
        clone_ref_ids[i] = rb_kst_free_reference_id(&orig[0], donor);
    }
    /* Survival chains: phase 1 is the root mission itself; +0x102 stores
     * phase 2..N in order, +0x110 stores their count (max 7) and +0x112 is
     * the survival flag byte.  Linked phase missions become hidden phase
     * rows (category 256 - root category, flag 1) so they cannot be entered
     * as standalone missions or re-linked into another chain. */
    typedef struct { uint16_t phase, root, category; } SurvivalPhaseOverride;
    SurvivalPhaseOverride phase_ov[RB_MAX_EDITS * 7];
    unsigned phase_ov_n = 0;
    for (unsigned i = 0; i < edit_count; ++i) {
        const RbEdit *sed = &edits[i];
        if (!sed->survival_dirty) continue;
        if (sed->survival_count > 7) {
            snprintf(error, error_cap, "Survival mission %u has more than 7 additional phases", sed->id);
            return false;
        }
        uint16_t root_cat = 7;
        const uint8_t *root_src = NULL;
        if (!sed->is_clone) {
            if (!rb_kst_row(&orig[0], sed->id, &root_src, NULL)) {
                snprintf(error, error_cap, "Survival root mission %u missing from mission.kst", sed->id);
                return false;
            }
            root_cat = rd16(root_src + 0xf0);
            if (sed->meta_dirty) {
                uint16_t oc = rd16(root_src + 0xf0);
                uint8_t orank = root_src[6];
                if (sed->reserved[0] && sed->reserved[0] <= 15 &&
                    oc == sed->reserved[0] && sed->rank != orank)
                    root_cat = sed->rank;
            }
        }
        if (sed->survival_count && (root_cat < 1 || root_cat > 15)) {
            snprintf(error, error_cap, "Survival root mission %u has non-order category %u",
                     sed->id, (unsigned)root_cat);
            return false;
        }
        for (unsigned k = 0; k < sed->survival_count; ++k) {
            uint16_t pid = sed->survival_phases[k];
            if (!pid || pid == sed->id) {
                snprintf(error, error_cap, "Invalid survival phase ID %u for mission %u",
                         (unsigned)pid, sed->id);
                return false;
            }
            bool exists = false;
            for (int ii = 0; ii < n; ++ii) if (ids[ii] == pid) exists = true;
            if (!exists) {
                snprintf(error, error_cap, "Survival phase mission %u does not exist", (unsigned)pid);
                return false;
            }
            for (unsigned kk = 0; kk < k; ++kk) {
                if (sed->survival_phases[kk] == pid) {
                    snprintf(error, error_cap, "Survival phase mission %u is listed twice", (unsigned)pid);
                    return false;
                }
            }
            for (unsigned po = 0; po < phase_ov_n; ++po) {
                if (phase_ov[po].phase == pid && phase_ov[po].root != sed->id) {
                    snprintf(error, error_cap, "Survival phase mission %u is already linked to mission %u",
                             (unsigned)pid, (unsigned)phase_ov[po].root);
                    return false;
                }
            }
            /* A phase cannot itself be another survival mission root, nor be
             * linked as a phase of another stock survival chain. */
            const RbEdit *ped = find_edit(&edits[0], edit_count, pid);
            if (ped && ped->survival_dirty) {
                if (ped->survival_count) {
                    snprintf(error, error_cap, "Survival phase mission %u is already a survival root", (unsigned)pid);
                    return false;
                }
            } else if (!(ped && ped->is_clone) && rb_kst_row(&orig[0], pid, &root_src, NULL)) {
                if (rd16(root_src + 0x110) > 0) {
                    snprintf(error, error_cap, "Survival phase mission %u is already a survival root", (unsigned)pid);
                    return false;
                }
            }
            for (int rr = 0; rr < n; ++rr) {
                uint16_t oid = ids[rr];
                if (oid == sed->id || oid == pid) continue;
                const RbEdit *oed = find_edit(&edits[0], edit_count, oid);
                if (oed && oed->survival_dirty) continue;
                const uint8_t *orow = NULL;
                if (!rb_kst_row(&orig[0], oid, &orow, NULL)) continue;
                unsigned oc = rd16(orow + 0x110);
                if (!oc) continue;
                if (oc > 7) oc = 7;
                for (unsigned kk = 0; kk < oc; ++kk) {
                    if (rd16(orow + 0x102 + kk * 2) == pid) {
                        snprintf(error, error_cap,
                                 "Survival phase mission %u is already linked to mission %u",
                                 (unsigned)pid, (unsigned)oid);
                        return false;
                    }
                }
            }
            if (!ped && rb_kst_row(&orig[0], pid, &root_src, NULL) &&
                rd16(root_src + 0xf0) > 15) {
                bool was_phase_of_root = false;
                if (!sed->is_clone && rb_kst_row(&orig[0], sed->id, &root_src, NULL)) {
                    unsigned oc = rd16(root_src + 0x110);
                    if (oc > 7) oc = 7;
                    for (unsigned kk = 0; kk < oc; ++kk)
                        if (rd16(root_src + 0x102 + kk * 2) == pid) was_phase_of_root = true;
                }
                if (!was_phase_of_root) {
                    snprintf(error, error_cap, "Survival phase mission %u is a hidden phase row", (unsigned)pid);
                    return false;
                }
            }
            if (phase_ov_n < RB_MAX_EDITS * 7) {
                phase_ov[phase_ov_n].phase = pid;
                phase_ov[phase_ov_n].root = sed->id;
                phase_ov[phase_ov_n].category = (uint16_t)(256u - root_cat);
                ++phase_ov_n;
            }
        }
    }
    uint32_t new_max = ids[n - 1];
    if (new_max > 65535) { snprintf(error, error_cap, "Mission KST ID exceeds 16-bit range"); return false; }
    uint32_t new_pages = 1 + new_max / 256;
    if (new_pages > 256) { snprintf(error, error_cap, "Mission KST bitmap too large"); return false; }
    for (int lang = 0; lang < RB_LOCALES; ++lang) {
        const RbKst *src = &orig[lang];
        if (src->stride != 312) { snprintf(error, error_cap, "Locale KST layout differs"); return false; }
        const uint32_t new_rows_off = src->bm_off + 8u + new_pages * 36u;
        const size_t rows_bytes = (size_t)n * 312;
        Buf b = {0};
        size_t initial = (size_t)new_rows_off + rows_bytes + (size_t)edit_count * 9000 + 131072;
        b.data = calloc(1, initial); if (!b.data) { snprintf(error, error_cap, "Out of memory"); goto fail; }
        b.cap = initial; b.size = new_rows_off;
        /* Preserve the 24-byte kst1 header, then rebuild the bitmap directory. */
        memcpy(b.data, src->data, src->bm_off);
        wr32(b.data + 12, (uint32_t)n);
        wr32(b.data + 20, new_rows_off);
        uint8_t *bm = b.data + src->bm_off;
        wr32(bm, new_pages); wr32(bm + 4, new_max);
        memset(bm + 8, 0, (size_t)new_pages * 36);
        int cursor = 0;
        for (uint32_t page = 0; page < new_pages; ++page) {
            uint8_t *pg = bm + 8 + page * 36;
            wr32(pg, (uint32_t)cursor);
            while (cursor < n && (ids[cursor] >> 8) == page) {
                uint32_t id = ids[cursor++];
                uint32_t within = id & 255;
                uint32_t word = within >> 5, bitpos = 31 - (within & 31);
                uint32_t m = rd32(pg + 4 + word * 4) | (1u << bitpos);
                wr32(pg + 4 + word * 4, m);
            }
        }
        if (cursor != n) { free(b.data); snprintf(error, error_cap, "KST bitmap page overflow"); goto fail; }
        /* Reserve rows before writing pool variables. */
        if (!buf_reserve(&b, rows_bytes)) { free(b.data); snprintf(error, error_cap, "Out of memory"); goto fail; }
        b.size = new_rows_off + rows_bytes;
        size_t pool_off = b.size;
        size_t pool_slots = 1;
        while (pool_slots < (size_t)n * 7u * 2u) pool_slots *= 2;
        pool_blocks = calloc(pool_slots, sizeof(*pool_blocks));
        if (!pool_blocks) { free(b.data); snprintf(error, error_cap, "Out of memory"); goto fail; }
        for (int i = 0; i < n && error; ++i) {
            uint16_t id = ids[i];
            const RbEdit *ed = find_edit(edits, edit_count, id);
            int edit_index = ed ? (int)(ed - edits) : -1;
            const uint8_t *src_row = NULL;
            uint16_t source_id = id;
            if (ed && ed->is_clone) {
                source_id = ed->donor;
                if (!ed->donor || !rb_kst_row(src, source_id, &src_row, NULL)) {
                    snprintf(error, error_cap, "Missing clone donor %u", ed->donor);
                    free(b.data); goto fail;
                }
            } else if (!rb_kst_row(src, source_id, &src_row, NULL)) {
                snprintf(error, error_cap, "Missing mission %u in locale %d", source_id, lang);
                free(b.data); goto fail;
            }
            const uint8_t *ref_row = NULL;
            uint16_t ref_id = 0;
            if (ed && ed->is_clone && edit_index >= 0 && clone_ref_ids[edit_index]) {
                ref_id = clone_ref_ids[edit_index];
                if (!rb_kst_row(src, ref_id, &ref_row, NULL)) ref_row = NULL;
            }
            bool donor_is_free = source_id >= 20000 && source_id < 30000 && src_row[0xea] == 0;
            bool use_free_ref = ed && ed->is_clone && ref_row && !donor_is_free;
            uint8_t row[312];
            /* Story-mission clones start from the free-mission twin when
             * available so story-only flags/pointers/icons/briefings never
             * leak into the clone.  Clones of a free mission keep that free
             * mission's own row/strings and only receive a fresh identity. */
            memcpy(row, use_free_ref ? ref_row : src_row, 312);
            wr16(row, id);
            if (ed && ed->is_clone) {
                if (!clone_module_refs || clone_module_refs[edit_index] == 0xFFFFu) {
                    snprintf(error, error_cap, "Missing custom module reference for clone %u", id);
                    free(b.data); goto fail;
                }
                wr16(row + 0xe0, clone_module_refs[edit_index]);
                wr16(row + 0x16, clone_clear[edit_index]);
                wr16(row + 0xe2, clone_order[edit_index]);
            }
            if (ed && ed->meta_dirty) {
                uint16_t orig_cat = rd16(src_row + 0xf0);
                uint8_t orig_rank = src_row[6];
                wr16(row + 2, ed->time);
                row[4] = ed->type; row[5] = ed->variant; row[6] = ed->rank; row[7] = ed->field;
                if (ed->reserved[0] && ed->reserved[0] <= 15 &&
                    orig_cat == ed->reserved[0] && ed->rank != orig_rank)
                    wr16(row + 0xf0, ed->rank);
            }
            if (ed && ed->is_clone) {
                /* Fresh custom mission identity: free mission defaults, no
                 * story flag, donor prerequisites/event flags/continuation
                 * chain, clear flag or Mission Order key. */
                row[4] = 2;
                row[5] = 4;
                row[7] = ed->field;
                wr16(row + 0x08, 1);
                wr16(row + 0x0a, 0);
                memset(row + 0x0c, 0, 10);
                memset(row + 0xbc, 0, 0xdf - 0xbc + 1);
                row[0xe7] = 0; row[0xe9] = 0;
                row[0xea] = 0;
                row[0xeb] = 0;
                memset(row + 0x102, 0, 0x115 - 0x102 + 1);
                wr16(row + 0xf0, 7);
                if (lang == 0) {
                    char dtitle[96] = "", rtitle[96] = "";
                    rb_kst_text(&orig[0], source_id, rb_string_offsets[0], dtitle, sizeof(dtitle));
                    if (use_free_ref) rb_kst_text(&orig[0], ref_id, rb_string_offsets[0], rtitle, sizeof(rtitle));
                    log_write("KST clone %u: donor=%u donor_title=\"%s\" donor_kind=%s free_ref=%u free_title=\"%s\" field=%u rank=%u module_idx=%u flags(+08=1,+0a=0,+ea=0) strings=%s",
                              (unsigned)id, (unsigned)source_id, dtitle,
                              donor_is_free ? "free" : "story",
                              use_free_ref ? (unsigned)ref_id : 0u, rtitle,
                              (unsigned)ed->field, (unsigned)ed->rank,
                              (unsigned)clone_module_refs[edit_index],
                              use_free_ref ? "free-reference" : "donor-sanitized");
                }
            }
            if (ed && ed->survival_dirty) {
                unsigned sc = ed->survival_count > 7 ? 7 : ed->survival_count;
                memset(row + 0x102, 0, 14);
                for (unsigned pi = 0; pi < sc; ++pi)
                    wr16(row + 0x102 + pi * 2, ed->survival_phases[pi]);
                wr16(row + 0x110, (uint16_t)sc);
                wr16(row + 0x112, sc ? (uint16_t)(ed->survival_flag ? ed->survival_flag : 1) : 0);
            }
            for (unsigned po = 0; po < phase_ov_n; ++po) {
                if (phase_ov[po].phase != id) continue;
                wr16(row + 0xf0, phase_ov[po].category);
                wr16(row + 0x112, 1);
                memset(row + 0x102, 0, 14);
                wr16(row + 0x110, 0);
            }
            if (ed && ed->enemy_icon_dirty) {
                unsigned ic = ed->enemy_icon_count;
                if (ic > 5) ic = 5;
                row[0xf8] = (uint8_t)ic;
                memset(row + 0xf9, 0, 5);
                for (unsigned ii = 0; ii < ic; ++ii)
                    row[0xf9 + ii] = ed->enemy_icons[ii] <= 96 ? ed->enemy_icons[ii] : 0;
            }
            if (lsd_device_overrides && edit_index >= 0) {
                uint16_t d0 = lsd_device_overrides[edit_index * 2];
                uint16_t d1 = lsd_device_overrides[edit_index * 2 + 1];
                if (d0 != 0xFFFFu) wr16(row + 0xec, d0);
                if (d1 != 0xFFFFu) wr16(row + 0xee, d1);
            }
            if (ed && ed->reward_dirty) {
                unsigned rc = 0;
                for (int ri = 0; ri < 32; ++ri) {
                    wr16(row + 0x1c + ri * 2, ed->reward_id[ri]);
                    row[0x5c + ri] = ed->reward_weight[ri];
                    row[0x7c + ri] = ed->reward_qty[ri];
                    row[0x9c + ri] = ed->reward_extra[ri];
                    if (ed->reward_id[ri]) ++rc;
                }
                row[0xe8] = (uint8_t)rc;
            }
            for (int vi = 0; vi < 7; ++vi) {
                uint32_t ptr;
                if (ed && vi == 0 && ed->player_count_dirty) {
                    if (ed->player_count != 1 && ed->player_count != 4) {
                        snprintf(error, error_cap,
                                 "Player count for mission %u must be 1 (solo) or 4 (party/NPC)",
                                 (unsigned)id);
                        free(b.data); goto fail;
                    }
                    const uint8_t *var_row = src_row;
                    if (ed->is_clone && use_free_ref) var_row = ref_row;
                    bool wrote = false;
                    uint32_t new_at = (uint32_t)pool_off;
                    if (ed->player_count == 4) {
                        uint32_t old_ptr = rd32(var_row + 0x11c);
                        if (old_ptr + 2 <= src->size) {
                            uint16_t count = rd16(src->data + old_ptr);
                            size_t block = 2 + (size_t)count * var_units[0];
                            if (count > 0 && count <= 1024 && old_ptr + block <= src->size &&
                                buf_append(&b, src->data + old_ptr, block)) {
                                wrote = true;
                            } else if (count > 0 && count <= 1024 && old_ptr + block <= src->size) {
                                snprintf(error, error_cap, "Out of memory");
                                free(b.data); goto fail;
                            }
                        }
                    }
                    if (!wrote) {
                        if (ed->player_count == 4) {
                            /* Standard 4-player/NPC support roster used by stock
                             * missions with an optional party (class IDs 1..45, flag 0). */
                            const unsigned roster = 45;
                            if (!buf_u16(&b, (uint16_t)roster)) {
                                snprintf(error, error_cap, "Out of memory");
                                free(b.data); goto fail;
                            }
                            for (unsigned ii = 1; ii <= roster; ++ii) {
                                uint8_t pair[2] = {(uint8_t)ii, 0};
                                if (!buf_append(&b, pair, 2)) {
                                    snprintf(error, error_cap, "Out of memory");
                                    free(b.data); goto fail;
                                }
                            }
                        } else if (!buf_u16(&b, 0)) {
                            snprintf(error, error_cap, "Out of memory");
                            free(b.data); goto fail;
                        }
                    }
                    ptr = new_at;
                } else if (ed && vi == 0 && ed->icon_dirty) {
                    unsigned ic = ed->icon_count > RB_MAX_ICONS ? RB_MAX_ICONS : ed->icon_count;
                    uint32_t new_at = (uint32_t)pool_off;
                    if (!buf_u16(&b, (uint16_t)ic)) { snprintf(error, error_cap, "Out of memory"); free(b.data); goto fail; }
                    for (unsigned ii = 0; ii < ic; ++ii)
                        if (!buf_u16(&b, ed->icons[ii])) { snprintf(error, error_cap, "Out of memory"); free(b.data); goto fail; }
                    ptr = new_at;
                } else if (ed && vi >= 2) {
                    int fi = vi - 2;
                    const char *text = ed->str[lang][fi];
                    char donor_text[RB_MAX_STR], ref_text[RB_MAX_STR];
                    /* A clone of a story mission keeps free-mission localized
                     * strings for every field the user did not explicitly
                     * edit (an untouched edit string still equals the donor). */
                    if (ed->is_clone && use_free_ref && ref_id) {
                        const char *dt = rb_kst_text(&orig[lang], source_id,
                                                     rb_string_offsets[fi], donor_text,
                                                     sizeof(donor_text));
                        if (!strcmp(text, dt)) {
                            const char *rt = rb_kst_text(&orig[lang], ref_id,
                                                         rb_string_offsets[fi], ref_text,
                                                         sizeof(ref_text));
                            if (strcmp(rt, dt)) text = rt;
                        }
                    }
                    size_t len = strnlen(text, RB_MAX_STR);
                    if (len + 1 > rb_string_caps[fi]) {
                        snprintf(error, error_cap, "String too long for %s", rb_string_names[fi]);
                        free(b.data); goto fail;
                    }
                    uint32_t new_at = (uint32_t)pool_off;
                    if (!buf_u16(&b, (uint16_t)(len + 1)) || !buf_append(&b, text, len + 1)) {
                        free(b.data); snprintf(error, error_cap, "Out of memory"); goto fail;
                    }
                    ptr = new_at;
                } else {
                    const uint8_t *var_row = src_row;
                    if (ed && ed->is_clone && vi == 0 && use_free_ref) var_row = ref_row;
                    uint32_t old_ptr = rd32(var_row + var_offsets[vi]);
                    if (old_ptr + 2 > src->size) {
                        snprintf(error, error_cap, "Bad KST variable pointer"); free(b.data); goto fail;
                    }
                    uint16_t count = rd16(src->data + old_ptr);
                    size_t block = 2 + (size_t)count * var_units[vi];
                    if (old_ptr + block > src->size) {
                        snprintf(error, error_cap, "Bad KST variable block"); free(b.data); goto fail;
                    }
                    uint32_t new_at = (uint32_t)pool_off;
                    if (!buf_append(&b, src->data + old_ptr, block)) {
                        free(b.data); snprintf(error, error_cap, "Out of memory"); goto fail;
                    }
                    ptr = new_at;
                }
                size_t block_size = b.size - pool_off;
                uint32_t hash = 2166136261u;
                for (size_t bi = pool_off; bi < b.size; ++bi)
                    hash = (hash ^ b.data[bi]) * 16777619u;
                size_t slot = hash & (pool_slots - 1);
                while (pool_blocks[slot].size) {
                    const PoolBlock *p = &pool_blocks[slot];
                    if (p->hash == hash && p->size == block_size &&
                        !memcmp(b.data + p->offset, b.data + pool_off, block_size)) {
                        ptr = p->offset;
                        b.size = pool_off; /* discard this duplicate only */
                        break;
                    }
                    slot = (slot + 1) & (pool_slots - 1);
                }
                if (!pool_blocks[slot].size) {
                    pool_blocks[slot] = (PoolBlock){hash, ptr, (uint32_t)block_size};
                }
                wr32(row + var_offsets[vi], ptr);
                pool_off = b.size;
            }
            memcpy(b.data + new_rows_off + (size_t)i * 312, row, 312);
        }
        free(pool_blocks); pool_blocks = NULL;
        out[lang] = b.data; out_size[lang] = b.size;
    }
    return true;
fail:
    free(pool_blocks);
    rb_kst_free_outputs(out);
    return false;
}
void rb_kst_free_outputs(uint8_t *out[RB_LOCALES])
{
    for (int i = 0; i < RB_LOCALES; ++i) { free(out[i]); out[i] = NULL; }
}

/* ---------------- TR2 ---------------- */
static uint32_t type_width(const char *type)
{
    if (!strcmp(type, "INT8") || !strcmp(type, "UINT8")) return 1;
    if (!strcmp(type, "INT16") || !strcmp(type, "UINT16")) return 2;
    if (!strcmp(type, "INT32") || !strcmp(type, "UINT32") || !strcmp(type, "FLOAT32")) return 4;
    return 0;
}
bool rb_tr2_parse(uint8_t *data, size_t size, RbTr2 *out)
{
    static const uint8_t magic[8] = {'.','t','r','2',0x02,0x00,0xdf,0x07};
    if (!data || size < 64 || memcmp(data, magic, 8)) return false;
    memset(out, 0, sizeof(*out));
    out->data = data; out->size = size;
    uint32_t start = rd32(data + 56), fields = rd32(data + 60);
    if (start != 64 || !fields || fields > RB_TR2_MAX_COLUMNS || start + fields * 20 > size) return false;
    out->fields = fields;
    uint32_t at = start + fields * 20;
    if (at + 4 > size) return false;
    uint32_t count = rd32(data + at);
    out->count = count;
    if (at + 4 + (uint64_t)count * 4 > size) return false;
    for (uint32_t i = 0; i < fields; ++i) {
        uint32_t d = start + i * 20;
        uint32_t pos = rd32(data + d + 4), flags = rd32(data + d + 8);
        if (!pos || pos + 128 > size) return false;
        uint32_t key_len = 0;
        while (key_len < 47 && data[pos + key_len]) ++key_len;
        memcpy(out->col[i].name, data + pos, key_len); out->col[i].name[key_len] = 0;
        uint32_t tpos = pos + 64, tlen = 0;
        while (tlen < sizeof(out->col[i].type) - 1 && data[tpos + tlen]) ++tlen;
        memcpy(out->col[i].type, data + tpos, tlen); out->col[i].type[tlen] = 0;
        out->col[i].pos = pos; out->col[i].flags = flags;
        out->col[i].width = type_width(out->col[i].type);
        if (pos + 128 + (uint64_t)(count + 1) * 4 > size) return false;
        if (rd32(data + pos + 124) != count) return false;
        out->col[i].offsets_pos = pos + 128;
        /* Validate offsets. */
        uint32_t prev = 0;
        for (uint32_t r = 0; r <= count; ++r) {
            uint32_t off = rd32(data + pos + 128 + r * 4);
            if (off < prev || off > size - pos) return false;
            prev = off;
        }
    }
    return true;
}
int rb_tr2_column(const RbTr2 *tr2, const char *name)
{
    for (uint32_t i = 0; i < tr2->fields; ++i)
        if (!strcmp(tr2->col[i].name, name)) return (int)i;
    return -1;
}
const uint8_t *rb_tr2_cell(const RbTr2 *tr2, int col, uint32_t row, uint32_t *len)
{
    if (col < 0 || (uint32_t)col >= tr2->fields || row >= tr2->count) return NULL;
    const RbTr2 *t = tr2;
    uint32_t a = rd32(t->data + t->col[col].offsets_pos + row * 4);
    uint32_t b = rd32(t->data + t->col[col].offsets_pos + (row + 1) * 4);
    if (b < a || t->col[col].pos + b > t->size) return NULL;
    if (len) *len = b - a;
    return t->data + t->col[col].pos + a;
}
const char *rb_tr2_text(const RbTr2 *tr2, int col, uint32_t row, char *buf, size_t cap)
{
    if (!buf || !cap) return "";
    buf[0] = 0;
    uint32_t len = 0;
    const uint8_t *p = rb_tr2_cell(tr2, col, row, &len);
    if (!p) return buf;
    size_t n = strnlen((const char *)p, len);
    if (n >= cap) n = cap - 1;
    memcpy(buf, p, n); buf[n] = 0;
    return buf;
}
bool rb_tr2_rebuild(const RbTr2 *orig, int replace_col, uint32_t row_count,
                    const char *const replacement[], uint8_t **out, size_t *out_len)
{
    if (!orig || !out) return false;
    uint32_t fields = orig->fields, count = row_count;
    Buf b = {0};
    if (!buf_append(&b, orig->data, 64)) return false;
    if (!buf_reserve(&b, fields * 20 + 4 + count * 4 + 16)) { free(b.data); return false; }
    memset(b.data + b.size, 0, fields * 20);
    b.size += fields * 20;
    if (!buf_append(&b, &(uint8_t[4]){(uint8_t)count, (uint8_t)(count >> 8), (uint8_t)(count >> 16), (uint8_t)(count >> 24)}, 4)) { free(b.data); return false; }
    uint32_t ids_off = 64 + fields * 20 + 4;
    if (ids_off + count * 4 > orig->size) { free(b.data); return false; }
    if (!buf_append(&b, orig->data + ids_off, count * 4)) { free(b.data); return false; }
    if (!buf_pad16(&b)) { free(b.data); return false; }
    for (uint32_t c = 0; c < fields; ++c) {
        Buf col = {0};
        if (orig->col[c].pos + 128 > orig->size) { free(col.data); free(b.data); return false; }
        if (!buf_append(&col, orig->data + orig->col[c].pos, 128)) { free(col.data); free(b.data); return false; }
        wr32(col.data + 124, count);
        if (orig->col[c].width) {
            uint16_t maximum = rd16(col.data + 118);
            if (c == (uint32_t)replace_col && replacement) {
                for (uint32_t r = 0; r < count; ++r) {
                    size_t len = strlen(replacement[r]) + 1;
                    uint32_t units = (uint32_t)(len / orig->col[c].width);
                    if (units > maximum && units <= 0xffff) maximum = (uint16_t)units;
                }
            } else {
                for (uint32_t r = 0; r < count && r < orig->count; ++r) {
                    uint32_t len = 0; rb_tr2_cell(orig, (int)c, r, &len);
                    uint32_t units = len / orig->col[c].width;
                    if (units > maximum && units <= 0xffff) maximum = (uint16_t)units;
                }
            }
            wr16(col.data + 118, maximum);
        }
        size_t first = 136 + 4 * count;
        if (!buf_reserve(&col, first)) { free(col.data); free(b.data); return false; }
        while (col.size < first) { uint8_t z = 0; col.data[col.size++] = z; }
        for (uint32_t r = 0; r < count; ++r) {
            wr32(col.data + 128 + r * 4, (uint32_t)col.size);
            if (c == (uint32_t)replace_col && replacement) {
                size_t len = strlen(replacement[r]) + 1;
                if (!buf_append(&col, replacement[r], len)) { free(col.data); free(b.data); return false; }
            } else {
                uint32_t len = 0;
                const uint8_t *cell = r < orig->count ? rb_tr2_cell(orig, (int)c, r, &len) : NULL;
                if (cell) { if (!buf_append(&col, cell, len)) { free(col.data); free(b.data); return false; } }
            }
        }
        wr32(col.data + 128 + count * 4, (uint32_t)col.size);
        if (!buf_pad16(&col)) { free(col.data); free(b.data); return false; }
        uint8_t *d = b.data + 64 + c * 20;
        wr32(d, c); wr32(d + 4, (uint32_t)b.size); wr32(d + 8, orig->col[c].flags);
        wr32(d + 12, (uint32_t)col.size); wr32(d + 16, (uint32_t)col.size);
        if (!buf_append(&b, col.data, col.size)) { free(col.data); free(b.data); return false; }
        free(col.data);
    }
    *out = b.data; if (out_len) *out_len = b.size;
    return true;
}

bool rb_tr2_rebuild_raw(const RbTr2 *orig, int replace_col, uint32_t row_count,
                        const uint8_t *const replacement[], const uint32_t replacement_len[],
                        uint8_t **out, size_t *out_len)
{
    if (!orig || !out) return false;
    uint32_t fields = orig->fields, count = row_count;
    Buf b = {0};
    if (!buf_append(&b, orig->data, 64)) return false;
    if (!buf_reserve(&b, fields * 20 + 4 + count * 4 + 16)) { free(b.data); return false; }
    memset(b.data + b.size, 0, fields * 20);
    b.size += fields * 20;
    uint8_t count_le[4] = {(uint8_t)count, (uint8_t)(count >> 8),
                           (uint8_t)(count >> 16), (uint8_t)(count >> 24)};
    if (!buf_append(&b, count_le, 4)) { free(b.data); return false; }
    uint32_t ids_off = 64 + fields * 20 + 4;
    if (ids_off + count * 4 > orig->size) { free(b.data); return false; }
    if (!buf_append(&b, orig->data + ids_off, count * 4)) { free(b.data); return false; }
    if (!buf_pad16(&b)) { free(b.data); return false; }
    for (uint32_t c = 0; c < fields; ++c) {
        Buf col = {0};
        if (orig->col[c].pos + 128 > orig->size) { free(col.data); free(b.data); return false; }
        if (!buf_append(&col, orig->data + orig->col[c].pos, 128)) { free(col.data); free(b.data); return false; }
        wr32(col.data + 124, count);
        if (orig->col[c].width) {
            uint16_t maximum = rd16(col.data + 118);
            if (c == (uint32_t)replace_col && replacement) {
                for (uint32_t r = 0; r < count; ++r) {
                    uint32_t units = replacement_len[r] / orig->col[c].width;
                    if (units > maximum && units <= 0xffff) maximum = (uint16_t)units;
                }
            } else {
                for (uint32_t r = 0; r < count && r < orig->count; ++r) {
                    uint32_t len = 0; rb_tr2_cell(orig, (int)c, r, &len);
                    uint32_t units = len / orig->col[c].width;
                    if (units > maximum && units <= 0xffff) maximum = (uint16_t)units;
                }
            }
            wr16(col.data + 118, maximum);
        }
        size_t first = 136 + 4 * count;
        if (!buf_reserve(&col, first)) { free(col.data); free(b.data); return false; }
        while (col.size < first) col.data[col.size++] = 0;
        for (uint32_t r = 0; r < count; ++r) {
            wr32(col.data + 128 + r * 4, (uint32_t)col.size);
            if (c == (uint32_t)replace_col && replacement) {
                if (replacement_len[r] && !buf_append(&col, replacement[r], replacement_len[r])) {
                    free(col.data); free(b.data); return false;
                }
            } else {
                uint32_t len = 0;
                const uint8_t *cell = r < orig->count ? rb_tr2_cell(orig, (int)c, r, &len) : NULL;
                if (cell && !buf_append(&col, cell, len)) { free(col.data); free(b.data); return false; }
            }
        }
        wr32(col.data + 128 + count * 4, (uint32_t)col.size);
        if (!buf_pad16(&col)) { free(col.data); free(b.data); return false; }
        uint8_t *d = b.data + 64 + c * 20;
        wr32(d, c); wr32(d + 4, (uint32_t)b.size); wr32(d + 8, orig->col[c].flags);
        wr32(d + 12, (uint32_t)col.size); wr32(d + 16, (uint32_t)col.size);
        if (!buf_append(&b, col.data, col.size)) { free(col.data); free(b.data); return false; }
        free(col.data);
    }
    *out = b.data; if (out_len) *out_len = b.size;
    return true;
}

bool rb_tr2_build_custom(const RbTr2 *orig, uint32_t row_count, const uint32_t *ids,
                         const uint8_t *const *cells, const uint32_t *lens,
                         uint8_t **out, size_t *out_len)
{
    if (!orig || !out) return false;
    uint32_t fields = orig->fields, count = row_count;
    Buf b = {0};
    if (!buf_append(&b, orig->data, 64)) return false;
    if (!buf_reserve(&b, fields * 20 + 4 + (size_t)count * 4 + 16)) { free(b.data); return false; }
    memset(b.data + b.size, 0, fields * 20);
    b.size += fields * 20;
    uint8_t count_le[4] = {(uint8_t)count, (uint8_t)(count >> 8),
                           (uint8_t)(count >> 16), (uint8_t)(count >> 24)};
    if (!buf_append(&b, count_le, 4)) { free(b.data); return false; }
    for (uint32_t r = 0; r < count; ++r) {
        uint8_t id_le[4] = {(uint8_t)ids[r], (uint8_t)(ids[r] >> 8),
                            (uint8_t)(ids[r] >> 16), (uint8_t)(ids[r] >> 24)};
        if (!buf_append(&b, id_le, 4)) { free(b.data); return false; }
    }
    if (!buf_pad16(&b)) { free(b.data); return false; }
    for (uint32_t c = 0; c < fields; ++c) {
        Buf col = {0};
        if (orig->col[c].pos + 128 > orig->size) { free(col.data); free(b.data); return false; }
        if (!buf_append(&col, orig->data + orig->col[c].pos, 128)) { free(col.data); free(b.data); return false; }
        wr32(col.data + 124, count);
        if (orig->col[c].width) {
            uint16_t maximum = rd16(col.data + 118);
            for (uint32_t r = 0; r < count; ++r) {
                uint32_t units = lens[(size_t)r * fields + c] / orig->col[c].width;
                if (units > maximum && units <= 0xffff) maximum = (uint16_t)units;
            }
            wr16(col.data + 118, maximum);
        }
        size_t first = 136 + 4 * count;
        if (!buf_reserve(&col, first)) { free(col.data); free(b.data); return false; }
        while (col.size < first) { uint8_t z = 0; col.data[col.size++] = z; }
        for (uint32_t r = 0; r < count; ++r) {
            wr32(col.data + 128 + r * 4, (uint32_t)col.size);
            size_t idx = (size_t)r * fields + c;
            if (lens[idx] && !buf_append(&col, cells[idx], lens[idx])) {
                free(col.data); free(b.data); return false;
            }
        }
        wr32(col.data + 128 + count * 4, (uint32_t)col.size);
        if (!buf_pad16(&col)) { free(col.data); free(b.data); return false; }
        uint8_t *d = b.data + 64 + c * 20;
        wr32(d, c); wr32(d + 4, (uint32_t)b.size); wr32(d + 8, orig->col[c].flags);
        wr32(d + 12, (uint32_t)col.size); wr32(d + 16, (uint32_t)col.size);
        if (!buf_append(&b, col.data, col.size)) { free(col.data); free(b.data); return false; }
        free(col.data);
    }
    *out = b.data; if (out_len) *out_len = b.size;
    return true;
}

/* ---------------- Encounter table overrides ---------------- */
const char *const rb_table_names[RB_TABLE_COUNT] = {
    "en_base", "en_atk", "en_def", "en_hit_atk", "en_hit_def", "en_mat",
    "en_oracle", "en_trig_group", "virtual_motion", "quest_flow",
    "enemy_entry_table", "dig", "en_group"
};
int rb_table_index(const char *name)
{
    for (int i = 0; i < RB_TABLE_COUNT; ++i) if (!strcmp(rb_table_names[i], name)) return i;
    return -1;
}
int rb_tr2_row_index(const RbTr2 *tr2, uint32_t id)
{
    uint32_t ids_pos = 64 + tr2->fields * 20 + 4;
    if (ids_pos + tr2->count * 4 > tr2->size) return -1;
    for (uint32_t i = 0; i < tr2->count; ++i) {
        if (rd32(tr2->data + ids_pos + i * 4) == id) return (int)i;
    }
    return -1;
}
static bool override_same_scope(const RbOverride *v, int table, uint32_t row, int column,
                                unsigned offset, uint16_t dm, uint16_t dc, int locale)
{
    return v->table == table && v->row == row && v->column == column && v->offset == offset &&
           v->donor_mission == dm && v->donor_class == dc &&
           v->locale == (locale < 0 || locale >= 0xFF ? 0xFF : (uint8_t)locale);
}
const RbOverride *rb_override_find(const RbEdit *e, int table, uint32_t row, int column, unsigned offset)
{
    for (unsigned i = 0; i < e->override_count && i < RB_MAX_OVERRIDES; ++i) {
        const RbOverride *v = &e->overrides[i];
        if (override_same_scope(v, table, row, column, offset, 0, 0, -1)) return v;
    }
    return NULL;
}
bool rb_override_set_scoped(RbEdit *e, int table, uint32_t row, int column, unsigned offset,
                            uint16_t donor_mission, uint16_t donor_class, int locale,
                            const void *value, unsigned size)
{
    if (table < 0 || table >= RB_TABLE_COUNT || column < 0 || column > 255 || offset > 255 ||
        !size || size > RB_OVERRIDE_BYTES) return false;
    uint8_t loc = (locale < 0 || locale >= 0xFF) ? 0xFF : (uint8_t)locale;
    RbOverride *slot = NULL;
    for (unsigned i = 0; i < e->override_count && i < RB_MAX_OVERRIDES; ++i) {
        RbOverride *v = &e->overrides[i];
        if (override_same_scope(v, table, row, column, offset, donor_mission, donor_class, loc)) {
            slot = v; break;
        }
    }
    if (!slot) {
        if (e->override_count >= RB_MAX_OVERRIDES) return false;
        slot = &e->overrides[e->override_count++];
        memset(slot, 0, sizeof(*slot));
        slot->table = (uint8_t)table; slot->row = row; slot->column = (uint8_t)column;
        slot->offset = (uint8_t)offset; slot->donor_mission = donor_mission;
        slot->donor_class = donor_class; slot->locale = loc;
    } else {
        slot->donor_mission = donor_mission; slot->donor_class = donor_class; slot->locale = loc;
    }
    slot->size = (uint8_t)size;
    memset(slot->value, 0, sizeof(slot->value));
    memcpy(slot->value, value, size);
    return true;
}
bool rb_override_set(RbEdit *e, int table, uint32_t row, int column, unsigned offset,
                     const void *value, unsigned size)
{
    return rb_override_set_scoped(e, table, row, column, offset, 0, 0, -1, value, size);
}
bool rb_override_remove_scoped(RbEdit *e, int table, uint32_t row, int column, unsigned offset,
                               uint16_t donor_mission, uint16_t donor_class, int locale)
{
    uint8_t loc = (locale < 0 || locale >= 0xFF) ? 0xFF : (uint8_t)locale;
    for (unsigned i = 0; i < e->override_count; ++i) {
        RbOverride *v = &e->overrides[i];
        if (override_same_scope(v, table, row, column, offset, donor_mission, donor_class, loc)) {
            e->overrides[i] = e->overrides[--e->override_count];
            return true;
        }
    }
    return false;
}
bool rb_override_remove(RbEdit *e, int table, uint32_t row, int column, unsigned offset)
{
    return rb_override_remove_scoped(e, table, row, column, offset, 0, 0, -1);
}

bool rb_quest_row_encode(const RbQuestRowDef *r, uint8_t *out, size_t cap, size_t *len)
{
    if (!r || !out || !len) return false;
    size_t vol = strnlen(r->volume, sizeof(r->volume) - 1);
    size_t total = 1 + 4 + 4 + 2 + 1 + 12 + 4 + 2 + 1 + 4 + 2 + 5 + 1 + vol + 5;
    if (r->prereq_count > 6 || total > cap || total > RB_OVERRIDE_BYTES) return false;
    size_t at = 0;
    out[at++] = 1;
    wr32(out + at, r->id); at += 4;
    wr32(out + at, r->start_time); at += 4;
    wr16(out + at, r->start_cond); at += 2;
    out[at++] = r->prereq_count;
    memset(out + at, 0, 12); at += 12;
    for (unsigned i = 0; i < r->prereq_count; ++i) {
        out[at - 12 + i] = r->prereq_ids[i];
        out[at - 6 + i] = r->prereq_states[i];
    }
    wr32(out + at, r->climax_time); at += 4;
    wr16(out + at, r->climax_cond); at += 2;
    out[at++] = r->climax_vitality;
    wr32(out + at, r->end_time); at += 4;
    wr16(out + at, r->end_cond); at += 2;
    out[at++] = r->defeat_number;
    out[at++] = r->defeat_family;
    out[at++] = r->delay;
    out[at++] = r->class_id;
    out[at++] = r->number;
    out[at++] = (uint8_t)vol;
    memcpy(out + at, r->volume, vol); at += vol;
    out[at++] = r->goal;
    out[at++] = r->reserve;
    out[at++] = r->no_notice;
    out[at++] = r->release;
    out[at++] = r->state;
    *len = at;
    return true;
}

bool rb_quest_row_decode(const uint8_t *data, size_t len, RbQuestRowDef *r)
{
    if (!data || !r || len < 38 || data[0] != 1) return false;
    memset(r, 0, sizeof(*r));
    size_t at = 1;
    r->id = rd32(data + at); at += 4;
    r->start_time = rd32(data + at); at += 4;
    r->start_cond = rd16(data + at); at += 2;
    r->prereq_count = data[at++];
    if (r->prereq_count > 6 || at + 12 > len) return false;
    memcpy(r->prereq_ids, data + at, 6);
    memcpy(r->prereq_states, data + at + 6, 6);
    at += 12;
    if (at + 4 + 2 + 1 + 4 + 2 + 5 + 1 > len) return false;
    r->climax_time = rd32(data + at); at += 4;
    r->climax_cond = rd16(data + at); at += 2;
    r->climax_vitality = data[at++];
    r->end_time = rd32(data + at); at += 4;
    r->end_cond = rd16(data + at); at += 2;
    r->defeat_number = data[at++];
    r->defeat_family = data[at++];
    r->delay = data[at++];
    r->class_id = data[at++];
    r->number = data[at++];
    size_t vol = data[at++];
    if (vol >= sizeof(r->volume) || at + vol + 5 > len) return false;
    memcpy(r->volume, data + at, vol); r->volume[vol] = 0; at += vol;
    r->goal = data[at++];
    r->reserve = data[at++];
    r->no_notice = data[at++];
    r->release = data[at++];
    r->state = data[at++];
    return true;
}

bool rb_quest_add_find(const RbEdit *edit, uint32_t row_id, RbQuestRowDef *out)
{
    if (!edit) return false;
    for (unsigned i = 0; i < edit->override_count && i < RB_MAX_OVERRIDES; ++i) {
        const RbOverride *ov = &edit->overrides[i];
        if (ov->table != RB_TAB_QUEST_FLOW || ov->column != RB_QUEST_ADD_COLUMN ||
            ov->row != row_id || ov->donor_mission != 0 || ov->donor_class != 0) continue;
        RbQuestRowDef tmp;
        if (!rb_quest_row_decode(ov->value, ov->size, &tmp)) return false;
        if (tmp.id != row_id) return false;
        if (out) *out = tmp;
        return true;
    }
    return false;
}

bool rb_quest_add_save(RbEdit *edit, uint32_t row_id, const RbQuestRowDef *row)
{
    if (!edit || !row || !row_id || row_id > 255) return false;
    RbQuestRowDef copy = *row;
    copy.id = row_id;
    uint8_t blob[RB_OVERRIDE_BYTES];
    size_t len = 0;
    if (!rb_quest_row_encode(&copy, blob, sizeof(blob), &len)) return false;
    return rb_override_set_scoped(edit, RB_TAB_QUEST_FLOW, row_id, RB_QUEST_ADD_COLUMN,
                                  0, 0, 0, -1, blob, (unsigned)len);
}

bool rb_quest_add_remove(RbEdit *edit, uint32_t row_id)
{
    return rb_override_remove_scoped(edit, RB_TAB_QUEST_FLOW, row_id, RB_QUEST_ADD_COLUMN,
                                     0, 0, 0, -1);
}
static bool override_scope_match(const RbOverride *o, int table_kind, int locale,
                                 uint16_t donor_mission, uint16_t donor_class)
{
    if (o->table != table_kind) return false;
    if (o->donor_mission != donor_mission || o->donor_class != donor_class) return false;
    if (o->locale != 0xFF && locale >= 0 && o->locale != (uint8_t)locale) return false;
    return true;
}
bool rb_tr2_apply_overrides(uint8_t **data, size_t *size, int table_kind,
                            const RbOverride *overrides, unsigned override_count,
                            int locale, uint16_t donor_mission, uint16_t donor_class,
                            char *error, size_t error_cap)
{
    uint8_t *out = malloc(*size);
    if (!out) { snprintf(error, error_cap, "Out of memory"); return false; }
    memcpy(out, *data, *size);
    RbTr2 cur;
    if (!rb_tr2_parse(out, *size, &cur)) { free(out); snprintf(error, error_cap, "TR2 parse failed"); return false; }
    /* Numeric fixed-width byte overrides first (also covers array elements). */
    for (unsigned i = 0; i < override_count; ++i) {
        const RbOverride *o = overrides + i;
        if (!override_scope_match(o, table_kind, locale, donor_mission, donor_class)) continue;
        if (table_kind == RB_TAB_QUEST_FLOW && o->column == RB_QUEST_ADD_COLUMN) continue;
        if (o->column >= cur.fields) { free(out); snprintf(error, error_cap, "Override column out of range"); return false; }
        if (cur.col[o->column].width == 0) continue;
        if (table_kind == RB_TAB_QUEST_FLOW && (o->column == 2 || o->column == 3)) continue;
        int row = rb_tr2_row_index(&cur, o->row);
        if (row < 0) { free(out); snprintf(error, error_cap, "Override row %u missing in %s", o->row, rb_table_names[table_kind]); return false; }
        uint32_t len = 0;
        const uint8_t *cell = rb_tr2_cell(&cur, o->column, (uint32_t)row, &len);
        if (!cell || (uint32_t)o->offset + o->size > len) { free(out); snprintf(error, error_cap, "Override past cell end"); return false; }
        memcpy(out + (cell - out) + o->offset, o->value, o->size);
    }
    /* Variable ASCII/UTF-8 string overrides: rebuild that column from cells. */
    bool done_col[RB_TR2_MAX_COLUMNS]; memset(done_col, 0, sizeof(done_col));
    for (;;) {
        int target = -1;
        for (unsigned i = 0; i < override_count && target < 0; ++i) {
            const RbOverride *o = overrides + i;
            if (!override_scope_match(o, table_kind, locale, donor_mission, donor_class)) continue;
            if (table_kind == RB_TAB_QUEST_FLOW && o->column == RB_QUEST_ADD_COLUMN) continue;
            if (o->column >= cur.fields) continue;
            bool variable = cur.col[o->column].width == 0 ||
                (table_kind == RB_TAB_QUEST_FLOW && (o->column == 2 || o->column == 3));
            if (!variable) continue;
            if (o->offset != 0) continue;
            if (!done_col[o->column]) target = o->column;
        }
        if (target < 0) break;
        done_col[target] = true;
        uint32_t count = cur.count;
        uint32_t ids_pos = 64 + cur.fields * 20 + 4;
        uint8_t *next = NULL; size_t next_len = 0;
        bool ok = true;
        if (table_kind == RB_TAB_QUEST_FLOW && (target == 2 || target == 3)) {
            /* Quest prerequisite IDs/states are raw byte arrays, not strings.
             * A single zero byte is the project-format marker for an empty
             * array (override slots cannot have size 0). */
            const uint8_t **cells = calloc(count ? count : 1, sizeof(*cells));
            uint32_t *lens = calloc(count ? count : 1, sizeof(*lens));
            if (!cells || !lens) {
                free(cells); free(lens); free(out);
                snprintf(error, error_cap, "Out of memory"); return false;
            }
            for (uint32_t r = 0; r < count && ok; ++r) {
                uint32_t id = rd32(out + ids_pos + r * 4);
                const RbOverride *hit = NULL;
                for (unsigned i = 0; i < override_count; ++i) {
                    const RbOverride *o = overrides + i;
                    if (!override_scope_match(o, table_kind, locale, donor_mission, donor_class)) continue;
                    if (o->column == (uint8_t)target && o->row == id && o->offset == 0) { hit = o; break; }
                }
                if (hit) {
                    if (hit->size == 1 && hit->value[0] == 0) {
                        cells[r] = NULL; lens[r] = 0;
                    } else {
                        cells[r] = hit->value; lens[r] = hit->size;
                    }
                } else {
                    uint32_t len = 0;
                    const uint8_t *cell = rb_tr2_cell(&cur, target, r, &len);
                    if (!cell) { ok = false; break; }
                    cells[r] = cell; lens[r] = len;
                }
            }
            if (ok) ok = rb_tr2_rebuild_raw(&cur, target, count, cells, lens, &next, &next_len);
            free(cells); free(lens);
        } else {
            char **strings = calloc(count ? count : 1, sizeof(*strings));
            const char **rep = calloc(count ? count : 1, sizeof(*rep));
            if (!strings || !rep) {
                free(strings); free(rep); free(out);
                snprintf(error, error_cap, "Out of memory"); return false;
            }
            for (uint32_t r = 0; r < count && ok; ++r) {
                uint32_t id = rd32(out + ids_pos + r * 4);
                const RbOverride *hit = NULL;
                for (unsigned i = 0; i < override_count; ++i) {
                    const RbOverride *o = overrides + i;
                    if (!override_scope_match(o, table_kind, locale, donor_mission, donor_class)) continue;
                    if (o->column == (uint8_t)target && o->row == id && o->offset == 0) { hit = o; break; }
                }
                if (hit) {
                    if (!memchr(hit->value, 0, hit->size)) { ok = false; break; }
                    strings[r] = strdup((const char *)hit->value);
                    if (!strings[r]) { ok = false; break; }
                } else {
                    uint32_t len = 0;
                    const uint8_t *cell = rb_tr2_cell(&cur, target, r, &len);
                    if (!cell) { ok = false; break; }
                    strings[r] = malloc(len + 1);
                    if (!strings[r]) { ok = false; break; }
                    memcpy(strings[r], cell, len); strings[r][len] = 0;
                }
                rep[r] = strings[r];
            }
            if (ok) ok = rb_tr2_rebuild(&cur, target, count, rep, &next, &next_len);
            for (uint32_t r = 0; r < count; ++r) free(strings[r]);
            free(strings); free(rep);
        }
        if (!ok) { free(next); free(out); snprintf(error, error_cap, "Cannot rebuild %s column %u", rb_table_names[table_kind], target); return false; }
        free(out); out = next;
        if (!rb_tr2_parse(out, next_len, &cur)) { free(out); snprintf(error, error_cap, "Rebuilt TR2 parse failed"); return false; }
    }
    free(*data);
    *data = out; *size = cur.size;
    return true;
}
