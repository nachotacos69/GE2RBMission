#ifndef GE2RB_FORMAT_H
#define GE2RB_FORMAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Multi-language PS Vita Pres envelopes store 3 locale directory tables in
 * PCSE00789. Shared-directory envelopes (0x1c == 1) are expanded to 3. */
#define RB_LOCALES 3
#define RB_STR_FIELDS 5
#define RB_MAX_STR 800
#define RB_MAX_ENEMIES 12
#define RB_MAX_EDITS 64
#define RB_MAX_ICONS 64
#define RB_MAX_OVERRIDES 192
#define RB_OVERRIDE_BYTES 128
#define RB_TABLE_COUNT 13
#define RB_MAX_CLASS_OPS 12
#define RB_SPAWN_POINTS 8
#define RB_SPAWN_NAME 40

enum {
    RB_TAB_EN_BASE = 0, RB_TAB_EN_ATK, RB_TAB_EN_DEF, RB_TAB_EN_HIT_ATK,
    RB_TAB_EN_HIT_DEF, RB_TAB_EN_MAT, RB_TAB_EN_ORACLE, RB_TAB_EN_TRIG_GROUP,
    RB_TAB_VIRTUAL_MOTION, RB_TAB_QUEST_FLOW, RB_TAB_ENEMY_ENTRY,
    RB_TAB_DIG, RB_TAB_EN_GROUP
};
extern const char *const rb_table_names[RB_TABLE_COUNT];

typedef struct {
    uint32_t row;            /* TR2 record ID */
    uint16_t donor_mission;  /* 0 = target module row; nonzero = donor class override */
    uint16_t donor_class;
    uint8_t table, column, offset, size;
    uint8_t locale;          /* 0xFF all locales, or 0..2 */
    uint8_t reserved[3];
    uint8_t value[RB_OVERRIDE_BYTES];
} RbOverride;

typedef struct {
    uint8_t action;          /* 1=replace, 2=delete, 3=add from donor */
    uint8_t target;          /* target class ID 1..9 (0 for add) */
    uint16_t donor_mission;  /* enemies.vdb donor mission ID */
    uint16_t donor_class;    /* enemies.vdb class ID */
} RbClassOp;

/* Mission Link Support Device (article + lsd.tr2 effect row). */
typedef struct {
    int16_t start_time;
    int16_t duration_time;   /* -1 = unlimited */
    int16_t efficacy_id;
    int16_t efficacy_param;
    int16_t target_id;
    int16_t target_param;
    int16_t condition_id;
    int16_t condition_param;
    uint8_t probability;
    uint8_t reserved;
} RbLsdEffect;

typedef struct {
    int16_t attack[7];
    RbLsdEffect effects[3];
    uint8_t effect_count;
    uint8_t reserved;
} RbLsdDevice;

/* Editable mission draft. Strings are UTF-8 and limited to the capacities
 * copied by godDB_copyMissionFromDB: title 64, briefing 800, labels 80. */
