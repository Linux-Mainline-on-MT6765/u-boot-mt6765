// SPDX-License-Identifier: GPL-2.0+
//
// MT6765 / RMX2180 DRAM description for U-Boot.
// The hardware has 4 GiB of RAM at 0x40000000..0x140000000; the stock LK
// detected the size from a preloader table that is overwritten when U-Boot
// replaces LK, so use the known 4 GiB layout for now.
#include <linux/sizes.h>
#include <asm/global_data.h>

DECLARE_GLOBAL_DATA_PTR;

#define MT6765_DRAM_BASE	0x40000000ULL
#define MT6765_DRAM_SIZE	0x100000000ULL /* 4 GiB */

phys_size_t mt6765_dram_size(void)
{
	return MT6765_DRAM_SIZE;
}

/* Keep U-Boot relocation/malloc below 4 GiB where the MMU map is proven. */
phys_size_t board_get_usable_ram_top(phys_size_t total_size)
{
	return MT6765_DRAM_BASE + 0x80000000ULL; /* 0xc0000000 */
}
