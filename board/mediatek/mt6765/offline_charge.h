/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef _MT6765_OFFLINE_CHARGE_H
#define _MT6765_OFFLINE_CHARGE_H

#include <linux/types.h>

u32 mt6765_pl_tag(u32 tag);
int mt6765_offline_charge_mode(void);
void mt6765_offline_charge_run(int timeout_sec, int auto_mode);

#endif
