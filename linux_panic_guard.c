// SPDX-License-Identifier: MIT
/*
 * linux_panic_guard.c - accidental-unload protection for linux_panic.ko
 *
 * This module references an exported symbol in linux_panic.ko.  The kernel
 * therefore refuses to unload linux_panic while this guard is loaded.  It is
 * intentionally visible and has an explicit root-controlled removal path:
 *     rmmod linux_panic_guard
 *     rmmod linux_panic
 *
 * This is not a security boundary against root and does not hide modules,
 * intercept syscalls, or interfere with debugging.
 */

#include <linux/module.h>
#include <linux/kernel.h>

#include "linux_panic.h"

static int __init linux_panic_guard_init(void)
{
	if (!linux_panic_is_armed()) {
		pr_err("linux_panic_guard: main module is not armed\n");
		return -ENODEV;
	}

	pr_info("linux_panic_guard: accidental-unload protection enabled\n");
	return 0;
}

static void __exit linux_panic_guard_exit(void)
{
	pr_info("linux_panic_guard: protection removed; main module may now be unloaded\n");
}

module_init(linux_panic_guard_init);
module_exit(linux_panic_guard_exit);

/* Kernel metadata only: required to access kernel-exported symbols. See README. */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Linux-panic-config");
MODULE_DESCRIPTION("Accidental-unload guard for linux_panic");
MODULE_VERSION("1.0.0");
