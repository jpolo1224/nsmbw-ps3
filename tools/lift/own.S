# The game's lengths and square roots as a PS3 does them best. The Wii takes a quick guess at 1 / root and betters it; the
# PS3's guess is a worse one, and a root and a division instead cost 160 steps. tools/lift/own.sh makes own.inc of this.
# r3, r4: places of three floats; f1 gives back. r13 + 1976 holds 1.0 (lift.h: ctx::ONE).
	.machine "cell"
length:			# 801C14C0: the length of (r3)
	clrldi	3, 3, 32
	lfs	0, 0(3)
	lfs	1, 8(3)
	lfs	2, 4(3)
	fmuls	0, 0, 0
	fmuls	2, 2, 2
	fmadds	1, 1, 1, 0
	fadds	1, 1, 2
	fsqrts	1, 1
	blr
direction:		# 801C1470: (r3) made as long as 1, to (r4)
	clrldi	3, 3, 32
	clrldi	4, 4, 32
	li	5, 16
	li	6, 4
	lvlx	0, 0, 3
	lvrx	1, 5, 3
	vspltisw 2, -1
	vor	0, 0, 1
	vslw	2, 2, 2		# -0
	vspltisw 3, 1
	vmaddfp	4, 0, 0, 2	# squares
	vcfsx	10, 3, 0	# 1
	vcfsx	11, 3, 1	# 1/2
	li	7, 8
	vsldoi	5, 4, 4, 4
	vsldoi	6, 4, 4, 8
	lvsr	12, 0, 4
	vaddfp	5, 5, 4
	vaddfp	5, 5, 6		# their sum
	vrsqrtefp 7, 5
	vmaddfp	8, 7, 5, 2	# n g
	vmaddfp	9, 7, 11, 2	# g / 2
	vnmsubfp 8, 8, 7, 10	# 1 - n g g
	vmaddfp	7, 8, 9, 7
	vspltw	7, 7, 0
	vmaddfp	0, 0, 7, 2
	vperm	0, 0, 0, 12
	stvewx	0, 0, 4
	stvewx	0, 6, 4
	stvewx	0, 7, 4
	blr
search:			# 802E1C88: where the text (r4) first stands in the text (r3), or 0; eight letters at a time
	clrldi	3, 3, 32
	clrldi	4, 4, 32
	cmplwi	4, 0
	beqlr
	lbz	6, 0(4)
	cmpwi	6, 0
	beqlr
	rldimi	6, 6, 8, 48	# the first letter, eight times
	rldimi	6, 6, 16, 32
	rldimi	6, 6, 32, 0
	lis	8, 0x7F7F
	ori	8, 8, 0x7F7F
	rldimi	8, 8, 32, 0
	rldic	7, 3, 3, 58	# what lies in front of the text does not count
	li	12, -1
	srd	12, 12, 7
	rldicr	5, 3, 0, 60
	ld	9, 0(5)
1:	xor	10, 9, 6
	and	11, 10, 8
	and	0, 9, 8
	add	11, 11, 8
	add	0, 0, 8
	or	11, 11, 10
	or	0, 0, 9
	and	11, 11, 0
	nor	11, 11, 8	# 80 where a byte is that letter or the end
	and.	7, 11, 12
	li	12, -1
	bne	3f
2:	ldu	9, 8(5)
	b	1b
3:	cntlzd	10, 7
	srdi	10, 10, 3
	add	10, 5, 10
	lbz	11, 0(10)
	cmpwi	11, 0
	bne	4f
	li	3, 0
	blr
4:	mr	11, 10
	mr	3, 4
5:	lbzu	0, 1(11)
	lbzu	12, 1(3)
	cmpwi	12, 0
	beq	6f
	cmpw	0, 12
	beq	5b
	cntlzd	10, 7		# not here: on behind this letter
	li	12, -1
	srd	12, 12, 10
	srdi	12, 12, 1
	and.	7, 7, 12
	li	12, -1
	bne	3b
	b	2b
6:	mr	3, 10
	blr
end:
