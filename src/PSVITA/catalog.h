#ifndef GE2RB_CATALOG_H
#define GE2RB_CATALOG_H
#include "rb_format.h"
#include <stdbool.h>

typedef struct {
    uint16_t id, time, order, module_prefix;
    uint8_t type, variant, rank, field, category;
    int16_t picture;
    uint8_t icon_count;
    uint16_t icons[RB_MAX_ICONS];
    uint16_t chain[7];       /* survival phases 2..N (phase 1 is the root) */
    uint8_t chain_count;
    uint8_t survival_flag;
    const char *str[RB_LOCALES][RB_STR_FIELDS];
} RcMission;

typedef struct {
    uint8_t *data;
    size_t size;
    RcMission *items;
    unsigned count;
} RcCatalog;

bool rc_load(RcCatalog *cat);
void rc_close(RcCatalog *cat);
const RcMission *rc_find(const RcCatalog *cat, uint16_t id);

#endif
