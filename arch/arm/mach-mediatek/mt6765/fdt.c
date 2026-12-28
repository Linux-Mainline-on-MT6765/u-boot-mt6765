// SPDX-License-Identifier: GPL-2.0+
/*
 * RMX2180 (MT6765) bootm FDT fixups for the Linux handoff.
 *
 * U-Boot runs at EL2, so its built-in PSCI provider (built for EL3) is not
 * installed and the kernel is entered at EL2.  The kernel DTB has
 * /psci { method = "smc" } and the board's BL31 hangs on several SMC calls,
 * so for bring-up we strip PSCI and keep only the boot CPU.  We also force
 * nokaslr so the arm64 KASLR relocation cannot overwrite the DTB or the
 * LK framebuffer window.
 */

#include <asm/global_data.h>
#include <bootm.h>
#include <env.h>
#include <fdt_support.h>
#include <linux/libfdt.h>
#include <linux/string.h>
#include <vsprintf.h>

DECLARE_GLOBAL_DATA_PTR;

int rmx2180_devinfo_fdt_fixup(void *blob);

#define RMX_EXTRA_ARGS	" nokaslr maxcpus=1"

static void rmx2180_disable_psci(void *blob)
{
	int psci, cpus, node;
	const char *name;

	psci = fdt_path_offset(blob, "/psci");
	if (psci >= 0)
		fdt_del_node(blob, psci);

	cpus = fdt_path_offset(blob, "/cpus");
	if (cpus < 0)
		return;

	node = fdt_first_subnode(blob, cpus);
	while (node >= 0) {
		name = fdt_get_name(blob, node, NULL);
		if (name && !strncmp(name, "cpu@", 4)) {
			if (!strcmp(name, "cpu@0"))
				fdt_delprop(blob, node, "enable-method");
			else
				fdt_setprop_string(blob, node, "status",
						   "disabled");
		}
		node = fdt_next_subnode(blob, node);
	}
}

static void rmx2180_append_bootargs(void *blob)
{
	int chosen, len;
	const char *args;
	char buf[768];

	chosen = fdt_path_offset(blob, "/chosen");
	if (chosen < 0)
		return;

	args = fdt_getprop(blob, chosen, "bootargs", &len);
	if (args && strstr(args, "nokaslr"))
		return;

	{
		const char *extra = env_get("rmxkeep_psci") ?
				    " nokaslr" : RMX_EXTRA_ARGS;

		if (args && len > 0) {
			if (len + (int)strlen(extra) + 1 >= (int)sizeof(buf))
				return;
			snprintf(buf, sizeof(buf), "%.*s%s", len, args, extra);
		} else {
			snprintf(buf, sizeof(buf), "%s", extra + 1);
		}
	}
	fdt_setprop_string(blob, chosen, "bootargs", buf);
}

/* arch_fixup_fdt() adds a fresh /memory from gd->dram (which excludes the
 * framebuffer hole) but leaves any memory@<addr> node from the input DTB
 * untouched, so the kernel would see two memory nodes.  Prefer the DTB's
 * memory@<addr> node: it describes the full 4 GiB range and lets the
 * kernel's reserved-memory carve out the framebuffer (needed for early
 * framebuffer debug writes after paging_init).  Drop the generated /memory.
 */
static void rmx2180_dedupe_memory(void *blob)
{
	int root = fdt_path_offset(blob, "/");
	int node, plain_memory = -1;
	bool has_memory_at = false;

	if (root < 0)
		return;

	for (node = fdt_first_subnode(blob, root); node >= 0;
	     node = fdt_next_subnode(blob, node)) {
		const char *name = fdt_get_name(blob, node, NULL);

		if (!name)
			continue;
		if (!strcmp(name, "memory"))
			plain_memory = node;
		else if (!strncmp(name, "memory@", 7))
			has_memory_at = true;
	}

	if (has_memory_at && plain_memory >= 0)
		fdt_del_node(blob, plain_memory);
}

void rmx2180_fixup_fdt(void *blob)
{
	const char *no = env_get("rmxno_fixup");

	if (!blob || fdt_check_header(blob))
		return;
	if (no && !strcmp(no, "1"))
		return;

	rmx2180_dedupe_memory(blob);
	if (!env_get("rmxkeep_psci"))
		rmx2180_disable_psci(blob);
	rmx2180_append_bootargs(blob);
	rmx2180_devinfo_fdt_fixup(blob);
}

int ft_board_setup(void *blob, struct bd_info *bd)
{
	rmx2180_fixup_fdt(blob);
	return 0;
}

/*
 * Weak hook in arch/arm/lib/bootm.c, called on every bootm even when
 * CONFIG_OF_BOARD_SETUP is not enabled.  Keep env bootargs in sync so
 * fdt_chosen() does not undo the appended options.
 */
void board_prep_linux(struct bootm_headers *images)
{
	char *args = env_get("bootargs");
	char buf[768];
	const char *no = env_get("rmxno_fixup");

	if (no && !strcmp(no, "1")) {
		printf("rmx2180: FDT fixup skipped by env\n");
		return;
	}

	if (args && !strstr(args, "nokaslr")) {
		const char *extra = env_get("rmxkeep_psci") ?
				    " nokaslr" : RMX_EXTRA_ARGS;

		snprintf(buf, sizeof(buf), "%s%s", args, extra);
		env_set("bootargs", buf);
	}

	if (images && images->ft_addr) {
		rmx2180_fixup_fdt(images->ft_addr);
		printf("rmx2180: FDT fixup applied (psci=%d, fdt@%p, args='%s')\n",
		       fdt_path_offset(images->ft_addr, "/psci"),
		       images->ft_addr, env_get("bootargs") ?: "");
	}
}
