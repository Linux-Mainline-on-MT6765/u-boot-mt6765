// SPDX-License-Identifier: GPL-2.0+
// Copyright (c) 2026 knukima <knukima@proton.me>

#include <linux/linkage.h>

ENTRY(save_boot_params)
	/* todo: write a proper mt6765 watchdog driver (or improve the existing one).
	 * the wdt options in Kconfig don't work on this soc, so disable it by hand.
	 */
	ldr	x9, =0x10007000
	ldr	x10, =0x22000000
	str	w10, [x9]

	/* Save preloader boot registers (x0..x7) for later inspection */
	adrp	x9, mtk_boot_regs
	add	x9, x9, :lo12:mtk_boot_regs
	stp	x0, x1, [x9]
	stp	x2, x3, [x9, #16]
	stp	x4, x5, [x9, #32]
	stp	x6, x7, [x9, #48]

	b	save_boot_params_ret
ENDPROC(save_boot_params)
