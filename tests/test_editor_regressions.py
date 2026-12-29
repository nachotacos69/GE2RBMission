#!/usr/bin/env python3
"""Exercise actual Vita-only integration helpers on the host with small stubs.

Helpers are extracted unchanged from their source, not reimplemented. All I/O
uses disposable fixtures; no installed game, user project or rePatch is touched.
"""
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'src/PSVITA'


def function(source, name):
    match = re.search(r'^static [^\n;]*\b' + re.escape(name) + r'\([^;]*?\)\n\{', source, re.M)
    assert match, name
    start = match.start()
    # These helpers have balanced braces in their string literals/comments.
    end, depth = source.index('{', start) + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


COMMON = r'''
#include "rb_game.h"
#include "catalog.h"
#include "project_format.h"
#include "storage.h"
#include "log.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
void log_write(const char *fmt, ...) { (void)fmt; }
void log_warn(const char *fmt, ...) { (void)fmt; }
void log_error(const char *fmt, ...) { (void)fmt; }
void log_debug(const char *fmt, ...) { (void)fmt; }
static void put(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb"); assert(f);
    assert(fwrite(data, 1, size, f) == size); assert(!fclose(f));
}
static void check(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "rb"); assert(f);
    unsigned char *buf = malloc(size + 1); assert(buf);
    assert(fread(buf, 1, size + 1, f) == size);
    assert(!memcmp(buf, data, size)); free(buf); assert(!fclose(f));
}
'''


def project_tests(main):
    legacy = main[main.index('typedef struct {\n    uint32_t row;'):
                  main.index('static bool project_primary_valid;')]
    integration = main[main.index('static bool project_primary_valid;'):
                       main.index('static bool ensure_game(')]
    integration = integration.replace('static bool save_project(void)\n',
                                      'static bool real_save_project(void)\n', 1)
    wrapper_at = integration.index('static bool parse_project_file(')
    integration = (integration[:wrapper_at] + '''
static bool save_project(void) {
    return !force_save_failure && real_save_project();
}
''' + integration[wrapper_at:])
    return COMMON + r'''
#define DATA_DIR "data"
enum { ED_TITLE };
static RcCatalog catalog;
static RbEdit *edits, working;
static unsigned edit_count;
static char status[300];
static bool force_save_failure;
static bool save_project(void);
const RcMission *rc_find(const RcCatalog *c, uint16_t id) { (void)c; (void)id; return NULL; }
static const RcMission *catalog_free_twin(const RcCatalog *c, const RcMission *m) {
    (void)c; (void)m; return NULL;
}
static uint16_t catalog_max_mission_id(void) { return 21312; }
static void rebuild_visible(void) {}
''' + legacy + integration + function(main, 'find_edit') + '\n' + function(main, 'save_working_to_drafts') + '\n' + function(main, 'remove_clone_draft') + '\n' + function(main, 'copy_override_file') + r'''
static void clean(void) {
    const char *names[] = {"data/project.bin", "data/project.bin.prev", "data/project.bin.first"};
    for (unsigned i=0; i<3; ++i) remove(names[i]);
    edit_count=0; project_primary_valid=false; project_writable=false;
    force_save_failure=false; memset(edits, 0, RB_MAX_EDITS*sizeof(*edits));
}
static void legacy_file(const char *path, unsigned declared, unsigned stored) {
    unsigned char hdr[16] = "GE2RBD08";
    hdr[12]=(unsigned char)declared;
    FILE *f=fopen(path,"wb"); assert(f);
    assert(fwrite(hdr,1,16,f)==16);
    for (unsigned i=0;i<stored;++i) {
        RbEdit *e=calloc(1,sizeof(*e)); assert(e); e->id=(uint16_t)(562+i);
        assert(fwrite(e,sizeof(*e),1,f)==1); free(e);
    }
    assert(!fclose(f));
}
int main(void) {
    assert(!mkdir("data",0700));
    edits=calloc(RB_MAX_EDITS,sizeof(*edits)); assert(edits);
    /* Skipped catalog initialization cannot authorize a save. */
    put("data/project.bin","keep",4);
    assert(!save_project()); check("data/project.bin","keep",4);
    load_project(); assert(!project_writable && !edit_count);
    assert(!save_project()); check("data/project.bin","keep",4);
    clean(); load_project(); assert(project_writable && !edit_count);
    assert(save_project()); /* Legitimate new empty project. */
    project_writable=false; load_project(); assert(project_writable && !edit_count);
    clean();
    /* A truncated primary must not win over a complete backup or rotate it. */
    legacy_file("data/project.bin",2,1);
    legacy_file("data/project.bin.prev",2,2);
    struct stat before; assert(!stat("data/project.bin.prev",&before));
    load_project(); assert(project_writable && edit_count==2);
    struct stat after; assert(!stat("data/project.bin.prev",&after));
    assert(before.st_size==after.st_size);
    bool migrated=false; assert(parse_project_file("data/project.bin.prev",&migrated));
    assert(edit_count==2 && migrated);
    clean(); legacy_file("data/project.bin",2,1);
    load_project(); assert(!project_writable && !edit_count);
    assert(!save_project());
    clean(); load_project();
    edits[0].id=21313; edits[0].is_clone=1; edit_count=1;
    strcpy(edits[0].str[0][0],"saved");
    working=edits[0]; strcpy(working.str[0][0],"unsaved");
    force_save_failure=true;
    assert(!save_working_to_drafts());
    assert(edit_count==1 && !strcmp(edits[0].str[0][0],"saved"));
    working.id=21314;
    assert(!save_working_to_drafts()); assert(edit_count==1 && !find_edit(21314));
    assert(!remove_clone_draft(21313)); assert(edit_count==1 && find_edit(21313));
    /* Check deletion rollback at the beginning, middle and end of a list. */
    edit_count=3;
    for (unsigned i=0;i<3;++i) { edits[i].id=21313+i; edits[i].is_clone=1; }
    for (unsigned i=0;i<3;++i) {
        assert(!remove_clone_draft(21313+i)); assert(edit_count==3);
        for (unsigned j=0;j<3;++j) assert(edits[j].id==21313+j);
    }
    force_save_failure=false;
    assert(remove_clone_draft(21314)); assert(edit_count==2 && !find_edit(21314));
    assert(remove_clone_draft(21313)); assert(remove_clone_draft(21315));
    assert(!edit_count); project_writable=false; load_project();
    assert(project_writable && !edit_count);
    put("override-source","new-override",12);
    put("override-target","old-override",12);
    assert(!mkdir("override-target.tmp",0700));
    assert(!copy_override_file("override-source","override-target"));
    check("override-target","old-override",12);
    assert(!rmdir("override-target.tmp"));
    assert(copy_override_file("override-source","override-target"));
    check("override-target","new-override",12);
    free(edits); puts("Project integration: recovery, load guards and save/delete transactions passed");
    return 0;
}
'''


