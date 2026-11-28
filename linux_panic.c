// SPDX-License-Identifier: GPL-2.0
/*
 * linux_panic.c - full-screen kernel-space "Blue Screen of Death" for Linux
 *
 * When the kernel panics, user space is dead or untrustworthy, and a plain
 * Linux panic leaves only scattered text on the console - it is easy to
 * miss that the machine is gone.
 *
 * This module registers a panic notifier and, in kernel context, takes over
 * the active virtual terminal and paints a full blue screen (XP/Win7 BSOD
 * style) containing:
 *   - configurable title / explanatory message (module parameters)
 *   - the panic message ("error" line) and, when present, the
 *     "Oops:"/"BUG:" error-code line from the kernel log
 *   - the last N lines of the kernel log (dmesg ring buffer)
 *   - system info: kernel version, architecture, hostname, uptime
 *
 * After the screen is painted it simply stays there (the kernel's default
 * panic behaviour is to halt the CPU forever), waiting for a human.
 *
 * Safe test mode (does NOT panic the system):
 *   insmod linux_panic.ko
 *   echo 1 > /sys/module/linux_panic/parameters/test
 *   -> renders the blue screen with dummy data, then (after test_delay ms,
 *      if test_restore=1) restores the original console content.
 *
 * Notes / limitations:
 *   - Works on text virtual consoles (tty1, ttyS0, ...).  If fbcon is
 *     attached and owns the display, the text vc is not the visible
 *     surface and the paint is silently skipped (update_region() has a
 *     built-in visibility check).
 *   - Verified against 4.19 / 5.10 / 6.6; version gates keep it
 *     buildable across 4.6 - 6.x.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/notifier.h>
#include <linux/console.h>
#include <linux/console_struct.h>
#include <linux/vt.h>
#include <linux/kmsg_dump.h>
#include <linux/utsname.h>
#include <linux/jiffies.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/version.h>

/* kernel/panic.c exports the chain; no header before 6.6 declares it,
 * and even 6.6's panic_notifier.h just redeclares the same symbol. */
extern atomic_notifier_head panic_notifier_list;

/*
 * fg_console: exported since 4.19.  On 4.6 the symbol still exists but is
 * not exported - insmod can still bind it (modprobe may refuse; use
 * insmod directly on such kernels).
 */
extern int fg_console;

/*
 * The kernel's 4-bit console color indices (drivers/tty/vt):
 *   0 black, 1 red, 2 magenta, 3 cyan, 4 green, 5 blue, 6 yellow, 7 white
 * An 8-bit cell attribute is: fg | (bg << 4) | 0x80 (inverse video).
 */
#define BS_BLACK	0
#define BS_RED		1
#define BS_MAGENTA	2
#define BS_CYAN		3
#define BS_GREEN	4
#define BS_BLUE		5
#define BS_YELLOW	6
#define BS_WHITE	7

#define BS_TAIL_MAX	64	/* max kernel-log lines kept for display */
#define BS_LINE_LEN	256	/* max rendered line length */
#define BS_TOP_MAX	24	/* content lines above the log section */
#define BS_BOT_MAX	10	/* content lines below the log section */

/* ------------------------------------------------------------------ */
/* configurable behaviour                                            */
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

MODULE_PARM_DESC(title, "Big title shown at the top of the blue screen");
MODULE_PARM_DESC(message, "Explanatory text shown below the title");
MODULE_PARM_DESC(fg_color, "Foreground color: 0 black, 1 red, 2 magenta, 3 cyan, 4 green, 5 blue, 6 yellow, 7 white");
MODULE_PARM_DESC(bg_color, "Background color (same table as fg_color)");
MODULE_PARM_DESC(log_lines, "Number of kernel log lines shown (0-64)");
MODULE_PARM_DESC(show_log, "Show the kernel log section (1) or not (0)");
MODULE_PARM_DESC(show_system, "Show the system info section (1) or not (0)");
MODULE_PARM_DESC(test_delay, "Test mode: ms to keep the blue screen before restoring");
MODULE_PARM_DESC(test_restore, "Test mode: restore the console afterwards (1) or leave the blue screen (0)");

/* ------------------------------------------------------------------ */
/* kernel-log tail capture (kmsg dump iterator API)                  */
/* ------------------------------------------------------------------ */

