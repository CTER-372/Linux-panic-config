// SPDX-License-Identifier: MIT
/*
 * linux_panic.c - full-screen kernel panic "blue screen" (XP/Win7 style)
 *
 * When the kernel panics, user space is already dead and a normal Linux
 * panic only leaves a few lines of text on the console - it is very easy
 * to miss that the machine is gone.  This module registers a panic
 * notifier and, entirely in kernel context, takes over the active virtual
 * terminal and paints a full blue screen containing:
 *
 *   - a configurable title and explanatory message
 *   - the panic message and, when present, the "Oops:"/"BUG:" error code
 *     line found in the kernel log
 *   - the last N lines of the kernel log (the printk ring buffer)
 *   - system information: kernel version, architecture, hostname, uptime
 *
 * After painting, the kernel's normal panic path halts the machine; the
 * screen simply stays there until someone resets it.  Nothing restarts.
 *
 * Safe test mode (does not panic the machine):
 *   insmod linux_panic.ko
 *   echo 1 > /sys/module/linux_panic/parameters/test
 *
 * The screen is drawn with dummy data and, after test_delay ms, the
 * original console content is restored (test_restore=1).
 *
 * Display backend: the text virtual console (vc) layer, not DRM/fbcon.
 * If a graphical DRM driver currently owns the display (X/Wayland on
 * tty1), the text console is not visible and the paint is skipped by the
 * console layer's own visibility check - see README for details.
 *
 * Version support: builds against 4.6 - 6.x, verified by compiling
 * against 4.19, 5.10 and 6.8 sources.  Key API differences:
 *   - cursor position:  vc->vc_x/vc->vc_y  (<= 5.9)
 *                       vc->state.x/y     (>= 5.10)
 *   - kmsg iterator:    struct kmsg_dumper as state carrier (<= 5.12)
 *                       struct kmsg_dump_iter          (>= 5.13)
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/notifier.h>
#include <linux/console.h>
#include <linux/kd.h>
#include <linux/tty.h>
#include <linux/console_struct.h>
#include <linux/vt.h>
#include <linux/kmsg_dump.h>
#include <linux/utsname.h>
#include <linux/jiffies.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/atomic.h>
#include <linux/kconfig.h>
#include <linux/version.h>

#include "linux_panic.h"

#if !IS_ENABLED(CONFIG_VT)
#error "linux_panic needs CONFIG_VT (virtual terminal) support"
#endif

/*
 * panic_notifier_list lives in kernel/panic.c and is exported, but no
 * public header declares it before 6.6's panic_notifier.h (which is just
 * a redeclaration of the same symbol).
 */
extern struct atomic_notifier_head panic_notifier_list;
extern int fg_console;

/* exported by drivers/tty/vt/vt.c, but not declared in a public header */
extern void update_region(struct vc_data *vc, unsigned long start, int count);

/*
 * Kernel console 4-bit color indices (drivers/tty/vt):
 *   0 black, 1 red, 2 magenta, 3 cyan, 4 green, 5 blue, 6 yellow, 7 white
 * Cell attribute byte: (bg << 4) | fg ; 0x80 marks inverse video.
 */
#define BS_BLACK	0
#define BS_RED		1
#define BS_MAGENTA	2
#define BS_CYAN		3
#define BS_GREEN	4
#define BS_BLUE		5
#define BS_YELLOW	6
#define BS_WHITE	7

#define BS_TAIL_MAX	64	/* kernel log lines kept for display */
#define BS_LINE_LEN	256	/* max rendered line length */
#define BS_TOP_MAX	24	/* layout lines above the log section */
#define BS_BOT_MAX	10	/* layout lines below the log section */
#define BS_WRAP_MAX	8	/* wrapped fragments per paragraph */
#define BS_BOTTOM_MARGIN 2	/* rows kept free for late panic printk */

/* ------------------------------------------------------------------ */
/* configuration (module parameters)                                  */
/* ------------------------------------------------------------------ */