def publication_tests(game):
    return COMMON + r'''
#define PATCH_OUTPUT_DIR "."
#define PATCH_NEXT "patch.rdp.next"
#define SYSTEM_NEXT "system_update.res.next"
#define PATCH_PREV "patch.rdp.prev"
#define SYSTEM_PREV "system_update.res.prev"
#define RB_FSEEK64 fseek
static unsigned calls, fail_at;
static bool cancelled;
static int injected_rename(const char *a, const char *b) {
    if (++calls==fail_at) { errno=EACCES; return -1; }
    return rename(a,b);
}
static bool build_cancel_requested(void) { return cancelled; }
static void build_report(const char *phase, unsigned cur, unsigned total, bool cancel) {
    (void)phase; (void)cur; (void)total; (void)cancel;
}
#define rename injected_rename
''' + '\n'.join(function(game, n) for n in ('copy_stream', 'mkdir_ok', 'publish_pair', 'finish_output', 'restore_stock_pair')) + r'''
#undef rename
static void reset(unsigned mask) {
    const char *names[]={"patch.rdp", "system_update.res", PATCH_PREV, SYSTEM_PREV};
    for (unsigned i=0;i<4;++i) remove(names[i]);
    if(mask&1) put("patch.rdp","old-patch",9);
    if(mask&2) put("system_update.res","old-system",10);
    put(PATCH_NEXT,"new-patch",9); put(SYSTEM_NEXT,"new-system",10);
    calls=0;
}
int main(void) {
    for (unsigned mask=0;mask<4;++mask) {
        unsigned count=2+!!(mask&1)+!!(mask&2);
        for (unsigned fail=1;fail<=count;++fail) {
            reset(mask); fail_at=fail; assert(!publish_pair());
            if(mask&1) check("patch.rdp","old-patch",9); else assert(access("patch.rdp",F_OK));
            if(mask&2) check("system_update.res","old-system",10); else assert(access("system_update.res",F_OK));
        }
        reset(mask); fail_at=0; assert(publish_pair());
        check("patch.rdp","new-patch",9); check("system_update.res","new-system",10);
    }
    /* Reject a non-file target without touching its partner. */
    reset(1); assert(!mkdir("system_update.res",0700));
    assert(!publish_pair()); check("patch.rdp","old-patch",9);
    assert(!rmdir("system_update.res"));
    reset(3);
    assert(!remove(PATCH_NEXT)); assert(!mkdir(PATCH_NEXT,0700));
    assert(!publish_pair());
    check("patch.rdp","old-patch",9); check("system_update.res","old-system",10);
    assert(!rmdir(PATCH_NEXT));
    reset(3); fail_at=0;
    put("stock-patch","stock-patch-data",16);
    RbGame g={0}; g.patch=fopen("stock-patch","rb"); assert(g.patch);
    g.sys_buf=(uint8_t *)"stock-system"; g.sys_size=12;
    char message[256];
    assert(restore_stock_pair(&g,message,sizeof(message)));
    check("patch.rdp","stock-patch-data",16); check("system_update.res","stock-system",12);
    cancelled=true;
    assert(!restore_stock_pair(&g,message,sizeof(message)));
    check("patch.rdp","stock-patch-data",16); check("system_update.res","stock-system",12);
    fclose(g.patch);
    puts("Publication: every rename failure, missing/untouched targets and empty-project restore passed");
    return 0;
}
'''


