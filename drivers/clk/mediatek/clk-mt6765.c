// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2026 knukima <knukima@proton.me>

#include <dm.h>
#include <asm/io.h>
#include <dt-bindings/clock/mt6765-clk.h>

#include "clk-mtk.h"

enum {
	CLK_PAD_CLK26M,
	/* Clock rate is unknown, for example on the AXI bus set up by LK. */
	CLK_PAD_UNMANAGED,
};

enum {
	TOP_FIXED_26M,
	TOP_FIXED_UNIVPLL3_D4,
	TOP_MUX_USB,
	TOP_MUX_MSDC1,
	TOP_MUX_MSDC0,
	TOP_MUX_MSDC0_HCLK,
	TOP_GATE_USB48M,
};

static const int top_clk_ids[] = {
	[CLK_TOP_CLK26M] = TOP_FIXED_26M,
	[CLK_TOP_UNIVPLL3_D4] = TOP_FIXED_UNIVPLL3_D4,
	[CLK_TOP_MUX_USB_TOP] = TOP_MUX_USB,
	[CLK_TOP_MUX_MSDC30_1] = TOP_MUX_MSDC1,
	[CLK_TOP_USB20_48M_EN] = TOP_GATE_USB48M,
	[CLK_TOP_MUX_MSDC50_0] = TOP_MUX_MSDC0,
	[CLK_TOP_MUX_MSDC50_HCLK] = TOP_MUX_MSDC0_HCLK,
};

static const ulong ext_clock_rates[] = {
	[CLK_PAD_CLK26M] = 26 * MHZ,
};

#define FIXED_CLK0(_id, _rate)						\
	FIXED_CLK(_id, CLK_PAD_CLK26M, CLK_PARENT_EXT, _rate)

static const struct mtk_fixed_clk top_fixed_clks[] = {
	FIXED_CLK0(TOP_FIXED_26M, 26000000),
	FIXED_CLK0(TOP_FIXED_UNIVPLL3_D4, 104000000),
};

static const struct mtk_parent usb_top_parents[] = {
	TOP_PARENT(CLK_TOP_CLK26M),
	TOP_PARENT(CLK_TOP_UNIVPLL3_D4),
};

/* Only the 26 MHz crystal has a known rate on the MSDC muxes. */
static const struct mtk_parent msdc_parents[] = {
	TOP_PARENT(CLK_TOP_CLK26M),
	[1 ... 7] = EXT_PARENT(CLK_PAD_UNMANAGED),
};

static const struct mtk_parent msdc0_hclk_parents[] = {
	TOP_PARENT(CLK_TOP_CLK26M),
	[1 ... 3] = EXT_PARENT(CLK_PAD_UNMANAGED),
};

static const struct mtk_composite top_muxes[] = {
	MUX_CLR_SET_UPD_FLAGS(TOP_MUX_USB, usb_top_parents,
			     0x90, 0x94, 0x98, 16, 1, 23,
			     0x004, 22, CLK_MUX_SETCLR_UPD),
	MUX_CLR_SET_UPD_FLAGS(TOP_MUX_MSDC1, msdc_parents,
			     0x70, 0x74, 0x78, 16, 3, 23,
			     0x004, 14, CLK_MUX_SETCLR_UPD),
	MUX_CLR_SET_UPD_FLAGS(TOP_MUX_MSDC0, msdc_parents,
			     0x70, 0x74, 0x78, 8, 3, 15,
			     0x004, 13, CLK_MUX_SETCLR_UPD),
	MUX_CLR_SET_UPD_FLAGS(TOP_MUX_MSDC0_HCLK, msdc0_hclk_parents,
			     0x70, 0x74, 0x78, 0, 2, 7,
			     0x004, 12, CLK_MUX_SETCLR_UPD),
};

static const struct mtk_gate_regs top1_cg_regs = {
	.sta_ofs = 0x104,
};

static const struct mtk_gate top_gates[] = {
	/* active-high enable bit in a plain register, no set/clr pair */
	GATE_FLAGS(TOP_GATE_USB48M, CLK_TOP_CLK26M, &top1_cg_regs, 8,
		   CLK_GATE_NO_SETCLR_INV | CLK_PARENT_TOPCKGEN),
};