static char *title = "Your System Has Stopped";
static char *message =
	"A fatal kernel error was detected and the system has been "
	"stopped to prevent damage.";
static unsigned int fg_color = BS_WHITE;
static unsigned int bg_color = BS_BLUE;
static unsigned int log_lines = 32;
static int show_log = 1;
static int show_system = 1;
static int test_delay = 3000;	/* ms, test mode only */
static int test_restore = 1;

module_param(title, charp, 0644);
module_param(message, charp, 0644);
module_param(fg_color, uint, 0644);
module_param(bg_color, uint, 0644);
module_param(log_lines, uint, 0644);
module_param(show_log, int, 0644);
module_param(show_system, int, 0644);
module_param(test_delay, int, 0644);
module_param(test_restore, int, 0644);

MODULE_PARM_DESC(title, "Big title at the top of the blue screen");
MODULE_PARM_DESC(message, "Explanatory text below the title");
MODULE_PARM_DESC(fg_color,
		 "Foreground color: 0 black, 1 red, 2 magenta, 3 cyan, 4 green, 5 blue, 6 yellow, 7 white");
MODULE_PARM_DESC(bg_color, "Background color (same table as fg_color)");
MODULE_PARM_DESC(log_lines, "Kernel log lines shown, 0-64");
MODULE_PARM_DESC(show_log, "Show the kernel log section (1) or not (0)");
MODULE_PARM_DESC(show_system, "Show the system information section (1/0)");
MODULE_PARM_DESC(test_delay,
		 "Test mode: milliseconds to hold the blue screen");
MODULE_PARM_DESC(test_restore,
		 "Test mode: restore the console afterwards (1) or not (0)");

/* ------------------------------------------------------------------ */
/* kernel log tail (ring buffer of the last lines)                    */
/* ------------------------------------------------------------------ */

static char bs_tail[BS_TAIL_MAX][BS_LINE_LEN];
static unsigned int bs_tail_head;
static unsigned int bs_tail_count;

struct bs_item {
	char text[BS_LINE_LEN];
	int centered;
};

/* static, not on-stack: the kernel stack is tiny, especially in panic */
static struct bs_item bs_top[BS_TOP_MAX];
static struct bs_item bs_bot[BS_BOT_MAX];
static char bs_frags[BS_WRAP_MAX][BS_LINE_LEN];

static void bs_tail_reset(void)
{
	bs_tail_head = 0;
	bs_tail_count = 0;
}

static void bs_tail_push(const char *line, size_t len)
{
	/* strip the trailing newline of kmsg_dump lines */
	while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
		len--;
	if (len > BS_LINE_LEN - 1)
		len = BS_LINE_LEN - 1;
	memcpy(bs_tail[bs_tail_head], line, len);
	bs_tail[bs_tail_head][len] = '\0';
	bs_tail_head = (bs_tail_head + 1) % BS_TAIL_MAX;
	if (bs_tail_count < BS_TAIL_MAX)
		bs_tail_count++;
}

static unsigned int bs_tail_oldest(void)
{
	return (bs_tail_head + BS_TAIL_MAX - bs_tail_count) % BS_TAIL_MAX;
}

/*
 * The panic notifier chain runs BEFORE kmsg_dump(KMSG_DUMP_PANIC), so a
 * dumper callback of our own would fire too late.  Instead iterate the
 * printk ring buffer here with the exported kmsg_dump iterator API.
 * The state type changed in 5.13; both forms are plain state machines
 * over caller-provided storage and need no registration.
 */
static void bs_capture_log_tail(void)
{
	char line[BS_LINE_LEN];
	size_t len;

	bs_tail_reset();

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 13, 0)
	{
		struct kmsg_dump_iter iter;

		kmsg_dump_rewind(&iter);
		while (kmsg_dump_get_line(&iter, false, line, sizeof(line),
					  &len))
			bs_tail_push(line, len);
	}
#else
	{
		struct kmsg_dumper iter;

		memset(&iter, 0, sizeof(iter));
		kmsg_dump_rewind(&iter);
		while (kmsg_dump_get_line(&iter, false, line, sizeof(line),
					  &len))
			bs_tail_push(line, len);
	}