def label_tests(main):
    definitions = main[main.index('typedef enum { RANKS_DIFFICULTY'):main.index('enum { ED_TITLE')]
    # Render precisely the production heading prefix, with UI calls stubbed.
    heading = function(main, 'draw_browser').split('    ui_text_box(', 1)[0] + '\n    return strdup(head);\n}'
    heading = heading.replace('static void draw_browser(void)', 'static char *heading(void)')
    return COMMON + definitions + '\n' + function(main, 'rank_label') + r'''
static unsigned edit_count;
static void ui_begin(void) {}
''' + heading + r'''
int main(void) {
    for (order_sel=0;order_sel<ORDER_COUNT;++order_sel) {
        for (rank_sel=0;rank_sel<order_defs[order_sel].rank_count;++rank_sel) {
            char scratch[48]="POISON";
            const char *expected=rank_label(order_sel,rank_sel+1,scratch,sizeof(scratch));
            for(unsigned repeat=0;repeat<3;++repeat) {
                char *actual=heading(); assert(strstr(actual,expected)); free(actual);
            }
        }
    }
    puts("Browser: every order/rank heading passed"); return 0;
}
'''


def main():
    editor = (SRC / 'main.c').read_text()
    game = (SRC / 'rb_game.c').read_text()
    # Initialization failures must not reach an unconditional shutdown save.
    shutdown = editor[editor.rindex('    audio_end();'):]
    assert 'save_project();' not in shutdown
    base = Path(os.environ.get('TMPDIR', '/data/data/com.termux/files/usr/tmp/opencode'))
    with tempfile.TemporaryDirectory(prefix='ge2rb-regression-', dir=base) as tmp:
        for name, source, extra in (
            ('project', project_tests(editor), ['rb_format.c', 'project_format.c', 'storage.c',
                'vendor/miniz/miniz.c', 'vendor/miniz/miniz_tdef.c', 'vendor/miniz/miniz_tinfl.c']),
            ('publication', publication_tests(game), []),
            ('labels', label_tests(editor), []),
        ):
            case = Path(tmp) / name
            case.mkdir()
            source_path = case / 'test.c'
            source_path.write_text(source)
            exe = case / 'test'
            subprocess.run(['cc', '-std=gnu11', '-O2', '-g', '-Wall', '-Wextra',
                '-Wno-unused-function', '-Wno-unused-variable', '-ffunction-sections',
                '-fdata-sections', '-Wl,--gc-sections', '-I', str(SRC), str(source_path),
                *(str(SRC / f) for f in extra), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], cwd=case, check=True)


if __name__ == '__main__':
    main()
