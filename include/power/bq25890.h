/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef _POWER_BQ25890_H
#define _POWER_BQ25890_H

#include <linux/types.h>

int bq25890_offline_start(void);
int bq25890_offline_poll(int *vbat_mv, int *soc, int *power_mw,
			 bool *charging, bool *vbus);

#endif /* _POWER_BQ25890_H */