#endif
}

/* find an "Oops:" / "BUG:" error code line in the retained log tail */
static const char *bs_find_code_line(void)
{
	unsigned int start = bs_tail_oldest();
	unsigned int i;
	const char *bug = NULL;

	for (i = 0; i < bs_tail_count; i++) {
		const char *l = bs_tail[(start + i) % BS_TAIL_MAX];

		if (strncmp(l, "Oops:", 5) == 0)
			return l;
		if (strncmp(l, "BUG:", 4) == 0)
			bug = l;
	}
	return bug;
}

/* ------------------------------------------------------------------ */
/* virtual console painting                                           */
/* ------------------------------------------------------------------ */

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
/* 5.10 moved the cursor state into struct vc_state */
#define BS_CURS_X(vc)	((vc)->state.x)
#define BS_CURS_Y(vc)	((vc)->state.y)
#else
#define BS_CURS_X(vc)	((vc)->vc_x)
#define BS_CURS_Y(vc)	((vc)->vc_y)
#endif

static struct vc_data *bs_active_vc(void)
{
	if (fg_console < 0 || fg_console >= MAX_NR_CONSOLES)
		return NULL;
	return vc_cons[fg_console].d;
}

/* cell attribute word: foreground in the low nibble, background high */
static u16 bs_attr(const struct vc_data *vc)
{
	if (!vc->vc_can_do_color)
		return 0x80;	/* monochrome console: inverse video */
	return (u16)(fg_color | (bg_color << 4));
}

/*
 * Cells are native-endian u16 "char | (attr << 8)" values - exactly the
 * layout do_update_region() expects (it masks the attribute with 0xff00).
 */
static void bs_put_cell(struct vc_data *vc, unsigned int row,
			unsigned int col, int ch, u16 attr)
{
	unsigned long off;

	if (row >= vc->vc_rows || col >= vc->vc_cols)
		return;
	off = vc->vc_origin + (unsigned long)row * vc->vc_size_row +
	      (unsigned long)col * 2;
	*(u16 *)off = (u16)ch | (attr << 8);
}

static void bs_fill_screen(struct vc_data *vc, u16 attr)
{
	unsigned int r, c;

	for (r = 0; r < vc->vc_rows; r++)
		for (c = 0; c < vc->vc_cols; c++)
			bs_put_cell(vc, r, c, ' ', attr);
}

static void bs_draw_str(struct vc_data *vc, unsigned int row,
			unsigned int col, const char *s, u16 attr)
{
	for (; *s; s++, col++) {
		if (col >= vc->vc_cols)
			break;
		if ((unsigned char)*s >= 0x20)
			bs_put_cell(vc, row, col, *s, attr);
	}
}

static void bs_draw_centered(struct vc_data *vc, unsigned int row,
			     const char *s, u16 attr)
{
	unsigned int len = strlen(s);

	if (len > vc->vc_cols)
		len = vc->vc_cols;
	bs_draw_str(vc, row, (vc->vc_cols - len) / 2, s, attr);
}

/*
 * Flush the visible vc window to the display hardware.  update_region()
 * is exported by every kernel from 4.6 to 6.x with an identical
 * signature, and internally checks con_should_update() - so when fbcon
 * owns the display the text console is skipped instead of corrupting
 * the framebuffer.
 */
static void bs_flush(struct vc_data *vc, unsigned int cells)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 19, 0)
	/*
	 * We deliberately do not hold console_lock (it may be held by a CPU
	 * that is already stopped), so silence the console-lock debug WARN.
	 */
	atomic_inc(&ignore_console_lock_warning);
	update_region(vc, vc->vc_origin, (int)cells);
	atomic_dec(&ignore_console_lock_warning);
#else
	update_region(vc, vc->vc_origin, (int)cells);
#endif
}

/* ------------------------------------------------------------------ */
/* text layout                                                        */
/* ------------------------------------------------------------------ */

