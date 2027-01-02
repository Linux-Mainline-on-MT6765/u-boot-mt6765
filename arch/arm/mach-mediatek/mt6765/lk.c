// SPDX-License-Identifier: GPL-2.0-or-later
/* ARM64 boot from Little Kernel on MT6765. */

#include <cpu_func.h>
#include <dm/ofnode.h>
#include <env.h>
#include <fdt_support.h>
#include <init.h>
#include <log.h>
#include <asm/cache.h>
#include <asm/io.h>
#include <asm/system.h>
#include <linux/libfdt.h>
#include <linux/log2.h>
#include <linux/sizes.h>
#include <linux/string.h>

#include "lk.h"

/* save_boot_params() writes this before relocation; keep it out of BSS. */
phys_addr_t mt6765_lk_fdt_addr __section(".data");

u64 get_page_table_size(void)
{
	/* Mapping the unaligned framebuffer splits existing DRAM block entries. */
	return SZ_64K;
}

static const void *lk_fdt(void)
{
	phys_addr_t addr = mt6765_lk_fdt_addr;
	struct ofnode_phandle_args args;
	const void *fdt = (const void *)(uintptr_t)addr;
	fdt_addr_t base;
	fdt_size_t size;

	if (ofnode_parse_phandle_with_args(ofnode_path("/chosen"),
					   "u-boot,lk-fdt", NULL, 0, 0, &args))
		return NULL;

	/* Read reg using the address and size cells of /reserved-memory. */
	base = ofnode_get_addr_size_index_notrans(args.node, 0, &size);
	if (base == FDT_ADDR_T_NONE || addr < base || (addr & 7) ||
	    addr - base >= size || fdt_check_full(fdt, size - (addr - base)))
		return NULL;

	return fdt;
}

int mt6765_lk_set_boot_fdt(void)
{
	const void *fdt = lk_fdt();
	const char *compat = ofnode_read_string(ofnode_root(), "compatible");

	if (!fdt || !compat || fdt_node_check_compatible(fdt, 0, compat))
		return -EINVAL;

	return env_set_hex("fdt_addr", (ulong)fdt);
}

static int lk_reg_overlaps(const void *fdt, int node, int parent,
			   u64 start, u64 end, bool require_containment)
{
	int na = fdt_address_cells(fdt, parent);
	int ns = fdt_size_cells(fdt, parent);
	const fdt32_t *reg;
	int len, i;

	reg = fdt_getprop(fdt, node, "reg", &len);
	if (!reg)
		return len == -FDT_ERR_NOTFOUND ? 0 : -EINVAL;
	if (na < 1 || na > 2 || ns < 1 || ns > 2 || len <= 0 ||
	    len % ((na + ns) * sizeof(*reg)))
		return -EINVAL;

	for (i = 0; i < len / sizeof(*reg); i += na + ns) {
		u64 base = fdt_read_number(reg + i, na);
		u64 size = fdt_read_number(reg + i + na, ns);
		u64 limit = base + size;

		if (limit < base)
			return -ERANGE;
		if (require_containment ? start >= base && end <= limit :
		    size && start < limit && end > base)
			return 1;
	}

	return 0;
}

int mt6765_lk_validate_ram(phys_addr_t start, phys_size_t size)
{
	const void *fdt = lk_fdt();
	u64 end = start + size;
	int mem, rmem, node, i;

	if (!fdt || !size || end <= start)
		return -EINVAL;
	mem = fdt_node_offset_by_prop_value(fdt, -1, "device_type", "memory", 7);
	if (mem < 0 || lk_reg_overlaps(fdt, mem, 0, start, end, true) != 1)
		return -ERANGE;

	rmem = fdt_path_offset(fdt, "/reserved-memory");
	if (rmem < 0)
		return -EINVAL;
	fdt_for_each_subnode(node, fdt, rmem) {
		if (lk_reg_overlaps(fdt, node, rmem, start, end, false))
			return -ERANGE;
	}

	for (i = 0; i < fdt_num_mem_rsv(fdt); i++) {
		u64 base, len;

		if (fdt_get_mem_rsv(fdt, i, &base, &len) || base + len < base ||
		    (len && start < base + len && end > base))
			return -ERANGE;
	}

	return 0;
}

