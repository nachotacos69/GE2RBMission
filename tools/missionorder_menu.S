/* PCSE00789 01.01 only. Linked into the unused VA gap AFTER stock segment 0.
 * Every reference is PC-relative within segment 0. No new loader relocations,
 * absolute pointers, internal KST types or parser allocations are introduced.
 * Public helper labels are also used by the instruction-emulation tests. */
.syntax unified
.arch armv7-a
.thumb
.section .text,"ax",%progbits

.macro function name
    .balign 2
    .global \name
    .type \name, %function
    .thumb_func
\name:
.endm

/* UI identity 6 -> existing parser type 2, category 7. Keep the native
 * prologues/stack arguments exactly intact (lookup has a fifth argument). */
function menu_count
    cmp r1, #6
    itt eq
    moveq r1, #2
    moveq r2, #7
    push {r4, r5, r6, lr}
    sub sp, sp, #8
    b.w stock_count_body

function menu_lookup
    cmp r1, #6
    itt eq
    moveq r1, #2
    moveq r2, #7
    push.w {r4, r5, r6, r7, r8, lr}
    b.w stock_lookup_body

/* Remembered selection lookup was unbounded in stock. Check the count before
 * reading a slot, including when a deleted clone made the saved index stale. */
function menu_saved_id
    cmp r1, #6
    itt eq
    moveq r1, #2
    moveq r2, #7
    cmp r1, #5
    bhi saved_empty
    subs r2, r2, #1
    cmp r2, #14
    bhi saved_empty
    cmp r3, #159
    bhi saved_empty
    movw r12, #0x70bc
    mla r0, r1, r12, r0
    movw r12, #0x784
    mla r0, r2, r12, r0
    ldr.w r12, [r0, #0x780]
    cmp r3, r12
    bhs saved_empty
    add.w r3, r3, r3, lsl #1
    ldr.w r0, [r0, r3, lsl #2]
    cbz r0, saved_empty
    ldrsh.w r0, [r0]
    bx lr
saved_empty:
    movs r0, #0
    bx lr

/* Highest REAL Extras category. Skip only the reserved custom category 7;
 * do not hide a legitimately populated category 6 or change stock labels. */
function menu_extras_highest
    movw r1, #0xe8f8
    add r1, r0
    movs r0, #0
    movs r2, #1
extras_scan:
    cmp r2, #7
    beq extras_next
    ldr r3, [r1]
    cmp r3, #0
    it gt
    movgt r0, r2
extras_next:
    addw r1, r1, #0x784
    adds r2, r2, #1
    cmp r2, #16
    blt extras_scan
    bx lr

/* Initial type-enable vector memcpy call. sl is the native context + 0x24000.
 * The vector has 16 bytes, not six; byte 6 is already copied by all UI clones. */
function menu_enable_copy
    push {r4, r5, r6, lr}
    mov r4, r0
    mov r5, r1
    mov r6, r2
    ldr.w r0, [r10, #0xcb0]
    movs r1, #6
    movs r2, #1
    bl menu_count
    cmp r0, #0
    ite gt
    movgt r0, #1
    movle r0, #0
    strb r0, [r5, #6]
    mov r0, r4
    mov r1, r5
    mov r2, r6
    blx stock_memcpy
    pop {r4, r5, r6, pc}

/* Six original source-code-text keys remain untouched. The seventh label is
 * UTF-8, matching main_EE61E4DF / tr2GetUtf8StringAHR output (not TR2 storage).
 * It works in every locale, even with stock resources and no custom drafts.
 * r5 is the native constructor's row index; r2 is its 256-byte text buffer. */
function menu_label
    cmp r5, #6
    beq custom_label
    push {r4, lr}
    blx stock_text
    pop {r4, pc}
custom_label:
    adr.w r1, menu_custom_text
    movs r3, #16
label_copy:
    ldrb r0, [r1], #1
    strb r0, [r2], #1
    subs r3, r3, #1
    bne label_copy
    bx lr
.balign 4
.global menu_custom_text
menu_custom_text:
    .asciz "Custom Missions"

/* Native forward/back tests skip the rank submenu for types 3/5. Add UI 6,
 * whose custom bucket is one list; no phantom category/rank row is exposed. */
function menu_forward
    cmp r1, #3
    beq forward_direct
    cmp r1, #5
    beq forward_direct
    cmp r1, #6
    beq forward_direct
    b.w stock_forward_rank
forward_direct:
    b.w stock_forward_direct

function menu_back
    cmp r1, #3
    beq back_direct
    cmp r1, #5
    beq back_direct
    cmp r1, #6
    beq back_direct
    b.w stock_back_rank
back_direct:
    b.w stock_back_direct

/* Request-state 2 dispatch: stock switch remains stock for types 0..5.
 * The custom virtual type has one list if its bucket contains any missions. */
function menu_difficulty
    ldr.w r1, [r2, #0xa8]
    cmp r1, #6
    bne difficulty_stock
    ldr.w r0, [r2, #0xb0]
    movs r1, #6
    movs r2, #1
    bl menu_count
    cmp r0, #0
    ite gt
    movgt r0, #1
    movle r0, #0
    ldr r1, [r4]
    addw r1, r1, #0x29d
    movs r2, #0
    str r2, [r1]
    str r2, [r1, #4]
    str r2, [r1, #8]
    str r2, [r1, #12]
    strb r0, [r1]
    b.w stock_difficulty_end
difficulty_stock:
    b.w stock_difficulty_switch

/* Restore UI state before the native saved-ID check and model writes.
 * Migrate old Extras/category-7 selections, clamp the old empty category-6
 * selection, reject invalid types, and leave no-custom saves on Standard.
 * Native live regs: r6=type, r8=zero-based rank, r7=index, r9=parser. */
function menu_restore
    cmp r6, #2
    bne restore_type
    cmp.w r8, #6
    bne restore_extras
    movs r6, #6
    mov.w r8, #0
    b restore_type
restore_extras:
    mov r0, r9
    bl menu_extras_highest
    cmp r0, #0
    ble restore_reset
    cmp r8, r0
    blo restore_type
    mov.w r8, #0
    movs r7, #0
restore_type:
    cmp r6, #6
    bhi restore_reset
    bne restore_done
    mov r0, r9
    movs r1, #6
    movs r2, #1
    bl menu_count
    cmp r0, #0
    ble restore_reset
    mov.w r8, #0
    b restore_done
restore_reset:
    movs r6, #0
    movs r7, #0
    mov.w r8, #0
restore_done:
    add.w r2, r8, #1
    b.w stock_restore_continue