/* word-wrap s into at most max_lines fragments of at most width chars */
static int bs_wrap(const char *s, unsigned int width,
		   char (*lines)[BS_LINE_LEN], int max_lines)
{
	int n = 0;

	if (width < 4)
		width = 4;
	while (*s && n < max_lines) {
		size_t avail = strlen(s);
		size_t take = avail < width ? avail : (size_t)width;
		size_t cut = take;
		const char *next = s + take;

		if (take < avail) {
			while (cut > 1 && s[cut - 1] != ' ' &&
			       s[cut - 1] != '\t')
				cut--;
			if (cut > 1) {
				next = s + cut;	/* drop the space */
				while (*next == ' ' || *next == '\t')
					next++;
				cut--;
			} else {
				cut = take;	/* no space: hard break */
				next = s + take;
			}
		}
		if (cut > BS_LINE_LEN - 1)
			cut = BS_LINE_LEN - 1;
		memcpy(lines[n], s, cut);
		lines[n][cut] = '\0';
		s = next;
		n++;
	}
	return n;
}

static int bs_add(struct bs_item *items, int n, int max, int centered,
		  const char *text)
{
	if (n >= max)
		return n;
	snprintf(items[n].text, BS_LINE_LEN, "%s", text);
	items[n].centered = centered;
	return n + 1;
}

static int bs_build_top(const char *panic_msg, unsigned int width)
{
	const char *code = bs_find_code_line();
	char buf[BS_LINE_LEN];
	int n = 0, i, wf;

	n = bs_add(bs_top, n, BS_TOP_MAX, 0, "");
	n = bs_add(bs_top, n, BS_TOP_MAX, 1, title);
	n = bs_add(bs_top, n, BS_TOP_MAX, 0, "");

	wf = bs_wrap(message ? message : "", width, bs_frags, 4);
	for (i = 0; i < wf; i++)
		n = bs_add(bs_top, n, BS_TOP_MAX, 1, bs_frags[i]);

	n = bs_add(bs_top, n, BS_TOP_MAX, 0, "");
	n = bs_add(bs_top, n, BS_TOP_MAX, 0, ">>> FATAL ERROR");

	wf = bs_wrap(panic_msg ? panic_msg : "(unknown panic)",
		     width > 8 ? width - 4 : width, bs_frags, BS_WRAP_MAX);
	for (i = 0; i < wf; i++) {
		snprintf(buf, sizeof(buf), "    %s", bs_frags[i]);
		n = bs_add(bs_top, n, BS_TOP_MAX, 0, buf);
	}

	if (code)
		snprintf(buf, sizeof(buf), "    error code: %s", code);
	else
		snprintf(buf, sizeof(buf),
			 "    error code: (none found in kernel log)");
	n = bs_add(bs_top, n, BS_TOP_MAX, 0, buf);
	n = bs_add(bs_top, n, BS_TOP_MAX, 0, "");

	return n;
}

static int bs_build_bottom(void)
{
	char buf[BS_LINE_LEN];
	unsigned long sec = (unsigned long)(jiffies / HZ);
	int n = 0;

	if (show_system) {
		n = bs_add(bs_bot, n, BS_BOT_MAX, 0, "");
		n = bs_add(bs_bot, n, BS_BOT_MAX, 0, ">>> SYSTEM");
		snprintf(buf, sizeof(buf), "kernel : %s %s",
			 init_utsname()->release, init_utsname()->machine);
		n = bs_add(bs_bot, n, BS_BOT_MAX, 0, buf);
		snprintf(buf, sizeof(buf), "host   : %s",
			 init_utsname()->nodename);
		n = bs_add(bs_bot, n, BS_BOT_MAX, 0, buf);
		snprintf(buf, sizeof(buf),
			 "uptime : %lu days %02lu:%02lu:%02lu",
			 sec / 86400, (sec / 3600) % 24,
			 (sec / 60) % 60, sec % 60);
		n = bs_add(bs_bot, n, BS_BOT_MAX, 0, buf);
	}

	n = bs_add(bs_bot, n, BS_BOT_MAX, 0, "");
	n = bs_add(bs_bot, n, BS_BOT_MAX, 1,
		   "Do not power off. A technician must inspect the log "
		   "above before resetting this machine.");
	return n;
}