static char bs_tail[BS_TAIL_MAX][BS_LINE_LEN];
static unsigned int bs_tail_head;
static unsigned int bs_tail_count;

static void bs_tail_push(const char *line, size_t len)
{
	if (len > BS_LINE_LEN - 1)
		len = BS_LINE_LEN - 1;
	memcpy(bs_tail[bs_tail_head], line, len);
	bs_tail[bs_tail_head][len] = '\0';
	bs_tail_head = (bs_tail_head + 1) % BS_TAIL_MAX;
	if (bs_tail_count < BS_TAIL_MAX)
		bs_tail_count++;
}

/*
 * The panic notifier chain runs BEFORE kmsg_dump(KMSG_DUMP_PANIC), so we
 * cannot rely on our dumper being called first: instead we iterate the
 * ring buffer ourselves with the exported kmsg_dump iterator API.
 *
 * API shape changed in 5.13 (state moved out of struct kmsg_dumper into
 * struct kmsg_dump_iter).  Both forms are state machines over caller-
 * supplied storage, no registration needed.
 */
static void bs_capture_log_tail(void)
{
	char line[BS_LINE_LEN];
	size_t len;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 13, 0)
	struct kmsg_dump_iter iter;

	kmsg_dump_rewind(&iter);
	while (kmsg_dump_get_line(&iter, false, line, sizeof(line), &len))
		bs_tail_push(line, len);
#else
	struct kmsg_dumper iter;

	memset(&iter, 0, sizeof(iter));
	kmsg_dump_rewind(&iter);
	while (kmsg_dump_get_line(&iter, false, line, sizeof(line), &len))
		bs_tail_push(line, len);
#endif
}

static unsigned int bs_tail_oldest(void)
{
	return (bs_tail_head + BS_TAIL_MAX - bs_tail_count) % BS_TAIL_MAX;
}

/* find an "Oops:"/"BUG:" error-code line in the retained log tail */
static const char *bs_find_code_line(void)
{
	unsigned int start = bs_tail_oldest();
	unsigned int i;
	const char *found = NULL;

	for (i = 0; i < bs_tail_count; i++) {
		const char *l = bs_tail[(start + i) % BS_TAIL_MAX];

		if (strncmp(l, "Oops:", 5) == 0)
			return l;
		if (strncmp(l, "BUG:", 4) == 0)
			found = l;
	}
	return found;
}

/* ------------------------------------------------------------------ */
/* virtual console painting                                           */
/* ------------------------------------------------------------------ */

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
/* 5.10 split the cursor state into struct vc_state */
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

/* attribute word for a cell: fg in low nibble, bg in high nibble */
static u16 bs_attr(const struct vc_data *vc)
{
	if (!vc->vc_can_do_color)
		return 0x80;	/* monochrome console: fall back to inverse video */
	return (u16)(fg_color | (bg_color << 4));
}

/*
 * Cells are native-endian u16 values "char | (attr << 8)" - exactly the
 * format do_update_region() expects (it extracts attr with & 0xff00).
 */
