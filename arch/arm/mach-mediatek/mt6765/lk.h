/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _MT6765_LK_H
#define _MT6765_LK_H

#include <linux/types.h>

int mt6765_lk_set_boot_fdt(void);
int mt6765_lk_validate_ram(phys_addr_t start, phys_size_t size);
void mt6765_lk_record(const char *message);

#endif