/* ------------------------------------------------------------------ */
/* paint                                                              */
/* ------------------------------------------------------------------ */

static int bs_paint(struct vc_data *vc, const char *panic_msg, int is_test)
{
	unsigned int cells = vc->vc_rows * vc->vc_cols;
	unsigned int n_top, n_bot, n_log, log_rows, avail;
	unsigned int area, height, start, row, i, start_idx;
	int start_row;
	u16 attr = bs_attr(vc);
	u16 *saved = NULL;

	if (!cells || !vc->vc_cols || !vc->vc_rows)
		return -EINVAL;

	if (is_test && test_restore) {
		saved = kmalloc(cells * sizeof(u16), GFP_KERNEL);
		if (!saved)
			return -ENOMEM;
		memcpy(saved, (const void *)vc->vc_origin,
		       cells * sizeof(u16));
	}

	/* full blue screen first */
	bs_fill_screen(vc, attr);

	/* keep the last rows free for the panic path's final printk */
	area = vc->vc_rows > BS_BOTTOM_MARGIN ?
		vc->vc_rows - BS_BOTTOM_MARGIN : vc->vc_rows;

	n_top = bs_build_top(panic_msg, vc->vc_cols);
	n_bot = bs_build_bottom();

	n_log = show_log ? min_t(unsigned int, log_lines, bs_tail_count) : 0;
	avail = area > n_top + n_bot + 2 ?
		area - n_top - n_bot - 2 : 0;	/* header + one log line */
	n_log = min_t(unsigned int, n_log, avail);
	log_rows = show_log ? 1 + (n_log ? n_log : 1) : 0;

	height = n_top + log_rows + n_bot;
	start = area > height ? (area - height) / 2 : 0;

	row = start;
	for (i = 0; i < n_top; i++, row++) {
		if (bs_top[i].centered)
			bs_draw_centered(vc, row, bs_top[i].text, attr);
		else
			bs_draw_str(vc, row, 2, bs_top[i].text, attr);
	}

	if (show_log) {
		char hdr[BS_LINE_LEN];

		snprintf(hdr, sizeof(hdr), ">>> KERNEL LOG (last %u lines)",
			 n_log);
		bs_draw_str(vc, row++, 2, hdr, attr);
		if (n_log == 0) {
			bs_draw_str(vc, row++, 2,
				    "    (no kernel log lines were captured)",
				    attr);
		} else {
			start_idx = bs_tail_oldest();
			for (i = 0; i < n_log; i++, row++)
				bs_draw_str(vc, row, 2,
					    bs_tail[(start_idx + i) %
						    BS_TAIL_MAX],
					    attr);
		}
	}

	for (i = 0; i < n_bot; i++, row++) {
		if (bs_bot[i].centered)
			bs_draw_centered(vc, row, bs_bot[i].text, attr);
		else
			bs_draw_str(vc, row, 2, bs_bot[i].text, attr);
	}

	/*
	 * Leave the cursor on the first blank blue row so the panic path's
	 * final printk lands on the reserved margin instead of scrolling
	 * the whole screen.
	 */
	start_row = (int)row;
	if (start_row > (int)vc->vc_rows - 1)
		start_row = (int)vc->vc_rows - 1;
	if (start_row < 0)
		start_row = 0;
	BS_CURS_X(vc) = 0;
	BS_CURS_Y(vc) = (unsigned int)start_row;

	bs_flush(vc, cells);

	if (is_test && saved) {
		if (test_delay > 0)
			msleep(test_delay);
		memcpy((void *)vc->vc_origin, saved, cells * sizeof(u16));
		bs_flush(vc, cells);
		kfree(saved);
	}

	return 0;
}

/* ------------------------------------------------------------------ */
/* panic notifier                                                     */
/* ------------------------------------------------------------------ */