typedef struct {
    uint16_t id;
    uint16_t donor;          /* non-zero for a custom clone */
    uint8_t is_clone;
    uint8_t kst_dirty;       /* row/string changes need KST rebuild */
    uint8_t meta_dirty;      /* time/type/variant/rank/field changed */
    uint8_t enemy_dirty;     /* module/encounter edits present */
    uint16_t time;
    uint8_t type, variant, rank, field;
    uint8_t enemy_count;
    uint8_t override_count;
    uint8_t reserved[2];
    char str[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    char enemy[RB_MAX_ENEMIES][RB_LOCALES][64];
    RbOverride overrides[RB_MAX_OVERRIDES];
    RbClassOp class_ops[RB_MAX_CLASS_OPS];
    uint8_t class_op_count;
    uint8_t bgm_dirty;
    uint16_t bgm[5];
    uint8_t deleted_quests[256];
    uint8_t lsd_dirty;       /* apply lsd_device / custom device to KST +0xec/+0xee */
    uint8_t lsd_custom[2];   /* slot 0/1 uses custom device below */
    uint8_t lsd_pad;
    uint16_t lsd_device[2];  /* stock article IDs when lsd_custom[slot] == 0 */
    RbLsdDevice lsd[2];
    uint8_t reward_dirty;    /* apply mission reward arrays below */
    uint8_t reward_pad[3];
    uint16_t reward_id[32];
    uint8_t reward_weight[32];
    uint8_t reward_qty[32];
    uint8_t reward_extra[32];
    uint8_t icon_dirty;      /* legacy support-NPC array at mission.kst +0x11c */
    uint8_t icon_count;
    uint8_t icon_pad[2];
    uint16_t icons[RB_MAX_ICONS];
    uint8_t enemy_icon_dirty;/* apply Aragami icon list at mission.kst +0xf8 */
    uint8_t enemy_icon_count;/* 1..5 selected icon frames */
    uint8_t enemy_icon_pad[2];
    uint8_t enemy_icons[5];  /* AvatarCard_Aragami frames 0..96 */
    uint8_t survival_dirty;  /* apply survival chain root fields +0x102/+0x110/+0x112 */
    uint8_t survival_count;  /* 0..7 phases after phase 1 (root is phase 1) */
    uint8_t survival_flag;   /* root flag byte at +0x112 (1 for new chains) */
    uint8_t survival_pad;
    uint16_t survival_phases[7]; /* phase 2..N mission IDs in selection order */
    uint8_t player_count_dirty; /* apply solo vs 4-player/NPC roster to KST +0x11c */
    uint8_t player_count;       /* 1 = solo (empty roster), 4 = 4-player / NPC roster */
    uint8_t spawn_dirty;        /* apply module group-6 StartVolumeName_str entries */
    uint8_t spawn_pad;
    char spawn_points[RB_SPAWN_POINTS][RB_SPAWN_NAME];
} RbEdit;

static inline const char *rb_edit_string(const RbEdit *e, int lang, int field)
{
    return e->str[lang][field];
}

extern const uint16_t rb_string_offsets[RB_STR_FIELDS];
extern const uint16_t rb_string_caps[RB_STR_FIELDS];
extern const char *const rb_string_names[RB_STR_FIELDS];

/* blz4: 32-byte header (magic, expanded size, MD5), rotated 64 KiB zlib blocks */
bool rb_blz4_is(const uint8_t *src, size_t size);
uint8_t *rb_blz4_decode(const uint8_t *src, size_t src_size, size_t expected);
uint8_t *rb_blz4_encode(const uint8_t *src, size_t src_size, size_t *out_size);

/* In-memory Pres envelope parsing and TOC patching */
typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t stored_tables;
    uint32_t total_languages;
    bool shared;
    uint32_t data_start;
    uint32_t link_loc, link_size;
    uint32_t table_off[6];
    uint32_t table_size[6];
} RbRes;

typedef struct {
    uint32_t toc_off;
    uint32_t location, units, names_ptr, parts, expanded;
    uint32_t group, slot, table_index;
} RbEntry;

bool rb_res_parse(uint8_t *data, size_t size, RbRes *out);
bool rb_res_find(const RbRes *res, uint32_t lang, int group, const char *label, RbEntry *out);
bool rb_res_find_prefix(const RbRes *res, uint32_t lang, int group, const char *prefix, RbEntry *out);
bool rb_res_find_endswith(const RbRes *res, uint32_t lang, int group, const char *suffix, RbEntry *out);
bool rb_res_get_entry(const RbRes *res, uint32_t lang, int group, uint32_t slot, RbEntry *out);
bool rb_res_label(const RbRes *res, const RbEntry *entry, char *out, size_t cap);
bool rb_res_patch(uint8_t *data, const RbEntry *entry, uint32_t location, uint32_t units, uint32_t expanded);
bool rb_res_patch_all(uint8_t *data, const RbRes *res, int group, const char *label,
                      uint32_t location, uint32_t units, uint32_t expanded);
bool rb_res_patch_slot_all(uint8_t *data, const RbRes *res, int group, uint32_t slot,
                           uint32_t location, uint32_t units, uint32_t expanded);
bool rb_res_rename_slot_all(uint8_t *data, const RbRes *res, int group, uint32_t slot,
                            const char *new_name, char *error, size_t error_cap);
bool rb_res_rename_label(uint8_t *data, const RbRes *res, const char *old_label,
                         const char *new_label, char *error, size_t error_cap);
bool rb_res_rewrite_names(uint8_t *data, const RbRes *res, const char *old_text,
                          const char *new_text, char *error, size_t error_cap);
uint8_t *rb_res_read_inline(const RbRes *res, const RbEntry *entry, size_t *out_size);

/* KST */
typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t stride, count, bm_off, rows_off, pages, max_id;
} RbKst;

bool rb_kst_parse(uint8_t *data, size_t size, RbKst *out);
bool rb_kst_row(const RbKst *kst, uint16_t id, const uint8_t **row, uint32_t *rank);
/* Editor signature, including hidden Survival phases; shared by KST/TR2 cleanup. */
bool rb_kst_row_is_custom_clone(const RbKst *kst, uint16_t id);
const char *rb_kst_text(const RbKst *kst, uint16_t id, uint32_t field_off,
                        char *scratch, size_t scratch_size);
