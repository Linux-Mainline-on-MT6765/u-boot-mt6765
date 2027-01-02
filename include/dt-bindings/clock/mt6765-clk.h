// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2026 knukima <knukima@proton.me>

#ifndef _DT_BINDINGS_CLK_MT6765_H
#define _DT_BINDINGS_CLK_MT6765_H

/* topckgen: fixed, then muxes, then gates */
#define CLK_TOP_CLK26M		0
#define CLK_TOP_UNIVPLL3_D4	1
#define CLK_TOP_MUX_USB_TOP	2
#define CLK_TOP_USB20_48M_EN	3
#define CLK_TOP_MUX_MSDC30_1	4
#define CLK_TOP_MUX_MSDC50_0	5
#define CLK_TOP_MUX_MSDC50_HCLK	6
#define CLK_TOP_NR_CLK		7

/* infracfg */
#define CLK_INFRA_ICUSB		0
#define CLK_INFRA_PMIC_AP	1
#define CLK_INFRA_I2C_AP		2
#define CLK_INFRA_AP_DMA		3
#define CLK_INFRA_MSDC1		4
#define CLK_INFRA_MSDC1_SRC	5
#define CLK_INFRA_MSDC0		6
#define CLK_INFRA_MSDC0_SRC	7
#define CLK_INFRA_NR_CLK		8

#endif
