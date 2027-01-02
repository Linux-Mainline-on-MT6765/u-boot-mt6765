// SPDX-License-Identifier: GPL-2.0+
// Copyright (c) 2026 knukima <knukima@proton.me>

#include <linux/linkage.h>

#define TOPRGU_WDT_MODE		0x10007000
#define WDT_MODE_KEY		0x22000000
#define WDT_MODE_KEY_MASK	0xff000000
#define WDT_MODE_EN		(1 << 0)
#define WDT_MODE_EXTEN		(1 << 2)
#define WDT_MODE_IRQ_EN		(1 << 3)
#define WDT_MODE_DUAL_EN	(1 << 6)
#define WDT_MODE_CLEAR		(WDT_MODE_KEY_MASK | WDT_MODE_IRQ_EN | \
				 WDT_MODE_DUAL_EN)
#define WDT_MODE_RESET		(WDT_MODE_KEY | WDT_MODE_EN | WDT_MODE_EXTEN)
#define WDT_LENGTH		0x04
#define WDT_RESTART		0x08
#define WDT_RESTART_KEY		0x1971
#define WDT_LENGTH_10S		((10 * 64 << 5) | 0x8)

ENTRY(save_boot_params)
	ldr	x9, =TOPRGU_WDT_MODE
#ifdef CONFIG_MT6765_LK_ARM64
	/* Set reset-only mode before the watchdog driver is available. */
	mov	w11, #WDT_RESTART_KEY
	str	w11, [x9, #WDT_RESTART]
	mov	w10, #WDT_LENGTH_10S
	str	w10, [x9, #WDT_LENGTH]
	str	w11, [x9, #WDT_RESTART]
	ldr	w10, [x9]
	ldr	w11, =WDT_MODE_CLEAR
	bic	w10, w10, w11
	ldr	w11, =WDT_MODE_RESET
	orr	w10, w10, w11
	str	w10, [x9]
	/* Complete the watchdog register writes before continuing. */
	dsb	sy

	/* Save LK's DTB pointer in .data so BSS clearing leaves it intact. */
	adrp	x9, mt6765_lk_fdt_addr
	add	x9, x9, :lo12:mt6765_lk_fdt_addr
	str	x0, [x9]
#else
	/* Disable the watchdog on the ARM32 trampoline path. */
	ldr	x10, =WDT_MODE_KEY
	str	w10, [x9]
#endif

	b	save_boot_params_ret
ENDPROC(save_boot_params)
