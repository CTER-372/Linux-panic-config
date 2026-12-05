/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LINUX_PANIC_H
#define LINUX_PANIC_H

#include <linux/types.h>

/* Exported by linux_panic.ko for its optional protection module. */
bool linux_panic_is_armed(void);

#endif