/* Linux's fs/pstore/ram_core.c uses this layout for an ECC-free console. */
struct lk_ramoops_console {
	u32 sig;
	u32 start;
	u32 size;
	u8 data[];
};

#define RAMOOPS_SIG 0x43474244

void mt6765_lk_record(const char *message)
{
	const void *fdt = lk_fdt();
	struct lk_ramoops_console *log;
	fdt_size_t len;
	fdt_addr_t base;
	ofnode node, parent;
	u32 count, next, cap;
	int rmem, sub;

	if (!fdt)
		return;
	parent = ofnode_path("/reserved-memory");
	if (!ofnode_valid(parent))
		return;
	ofnode_for_each_subnode(node, parent)
		if (ofnode_device_is_compatible(node, "ramoops"))
			break;
	if (!ofnode_valid(node) || ofnode_read_bool(node, "record-size") ||
	    ofnode_read_bool(node, "pmsg-size") || ofnode_read_bool(node, "ftrace-size") ||
	    ofnode_read_bool(node, "ecc-size"))
		return;

	/* Get the console buffer address and size from the control DT. */
	base = ofnode_get_addr_size_index_notrans(node, 0, &len);
	cap = ofnode_read_u32_default(node, "console-size", 0);
	if (base == FDT_ADDR_T_NONE || !IS_ALIGNED(base, ARCH_DMA_MINALIGN) ||
	    cap <= sizeof(*log) || !is_power_of_2(cap) || cap > len)
		return;

	/* Do not write unless LK's DT describes the same console buffer. */
	rmem = fdt_path_offset(fdt, "/reserved-memory");
	if (rmem < 0)
		return;
	fdt_for_each_subnode(sub, fdt, rmem) {
		if (!fdt_node_check_compatible(fdt, sub, "ramoops") &&
		    fdtdec_get_uint(fdt, sub, "console-size", 0) == cap &&
		    !fdt_getprop(fdt, sub, "record-size", NULL) &&
		    !fdt_getprop(fdt, sub, "pmsg-size", NULL) &&
		    !fdt_getprop(fdt, sub, "ftrace-size", NULL) &&
		    !fdt_getprop(fdt, sub, "ecc-size", NULL) &&
		    lk_reg_overlaps(fdt, sub, rmem, base, base + len, true) == 1)
			break;
	}
	if (sub < 0)
		return;

	log = (struct lk_ramoops_console *)(uintptr_t)base;
	len = cap;
	cap -= sizeof(*log);
	count = 0;
	next = 0;
	if (log->sig == RAMOOPS_SIG && log->size <= cap && log->start < cap &&
	    (log->size == cap || log->start == log->size)) {
		count = log->size;
		next = log->start;
	}

	while (*message) {
		log->data[next++] = *message++;
		if (next == cap)
			next = 0;
		if (count < cap)
			count++;
	}

	log->start = next;
	log->size = count;
	log->sig = RAMOOPS_SIG;
	if (dcache_status())
		flush_dcache_range(base, base + len);
	/* Complete writes to persistent RAM before Linux boot or reset. */
	mb();
}

/* bootm has copied LK's tree and set /chosen/bootargs from extlinux. */
int ft_board_setup(void *blob, struct bd_info *bd)
{
	const char *marker = env_get("boot_source_arg");
	const char *args = env_get("bootargs");
	char cmdline[CONFIG_SYS_CBSIZE + 32];
	int chosen, ret;

	if (!marker || !*marker)
		return 0;
	chosen = fdt_path_offset(blob, "/chosen");
	if (chosen < 0)
		return chosen;
	/* fdt_initrd() will write the addresses of the initrd loaded by U-Boot. */
	ret = fdt_delprop(blob, chosen, "linux,initrd-start");
	if (ret && ret != -FDT_ERR_NOTFOUND)
		return ret;
	ret = fdt_delprop(blob, chosen, "linux,initrd-end");
	if (ret && ret != -FDT_ERR_NOTFOUND)
		return ret;
	ret = snprintf(cmdline, sizeof(cmdline), "%s%s%s", args ?: "",
		       args && *args ? " " : "", marker);
	if (ret < 0 || ret >= sizeof(cmdline))
		return -E2BIG;
	ret = fdt_setprop_string(blob, chosen, "bootargs", cmdline);
	if (!ret)
		mt6765_lk_record("U-Boot: passing extlinux generation and LK tree to Linux\n");
	return ret;
}
