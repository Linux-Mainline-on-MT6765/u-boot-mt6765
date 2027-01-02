# SPDX-License-Identifier: GPL-2.0+
# Copyright (c) 2026 knukima <knukima@proton.me>

obj-y += init.o lowlevel_init.o
obj-$(CONFIG_MT6765_LK_ARM64) += lk.o
ifeq ($(CONFIG_MT6765_LK_ARM64),)
obj-y += serialno.o
endif
