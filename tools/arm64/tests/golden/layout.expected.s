	.section	.text.walk,"ax",@progbits
	.globl	walk                            // -- Begin function walk
	.p2align	2
	.type	walk,@function
walk:                                   // @walk
// %bb.0:
	sub	sp, sp, #48
	mov	w8, w0
	stp	x20, x19, [sp, #32]             // 16-byte Folded Spill
	add	x20, sp, #4
	ldr	x9, [x8]
	ldr	w8, [x8, #8]
	stp	x30, x21, [sp, #16]             // 16-byte Folded Spill
	mov	w21, w20
	mov	w0, w20
	mov	x19, x30
	str	x9, [x21]
	str	w8, [x21, #8]
	add	w8, w20, #4
	str	w1, [x21]
	ldr	w1, [x8]
	bl	sink
	mov	x30, x19
	adrp	x9, :got:where
	ldr	x9, [x9, :got_lo12:where]
	hint	#7
	ldr	w8, [x21]
	str	w30, [x9]
	cbz	w8, .LBB0_2
// %bb.1:
	add	w8, w8, #4
	add	w9, w20, #8
	ldr	w8, [x8]
	ldrsb	w9, [x9]
	add	w0, w8, w9
	b	.LBB0_3
.LBB0_2:
	mov	w0, wzr
.LBB0_3:
	ldp	x20, x19, [sp, #32]             // 16-byte Folded Reload
	ldp	x30, x21, [sp, #16]             // 16-byte Folded Reload
	add	sp, sp, #48
	ret
.Lfunc_end0:
	.size	walk, .Lfunc_end0-walk
                                        // -- End function
	.section	.text.albw_layout_init,"ax",@progbits
	.p2align	2                               // -- Begin function albw_layout_init
	.type	albw_layout_init,@function
albw_layout_init:                       // @albw_layout_init
	.cfi_startproc
// %bb.0:                               // %entry
	adrp	x8, :got:head
	adrp	x9, :got:table
	ldr	x8, [x8, :got_lo12:head]
	ldr	x9, [x9, :got_lo12:table]
	str	w8, [x8]
	str	w8, [x9]
	ret
.Lfunc_end1:
	.size	albw_layout_init, .Lfunc_end1-albw_layout_init
	.cfi_endproc
                                        // -- End function
	.type	head,@object                    // @head
	.section	.data.head,"aw",@progbits
	.globl	head
	.p2align	2, 0x0
head:
	.word	0
	.word	7                               // 0x7
	.byte	104                             // 0x68
	.zero	3
	.size	head, 12

	.type	table,@object                   // @table
	.section	.bss.table,"aw",@nobits
	.globl	table
	.p2align	2, 0x0
table:
	.zero	8
	.size	table, 8

	.type	albw_layout_init_entry,@object  // @albw_layout_init_entry
	.section	albw_layout_fixups,"aw",@progbits
	.p2align	3, 0x0
albw_layout_init_entry:
	.xword	albw_layout_init
	.size	albw_layout_init_entry, 8

	.section	".note.GNU-stack","",@progbits