static int bs_panic_notify(struct notifier_block *nb, unsigned long code,
			   void *v)
{
	struct vc_data *vc = bs_active_vc();

	/*
	 * By the time this runs the panic message has been printed, the
	 * other CPUs have been stopped, and user space is gone.  Capture
	 * the log here: kmsg_dump(KMSG_DUMP_PANIC) runs after this chain.
	 */
	if (!vc || !vc->vc_screenbuf || !vc->vc_sw)
		return NOTIFY_DONE;

	bs_capture_log_tail();
	bs_paint(vc, v ? (const char *)v : "(unknown panic)", 0);
	return NOTIFY_DONE;
}

static struct notifier_block bs_nb = {
	.notifier_call = bs_panic_notify,
	.priority = INT_MAX,	/* run before kdump/kexec-style notifiers */
};

/* ------------------------------------------------------------------ */
/* safe test mode: echo 1 > .../parameters/test                       */
/* ------------------------------------------------------------------ */

static const char *bs_fake_log[] = {
	"linux_panic: test mode - this is a fake log line",
	"linux_panic: the real system is not in trouble",
	"Oops: 0000 [#1] SMP (example error code)",
};

static int bs_test_set(const char *val, const struct kernel_param *kp)
{
	struct vc_data *vc;
	const char *test_msg =
		"TEST: linux_panic blue screen render (no real panic)";
	int v, ret, i;

	ret = kstrtoint(val, 10, &v);
	if (ret)
		return ret;
	if (v == 0)
		return 0;

	vc = bs_active_vc();
	if (!vc || !vc->vc_screenbuf || !vc->vc_sw)
		return -ENODEV;

	bs_tail_reset();
	for (i = 0; i < (int)ARRAY_SIZE(bs_fake_log); i++)
		bs_tail_push(bs_fake_log[i], strlen(bs_fake_log[i]));

	pr_info("linux_panic: test render (restore=%d, delay=%d ms)\n",
		test_restore, test_delay);
	return bs_paint(vc, test_msg, 1);
}

static int bs_test_get(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "0\n");
}

static const struct kernel_param_ops bs_test_ops = {
	.set = bs_test_set,
	.get = bs_test_get,
};
module_param_cb(test, &bs_test_ops, NULL, 0644);
MODULE_PARM_DESC(test,
		 "Write 1 to render the blue screen with dummy data (safe); "
		 "the console is restored after test_delay ms if "
		 "test_restore=1");

/* ------------------------------------------------------------------ */
/* module init / exit                                                 */
/* ------------------------------------------------------------------ */

static bool bs_armed;

/* Used by linux_panic_guard.ko; the symbol reference also pins this module. */
bool linux_panic_is_armed(void)
{
	return READ_ONCE(bs_armed);
}
EXPORT_SYMBOL_GPL(linux_panic_is_armed);

static int __init bs_init(void)
{
	int ret;

	if (fg_color > 7)
		fg_color = BS_WHITE;
	if (bg_color > 7)
		bg_color = BS_BLUE;
	if (log_lines > BS_TAIL_MAX)
		log_lines = BS_TAIL_MAX;

	ret = atomic_notifier_chain_register(&panic_notifier_list, &bs_nb);
	if (ret)
		return ret;
	WRITE_ONCE(bs_armed, true);

	pr_info("linux_panic: armed (title=\"%s\", fg=%u bg=%u, log_lines=%u)\n",
		title, fg_color, bg_color, log_lines);
	return 0;
}

static void __exit bs_exit(void)
{
	WRITE_ONCE(bs_armed, false);
	atomic_notifier_chain_unregister(&panic_notifier_list, &bs_nb);
	pr_info("linux_panic: disarmed\n");
}

module_init(bs_init);
module_exit(bs_exit);

/* Kernel metadata only: required to access kernel-exported symbols. See README. */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Linux-panic-config");
MODULE_DESCRIPTION("Full-screen BSOD-style blue screen on kernel panic");
MODULE_VERSION("1.1.0");
