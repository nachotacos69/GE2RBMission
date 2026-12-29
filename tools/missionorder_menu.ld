/* All targets belong to segment 0 of the hash-guarded PCSE00789 module.
 * ARM import stubs use BLX; native Thumb bodies use B.W. */
ENTRY(menu_count)
SECTIONS {
  .text 0x8102e860 : { *(.text) }
  /DISCARD/ : { *(.ARM.attributes) *(.comment) }
  ASSERT(SIZEOF(.text) <= 0x79c, "Mission Order shim exceeds stock text VA tail")
}
stock_count_body = 0x81000bfe;
stock_lookup_body = 0x81000af8;
stock_memcpy = 0x81023584;
stock_text = 0x81023474;
stock_forward_rank = 0x810020cc;
stock_forward_direct = 0x810020a8;
stock_back_rank = 0x810023d0;
stock_back_direct = 0x810023c8;
stock_difficulty_switch = 0x8101e704;
stock_difficulty_end = 0x8101e954;
stock_restore_continue = 0x8101ed56;