uint16_t rb_kst_free_reference_id(const RbKst *kst, uint16_t donor_id);
bool rb_kst_build(const RbKst orig[RB_LOCALES], const RbEdit *edits, unsigned edit_count,
                  const uint16_t *clone_module_refs,
                  const uint16_t *lsd_device_overrides,
                  uint8_t *out[RB_LOCALES], size_t out_size[RB_LOCALES],
                  char *error, size_t error_cap);
void rb_kst_free_outputs(uint8_t *out[RB_LOCALES]);

/* TR2 */
#define RB_TR2_MAX_COLUMNS 128
typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t count, fields;
    struct {
        uint32_t pos, offsets_pos, flags, size, expanded;
        uint32_t width;
        char name[48];
        char type[16];
    } col[RB_TR2_MAX_COLUMNS];
} RbTr2;

bool rb_tr2_parse(uint8_t *data, size_t size, RbTr2 *out);
int rb_tr2_column(const RbTr2 *tr2, const char *name);
int rb_tr2_row_index(const RbTr2 *tr2, uint32_t id);
const uint8_t *rb_tr2_cell(const RbTr2 *tr2, int col, uint32_t row, uint32_t *len);
const char *rb_tr2_text(const RbTr2 *tr2, int col, uint32_t row, char *buf, size_t cap);
bool rb_tr2_rebuild(const RbTr2 *orig, int replace_col, uint32_t row_count,
                    const char *const replacement[], uint8_t **out, size_t *out_len);
bool rb_tr2_rebuild_raw(const RbTr2 *orig, int replace_col, uint32_t row_count,
                        const uint8_t *const replacement[], const uint32_t replacement_len[],
                        uint8_t **out, size_t *out_len);
bool rb_tr2_build_custom(const RbTr2 *orig, uint32_t row_count, const uint32_t *ids,
                         const uint8_t *const *cells, const uint32_t *lens,
                         uint8_t **out, size_t *out_len);
int rb_table_index(const char *name);
/* Synthetic quest-flow row stored in one scoped override with column 254.
 * This keeps project format 07 compatibility while allowing extra spawn rows
 * (for example Q1 Hannibal and Q2 Caligula) to be added without changing the
 * stock TR2 table layout. */
#define RB_QUEST_ADD_COLUMN 254
#define RB_MAX_QUEST_ADDS 24
typedef struct {
    uint32_t id;
    uint32_t start_time;
    uint16_t start_cond;
    uint8_t prereq_count;
    uint8_t prereq_ids[6], prereq_states[6];
    uint32_t climax_time;
    uint16_t climax_cond;
    uint8_t climax_vitality;
    uint32_t end_time;
    uint16_t end_cond;
    uint8_t defeat_number, defeat_family;
    uint8_t delay, class_id, number;
    char volume[64];
    uint8_t goal, reserve, no_notice, release, state;
} RbQuestRowDef;
bool rb_quest_row_encode(const RbQuestRowDef *row, uint8_t *out, size_t cap, size_t *len);
bool rb_quest_row_decode(const uint8_t *data, size_t len, RbQuestRowDef *row);
bool rb_quest_add_find(const RbEdit *edit, uint32_t row_id, RbQuestRowDef *out);
bool rb_quest_add_save(RbEdit *edit, uint32_t row_id, const RbQuestRowDef *row);
bool rb_quest_add_remove(RbEdit *edit, uint32_t row_id);
bool rb_override_set(RbEdit *edit, int table, uint32_t row, int column,
                     unsigned offset, const void *value, unsigned size);
bool rb_override_set_scoped(RbEdit *edit, int table, uint32_t row, int column,
                            unsigned offset, uint16_t donor_mission, uint16_t donor_class,
                            int locale, const void *value, unsigned size);
bool rb_override_remove(RbEdit *edit, int table, uint32_t row, int column, unsigned offset);
bool rb_override_remove_scoped(RbEdit *edit, int table, uint32_t row, int column,
                               unsigned offset, uint16_t donor_mission, uint16_t donor_class,
                               int locale);
const RbOverride *rb_override_find(const RbEdit *edit, int table, uint32_t row, int column, unsigned offset);
bool rb_tr2_apply_overrides(uint8_t **data, size_t *size, int table_kind,
                            const RbOverride *overrides, unsigned override_count,
                            int locale, uint16_t donor_mission, uint16_t donor_class,
                            char *error, size_t error_cap);

#endif
