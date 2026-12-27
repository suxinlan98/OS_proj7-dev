#include "asm.h"

# CSR.TLBRENTRY handler (runs with CRMD.PG=0, physical addressing): walks
# CSR.PGD via lddir (levels 3..1) and fills even/odd 4 KiB PTEs with ldpte.
.section tlbrentry
.globl handle_tlbr
.align 0x4
handle_tlbr:
	csrwr	$t0, LOONGARCH_CSR_TLBRSAVE
	csrrd	$t0, LOONGARCH_CSR_PGD
	lddir	$t0, $t0, 3
	srli.d	$t0, $t0, 12
	beqz	$t0, 1f
	slli.d	$t0, $t0, 12
	lddir	$t0, $t0, 2
	srli.d	$t0, $t0, 12
	beqz	$t0, 1f
	slli.d	$t0, $t0, 12
	lddir   $t0, $t0, 1
	srli.d	$t0, $t0, 12
	beqz	$t0, 1f
	slli.d	$t0, $t0, 12
	ldpte	$t0, 0
	ldpte	$t0, 1
	tlbfill
	csrrd	$t0, LOONGARCH_CSR_TLBRSAVE
	ertn
# Unmapped directory (PFN == 0): fill invalid pair so retry raises PIL/PIS/PIF.
1:
	li.d	$t0, 0
	csrwr	$t0, LOONGARCH_CSR_TLBRELO0
	li.d	$t0, 0
	csrwr	$t0, LOONGARCH_CSR_TLBRELO1
	tlbfill
	csrrd	$t0, LOONGARCH_CSR_TLBRSAVE
	ertn
	
