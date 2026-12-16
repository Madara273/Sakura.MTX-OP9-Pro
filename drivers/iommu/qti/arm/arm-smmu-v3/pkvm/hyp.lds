
SECTIONS {
 .hyp.text : {
  __hyp_section_.hyp.text = .;
  *(.text .text.*)
 }
 .hyp.bss : {
  __hyp_section_.hyp.bss = .;
  *(.bss .bss.*)
 }
 .hyp.rodata : {
  __hyp_section_.hyp.rodata = .;
  *(.rodata .rodata.*)
 }
 .hyp.event_ids : {
  __hyp_section_.hyp.event_ids = .;
  *(SORT(.hyp.event_ids.*))
  *(.hyp.printk_fmt_offset)
 }
 .hyp.data : {
  __hyp_section_.hyp.data = .;
  *(.data .data.*)
 }
 .hyp.printk_fmts : {
  __hyp_printk_fmts_start = .;
  *(.hyp.printk_fmts)
  __hyp_printk_fmts_end = .;
 }
 .hyp.patchable_function_entries : {
  __hyp_section_.hyp.patchable_function_entries = .;
  *(__patchable_function_entries __patchable_function_entries.*)
 }
}