static const struct mtk_clk_tree mt6765_topckgen_clk_tree = {
	.ext_clk_rates = ext_clock_rates,
	.num_ext_clks = ARRAY_SIZE(ext_clock_rates),
	.id_offs_map = top_clk_ids,
	.id_offs_map_size = ARRAY_SIZE(top_clk_ids),
	.muxes_offs = TOP_MUX_USB,
	.gates_offs = TOP_GATE_USB48M,
	.fclks = top_fixed_clks,
	.muxes = top_muxes,
	.gates = top_gates,
	.num_fclks = ARRAY_SIZE(top_fixed_clks),
	.num_muxes = ARRAY_SIZE(top_muxes),
	.num_gates = ARRAY_SIZE(top_gates),
	.type = MTK_CLK_TREE_TOPCKGEN,
};

static const struct mtk_gate_regs infra0_cg_regs = {
	.set_ofs = 0x80,
	.clr_ofs = 0x84,
	.sta_ofs = 0x90,
};

#define GATE_INFRA0(_id, _parent, _shift) {			\
		.id = _id,					\
		.parent = _parent,				\
		.regs = &infra0_cg_regs,			\
		.shift = _shift,				\
		.flags = CLK_GATE_SETCLR | CLK_PARENT_TOPCKGEN,	\
	}

static const struct mtk_gate_regs infra3_cg_regs = {
	.set_ofs = 0x88,
	.clr_ofs = 0x8c,
	.sta_ofs = 0x94,
};

#define GATE_INFRA3(_id, _parent, _shift) {			\
		.id = _id,					\
		.parent = _parent,				\
		.regs = &infra3_cg_regs,			\
		.shift = _shift,				\
		.flags = CLK_GATE_SETCLR | CLK_PARENT_TOPCKGEN,	\
	}

static const struct mtk_gate_regs infra5_cg_regs = {
	.set_ofs = 0xc0,
	.clr_ofs = 0xc4,
	.sta_ofs = 0xc8,
};

static const struct mtk_gate infra_clks[] = {
	GATE_INFRA0(CLK_INFRA_ICUSB, CLK_TOP_CLK26M, 8),
	GATE_INFRA0(CLK_INFRA_PMIC_AP, CLK_TOP_CLK26M, 1),
	GATE_INFRA0(CLK_INFRA_I2C_AP, CLK_TOP_CLK26M, 11),
	GATE_INFRA3(CLK_INFRA_AP_DMA, CLK_TOP_CLK26M, 18),
	GATE_FLAGS(CLK_INFRA_MSDC1, CLK_PAD_UNMANAGED, &infra3_cg_regs, 4,
		   CLK_GATE_SETCLR | CLK_PARENT_EXT),
	GATE_FLAGS(CLK_INFRA_MSDC1_SRC, CLK_TOP_MUX_MSDC30_1, &infra5_cg_regs, 10,
		   CLK_GATE_SETCLR | CLK_PARENT_TOPCKGEN),
	GATE_INFRA3(CLK_INFRA_MSDC0, CLK_TOP_MUX_MSDC50_HCLK, 2),
	GATE_FLAGS(CLK_INFRA_MSDC0_SRC, CLK_TOP_MUX_MSDC50_0, &infra5_cg_regs, 9,
		   CLK_GATE_SETCLR | CLK_PARENT_TOPCKGEN),
};

MTK_GATE_CLK_TREE(ext_clock_rates, mt6765_infracfg_tree, infra_clks);

static const struct udevice_id mt6765_clk_compat[] = {
	{
		.compatible = "mediatek,mt6765-topckgen",
		.data = (ulong)&mt6765_topckgen_clk_tree,
	},
	{
		.compatible = "mediatek,mt6765-infracfg",
		.data = (ulong)&mt6765_infracfg_tree,
	},
	{ }
};

U_BOOT_DRIVER(mt6765_clk) = {
	.name = "mt6765-clk",
	.id = UCLASS_CLK,
	.of_match = mt6765_clk_compat,
	.probe = mtk_clk_probe,
	.priv_auto = sizeof(struct mtk_clk_priv),
	.ops = &mtk_clk_ops,
	.flags = DM_FLAG_PRE_RELOC,
};
