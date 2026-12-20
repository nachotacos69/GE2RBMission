#include "rb_game.h"
#include "rb_format.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_mission_strings(const RbKst docs[RB_LOCALES], uint16_t id, RbEdit *e)
{
    static char scratch[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    for (int l = 0; l < RB_LOCALES; ++l)
        for (int f = 0; f < RB_STR_FIELDS; ++f) {
            const char *s = rb_kst_text(&docs[l], id, rb_string_offsets[f], scratch[l][f], sizeof(scratch[l][f]));
            snprintf(e->str[l][f], rb_string_caps[f], "%s", s);
        }
}
int main(void)
{
    RbGame g; char err[256] = "";
    if (!rb_game_open(&g, err, sizeof(err))) { printf("open fail: %s\n", err); return 1; }
    uint8_t *kdata[RB_LOCALES] = {0}; size_t ksizes[RB_LOCALES] = {0}; RbKst k[RB_LOCALES];
    if (!rb_game_kst(&g, kdata, ksizes, k, err, sizeof(err))) { printf("kst fail: %s\n", err); return 1; }
    RbEdit edits[3]; memset(edits, 0, sizeof(edits));
    RbEdit *e = &edits[0];
    e->id = 562; e->is_clone = 0; e->kst_dirty = 1; e->meta_dirty = 1; e->time = 1801; e->type = 0; e->variant = 4; e->rank = 1; e->field = 13;
    copy_mission_strings(k, 562, e);
    snprintf(e->str[0][0], rb_string_caps[0], "Whetstone Tested");
    snprintf(e->str[1][0], rb_string_caps[0], "Pierre testee");
    snprintf(e->str[2][1], rb_string_caps[1], "Briefing modifiee en francais.");
    RbEnemies en;
    if (!rb_game_enemies_load(&g, 562, &en, err, sizeof(err))) { printf("enemy load fail: %s\n", err); return 1; }
    e->enemy_dirty = 1;
    e->enemy_count = (uint8_t)(en.rows < RB_MAX_ENEMIES ? en.rows : RB_MAX_ENEMIES);
    for (unsigned r = 0; r < e->enemy_count; ++r)
        for (int l = 0; l < RB_LOCALES; ++l) snprintf(e->enemy[r][l], 64, "%s", en.display[r][l]);
    if (en.rows) snprintf(e->enemy[0][0], 64, "Renamed Boxfish");
    /* Override donor enemy 1 HP and quest row 1 class/count/volume. */
    uint8_t hpv[4] = {0x40,0xe2,0x01,0x00}; /* 123456 */
    rb_override_set(e, RB_TAB_EN_BASE, en.ids[0], 4, 0, hpv, 4);
    uint8_t cls = 2, num = 3;
    rb_override_set(e, RB_TAB_QUEST_FLOW, 1, 12, 0, &cls, 1);
    rb_override_set(e, RB_TAB_QUEST_FLOW, 1, 13, 0, &num, 1);
    rb_override_set(e, RB_TAB_QUEST_FLOW, 1, 14, 0, "FIX_Enemy_Entry_0008", 21);

    RbEdit *c = &edits[1];
    c->id = 30562; c->donor = 562; c->is_clone = 1; c->kst_dirty = 1;
    copy_mission_strings(k, 562, c);
    snprintf(c->str[0][0], rb_string_caps[0], "Cloned Whetstone");
    snprintf(c->str[1][0], rb_string_caps[0], "Clone de Whetstone");
    c->enemy_dirty = 1; c->enemy_count = e->enemy_count;
    for (unsigned r = 0; r < c->enemy_count; ++r)
        for (int l = 0; l < RB_LOCALES; ++l) snprintf(c->enemy[r][l], 64, "%s", en.display[r][l]);
    if (en.rows) snprintf(c->enemy[0][0], 64, "Clone Boxfish");
    uint8_t chp[4] = {0x5e,0x64,0x03,0x00}; /* 222302 */
    rb_override_set(c, RB_TAB_EN_BASE, en.ids[0], 4, 0, chp, 4);
    uint8_t cnum = 1;
    rb_override_set(c, RB_TAB_QUEST_FLOW, 1, 13, 0, &cnum, 1);
    rb_game_enemies_free(&en);

    /* Cross-module class replacement/deletion, explicit spawn deletion and BGM replacement. */
    RbEdit *f = &edits[2];
    f->id = 21128; f->kst_dirty = 0; f->enemy_dirty = 1;
    f->time = 1801; f->type = 1; f->variant = 4; f->rank = 15; f->field = 4;
    copy_mission_strings(k, 21128, f);
    f->class_op_count = 2;
    f->class_ops[0] = (RbClassOp){1, 6, 562, 3};
    f->class_ops[1] = (RbClassOp){2, 4, 0, 0};
    f->deleted_quests[6] = 1;
    f->bgm_dirty = 1;
    for (int i = 0; i < 5; ++i) f->bgm[i] = (uint16_t)(10 + i);

    /* Preview path must hide deleted spawns and remap surviving class IDs. */
    RbEncounter *pv = calloc(1, sizeof(*pv));
    RbEdit pv_edit; memset(&pv_edit, 0, sizeof(pv_edit));
    pv_edit.id = 562; pv_edit.enemy_dirty = 1; pv_edit.class_op_count = 1;
    pv_edit.class_ops[0] = (RbClassOp){2, 2, 0, 0};
    pv_edit.deleted_quests[1] = 1;
    if (!pv || !rb_game_encounter_load(&g, 562, pv, err, sizeof(err))) {
        printf("preview load fail: %s\n", err); free(pv); return 1;
    }
    rb_game_encounter_apply_view(pv, &pv_edit);
    if (!pv->tab[RB_TAB_EN_BASE].present || !pv->tab[RB_TAB_QUEST_FLOW].present ||
        pv->tab[RB_TAB_EN_BASE].tr2.count != 2 || pv->tab[RB_TAB_QUEST_FLOW].tr2.count != 2) {
        printf("preview transform mismatch\n"); rb_game_encounter_free(pv); free(pv); return 1;
    }
    rb_game_encounter_free(pv); free(pv);

    char msg[256] = "";
    bool ok = rb_game_build(&g, edits, 3, msg, sizeof(msg));
    printf("build %d: %s\n", ok, msg);
    for (int l = 0; l < RB_LOCALES; ++l) free(kdata[l]);
    rb_game_close(&g);
    return ok ? 0 : 1;
}
#include "log.h"
#include <stdarg.h>
void log_write(const char *fmt, ...) { (void)fmt; }
void log_warn(const char *fmt, ...) { (void)fmt; }
void log_error(const char *fmt, ...) { (void)fmt; }
void log_debug(const char *fmt, ...) { (void)fmt; }