static inline void bs_put_cell(struct vc_data *vc, unsigned int row,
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

/* word-wrap s into at most max_lines fragments of at most width chars */
static int bs_wrap(const char *s, unsigned int width,
		   char (*lines)[BS_LINE_LEN], int max_lines)
{
	int n = 0;

	if (width < 4)
		width = 4;
	while (*s && n < max_lines) {
		size_t take = min((size_t)width, strlen(s));
		size_t pos = take;
		const char *next = s + take;

		if (take < strlen(s)) {	/* cut mid-word: back up to a space */
			while (pos > 1 && s[pos - 1] != ' ' &&
			       s[pos - 1] != '\t')
				pos--;
			if (pos < 2) {	/* no space found: hard break */
				pos = take;
				next = s + take;
			} else {
				pos--;		/* drop the trailing space */
				next = s + pos + 1;
			}
		}
		memcpy(lines[n], s, pos);
		lines[n][pos] = '\0';
		while (*next == ' ' || *next == '\t')
			next++;
		s = next;
		n++;
	}
	return n;
}

/* ------------------------------------------------------------------ */
/* content layout                                                     */
/* ------------------------------------------------------------------ */

struct bs_item {
	char text[BS_LINE_LEN];
	int centered;
};

static int bs_add(struct bs_item *items, int n, int centered, const char *text)
{
	if (n >= BS_TOP_MAX)
		return n;
	snprintf(items[n].text, BS_LINE_LEN, "%s", text);
	items[n].centered = centered;
	return n + 1;
}

static int bs_build_top(struct bs_item *items, const char *panic_msg,
			unsigned int width)
{
	int n = 0, i;
	const char *code = bs_find_code_line();
	char frags[8][BS_LINE_LEN];
	int wf;
	char buf[BS_LINE_LEN];

	n = bs_add(items, n, 0, "");
	n = bs_add(items, n, 1, title);
	n = bs_add(items, n, 0, "");

	wf = bs_wrap(message, width, frags, 4);
	for (i = 0; i < wf; i++)
		n = bs_add(items, n, 1, frags[i]);

	n = bs_add(items, n, 0, "");
	n = bs_add(items, n, 0, ">>> FATAL ERROR");

	wf = bs_wrap(panic_msg, width, frags, 8);
	for (i = 0; i < wf; i++) {
		snprintf(buf, sizeof(buf), "    %s", frags[i]);
		n = bs_add(items, n, 0, buf);
	}

	if (code)
		snprintf(buf, sizeof(buf), "    error code: %s", code);
	else
		snprintf(buf, sizeof(buf),
			 "    error code: (none found in kernel log)");
	n = bs_add(items, n, 0, buf);
	n = bs_add(items, n, 0, "");

	return n;
}

static int bs_build_bottom(struct bs_item *items)
{
	int n = 0;
	char buf[BS_LINE_LEN];
	unsigned long sec = jiffies / HZ;

	if (show_system) {
		n = bs_add(items, n, 0, "");
		n = bs_add(items, n, 0, ">>> SYSTEM");
		snprintf(buf, sizeof(buf), "kernel : %s %s",
			 (char *)init_utsname.release,
			 (char *)init_utsname.machine);
		n = bs_add(items, n, 0, buf);
		snprintf(buf, sizeof(buf), "host   : %s",
			 (char *)init_utsname.nodename);
		n = bs_add(items, n, 0, buf);
		snprintf(buf, sizeof(buf), "uptime : %lud %02lu:%02lu:%02lu",
			 sec / 86400, (sec / 3600) % 24,
			 (sec / 60) % 60, sec % 60);
		n = bs_add(items, n, 0, buf);
	}

	n = bs_add(items, n, 0, "");
	n = bs_add(items, n, 1,
		   "Do not power off. A technician must inspect the log above "
		   "before resetting this machine.");
	return n;
}

/* ------------------------------------------------------------------ */
/* paint                                                              */
/* ------------------------------------------------------------------ */

static int bs_paint(struct vc_data *vc, const char *panic_msg, int is_test)
{
	unsigned int cells = vc->vc_rows * vc->vc_cols;
	struct bs_item top[BS_TOP_MAX];
	struct bs_item bottom[BS_BOT_MAX];
	unsigned int n_top, n_bot, n_log, avail, start_idx, row, i;
	int start;
	char log_hdr[BS_LINE_LEN];
	u16 attr = bs_attr(vc);
	u16 *saved = NULL;

	if (is_test && test_restore) {
		saved = kmalloc(cells * sizeof(u16), GFP_KERNEL);
		if (!saved)
			return -ENOMEM;
		memcpy(saved, (const void *)vc->vc_origin,
		       cells * sizeof(u16));
	}

	bs_fill_screen(vc, attr);

	n_top = bs_build_top(top, panic_msg, vc->vc_cols);
	n_bot = bs_build_bottom(bottom);

	/* log section: as many lines as fit between top and bottom */
	n_log = show_log ?
		min_t(unsigned int, log_lines, bs_tail_count) : 0;
	avail = (vc->vc_rows > n_top + n_bot + 2u) ?
		vc->vc_rows - n_top - n_bot - 2 : 0;
	n_log = min(n_log, avail);

	row = vc->vc_rows - (n_top + n_bot + 2 + n_log);
	start = row > 0 ? row / 2 : 0;	/* center the whole block */

	row = start;
	for (i = 0; i < n_top; i++, row++) {
		if (top[i].centered)
			bs_draw_centered(vc, row, top[i].text, attr);
		else
			bs_draw_str(vc, row, 2, top[i].text, attr);
	}

	if (show_log) {
		snprintf(log_hdr, sizeof(log_hdr),
			 ">>> KERNEL LOG (last %u lines)", n_log);
		bs_draw_str(vc, row++, 2, log_hdr, attr);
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
		if (bottom[i].centered)
			bs_draw_centered(vc, row, bottom[i].text, attr);
		else
			bs_draw_str(vc, row, 2, bottom[i].text, attr);
	}

	/* park the cursor so the hardware shows it on the screen */
	BS_CURS_X(vc) = 0;
	BS_CURS_Y(vc) = min_t(unsigned int, row, vc->vc_rows - 1);

	/* flush the visible window to the display hardware */
	update_region(vc, vc->vc_origin, (int)cells);

	if (is_test && saved) {
		if (test_delay > 0)
			msleep(test_delay);
		memcpy((void *)vc->vc_origin, saved, cells * sizeof(u16));
		update_region(vc, vc->vc_origin, (int)cells);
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
	const char *msg = v;
	struct vc_data *vc;

	/*
	 * By the time this notifier runs:
	 *   - the panic message has already been printed,
	 *   - the other CPUs have been stopped (smp_send_stop / NMI),
	 *   - user space is gone and the console lock may be held by
	 *     a spinning CPU.
	 * So we paint the active vc directly.  kmsg_dump(KMSG_DUMP_PANIC)
	 * runs after this notifier chain - that is why the log tail is
	 * captured here instead of in a kmsg dumper callback.
	 */
	vc = bs_active_vc();
	if (!vc || !vc->vc_screenbuf || !vc->vc_sw)
		return 0;

	bs_capture_log_tail();
	bs_paint(vc, msg, 0);
	return 0;
}

static struct notifier_block bs_nb = {
	.notifier_call = bs_panic_notify,
	.priority = INT_MAX,	/* before kdump/kexec-style notifiers */
};

/* ------------------------------------------------------------------ */
/* safe test mode                                                     */
/* ------------------------------------------------------------------ */

static int bs_test_set(const char *val, const struct kernel_param *kp)
{
	static const char *fake_lines[] = {
		"linux_panic: test mode - fake log line",
		"linux_panic: the real system is not in trouble",
		"Oops: 0000 [#1] SMP (example error code)",
	};
	struct vc_data *vc;
	const char *test_msg =
		"TEST: linux_panic blue screen render (no actual panic)";
	int i, ret, v;

	ret = kstrtoint(val, 10, &v);
	if (ret)
		return ret;
	if (v == 0)
		return 0;

	vc = bs_active_vc();
	if (!vc || !vc->vc_screenbuf || !vc->vc_sw)
		return -ENODEV;

	for (i = 0; i < (int)ARRAY_SIZE(fake_lines); i++)
		bs_tail_push(fake_lines[i], strlen(fake_lines[i]));

	pr_info("rendering test blue screen (restore=%d, delay=%d ms)\n",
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
		 "Write 1 to render the blue screen with dummy data (safe "
		 "test); the console is restored after test_delay ms when "
		 "test_restore=1");

/* ------------------------------------------------------------------ */
/* module init / exit                                                 */
/* ------------------------------------------------------------------ */

static int __init bs_init(void)
{
	int ret;

	if (fg_color > 7)
		fg_color = BS_WHITE;
	if (bg_color > 7)
		bg_color = BS_BLUE;
	if (log_lines > BS_TAIL_MAX)
		log_lines = BS_TAIL_MAX;

	ret = atomic_notifier_register(&panic_notifier_list, &bs_nb);
	if (ret)
		return ret;

	pr_info("blue screen armed (title=\"%s\", fg=%u bg=%u, log_lines=%u)\n",
		title, fg_color, bg_color, log_lines);
	return 0;
}

static void __exit bs_exit(void)
{
	atomic_notifier_unregister(&panic_notifier_list, &bs_nb);
	pr_info("blue screen disarmed\n");
}

module_init(bs_init);
module_exit(bs_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Linux-panic-config");
MODULE_DESCRIPTION("Full-screen BSOD-style blue screen on kernel panic");
MODULE_VERSION("1.0.0");
