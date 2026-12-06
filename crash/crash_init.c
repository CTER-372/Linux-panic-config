// SPDX-License-Identifier: GPL-2.0-only
/*
 * crash_init.c - /init for the linux-panic kexec crash kernel.
 *
 * The normal kernel panics, kexec jumps here, and this process paints a
 * full-screen blue panic screen on the firmware framebuffer or VGA text
 * console.  It then halts the machine; nothing restarts.
 *
 * The crash kernel is started with the distribution kernel image and a tiny
 * initramfs built by build-initramfs.sh.  That initramfs carries:
 *
 *   /init                 this program
 *   /modules.first        display modules tried first (simpledrm)
 *   /modules.native       modules of the real GPU driver, last resort
 *
 * If the firmware framebuffer or the VGA text console is already available,
 * the native driver is never loaded: probing a real GPU in a crash kernel is
 * risky and can hang.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <linux/kd.h>
#include <linux/reboot.h>
#include <linux/vt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define LOG_TAIL_MAX 8

static int con_fd = -1;
static int con_cols = 80;
static char log_tail[LOG_TAIL_MAX][160];
static int log_tail_count;

static void write_all(const char *buf, size_t len)
{
	while (len > 0) {
		ssize_t n = write(con_fd, buf, len);

		if (n <= 0)
			return;
		buf += n;
		len -= (size_t)n;
	}
}

static void out(const char *s)
{
	write_all(s, strlen(s));
}

static void nl(void)
{
	write_all("\r\n", 2);
}

static void blank(int n)
{
	while (n-- > 0)
		nl();
}

static void center(const char *s)
{
	size_t len = strlen(s);
	int pad = (con_cols - (int)len) / 2;

	if (pad < 0)
		pad = 0;
	write_all(" ", (size_t)pad);
	out(s);
	nl();
}

/* print a paragraph, wrapping at spaces to the console width */
static void wrap(const char *text, const char *prefix)
{
	char line[512];
	size_t plen = strlen(prefix);

	while (*text) {
		size_t used;
		const char *p = text;

		memcpy(line, prefix, plen);
		used = plen;

		while (*p) {
			const char *start;
			size_t wlen;

			while (*p == ' ')
				p++;
			start = p;
			while (*p && *p != ' ')
				p++;
			wlen = (size_t)(p - start);
			if (wlen == 0)
				break;
			if (used > plen && used + 1 + wlen > (size_t)con_cols)
				break;
			if (wlen > (size_t)con_cols - used)
				wlen = (size_t)con_cols - used;
			if (used > plen)
				line[used++] = ' ';
			if (used + wlen >= sizeof(line))
				wlen = sizeof(line) - used - 1;
			memcpy(line + used, start, wlen);
			used += wlen;
		}
		line[used] = '\0';
		out(line);
		nl();

		while (*p == ' ')
			p++;
		text = p;
	}
}

static void read_trim(const char *path, char *dst, size_t size)
{
	int fd = open(path, O_RDONLY);
	ssize_t n;

	dst[0] = '\0';
	if (fd < 0)
		return;
	n = read(fd, dst, size - 1);
	close(fd);
	if (n <= 0)
		return;
	dst[n] = '\0';
	while (n > 0 && (dst[n - 1] == '\n' || dst[n - 1] == '\r'))
		dst[--n] = '\0';
}

static int load_module_file(const char *path)
{
	struct stat st;
	void *buf;
	int fd;
	ssize_t got = 0;

	fd = open(path, O_RDONLY);
	if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	buf = malloc((size_t)st.st_size);
	if (!buf) {
		close(fd);
		return -1;
	}
	while (got < st.st_size) {
		ssize_t n = read(fd, (char *)buf + got, (size_t)(st.st_size - got));

		if (n <= 0)
			break;
		got += n;
	}
	close(fd);
	if (got != st.st_size) {
		free(buf);
		return -1;
	}
	if (syscall(SYS_init_module, buf, (unsigned long)got, "") != 0) {
		free(buf);
		return -1;
	}
	free(buf);
	return 0;
}

static void load_module_list(const char *manifest)
{
	FILE *f = fopen(manifest, "r");
	char line[512];

	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		size_t n = strlen(line);

		while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
			line[--n] = '\0';
		if (n > 0)
			load_module_file(line);
	}
	fclose(f);
}

static int have_framebuffer(void)
{
	return access("/dev/fb0", F_OK) == 0;
}

static int have_text_console(void)
{
	return access("/sys/class/vtconsole/vtcon0", F_OK) == 0 ||
	       access("/sys/class/vtconsole/vtcon1", F_OK) == 0;
}

static void wait_for_display(int seconds)
{
	int i;

	for (i = 0; i < seconds * 20; i++) {
		if (have_framebuffer() || have_text_console())
			return;
		usleep(50000);
	}
}

static void bring_up_display(void)
{
	/* Preferred: firmware framebuffer through simpledrm. */
	load_module_list("/modules.first");
	wait_for_display(2);

	/* Last resort: the real GPU driver.  Can be slow, so only try it if the
	 * generic paths produced nothing at all. */
	if (!have_framebuffer() && !have_text_console()) {
		load_module_list("/modules.native");
		wait_for_display(3);
	}
}

static void setup_console(void)
{
	struct vt_stat vts;
	int fd;

	fd = open("/dev/tty0", O_RDWR | O_NOCTTY);
	if (fd < 0)
		fd = open("/dev/console", O_RDWR | O_NOCTTY);
	if (fd < 0) {
		static const char msg[] =
			"linux-panic: no console device available\r\n";

		(void)!write(1, msg, sizeof(msg) - 1);
		sleep(2);
		reboot(RB_HALT_SYSTEM);
		for (;;)
			pause();
	}
	con_fd = fd;

	if (ioctl(fd, VT_GETSTATE, &vts) == 0)
		ioctl(fd, VT_ACTIVATE, vts.v_active);
	ioctl(fd, KDSETMODE, KD_TEXT);
}

static char *read_all(const char *path, size_t *lenp)
{
	struct stat st;
	char *buf;
	size_t off = 0;
	size_t want;
	off_t start = 0;
	int fd;

	*lenp = 0;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return NULL;
	if (fstat(fd, &st) != 0 || st.st_size <= 0) {
		close(fd);
		return NULL;
	}
	if (st.st_size > (1 << 20))
		start = st.st_size - (1 << 20);
	want = (size_t)(st.st_size - start);
	if (start > 0 && lseek(fd, start, SEEK_SET) < 0) {
		close(fd);
		return NULL;
	}
	buf = malloc(want + 1);
	if (!buf) {
		close(fd);
		return NULL;
	}
	while (off < want) {
		ssize_t n = read(fd, buf + off, want - off);

		if (n <= 0)
			break;
		off += (size_t)n;
	}
	close(fd);
	if (off == 0) {
		free(buf);
		return NULL;
	}
	buf[off] = '\0';
	*lenp = off;
	return buf;
}

/*
 * The crashed kernel may have written its log to pstore (ramoops/efi).  The
 * crash kernel has no other way to know what happened, because the panic
 * message itself is not passed through kexec.
 */
static void collect_pstore_tail(void)
{
	static const char *paths[] = {
		"/sys/fs/pstore/dmesg-ramoops-0",
		"/sys/fs/pstore/console-ramoops-0",
		"/sys/fs/pstore/dmesg-efi-0",
		NULL,
	};
	char *buf = NULL;
	size_t len = 0;
	char *ring[LOG_TAIL_MAX];
	int ring_n = 0;
	int ring_pos = 0;
	int i;
	char *p;

	for (i = 0; paths[i]; i++) {
		buf = read_all(paths[i], &len);
		if (buf)
			break;
	}
	if (!buf)
		return;

	p = buf;
	while (*p) {
		char *e = strchr(p, '\n');

		if (e)
			*e = '\0';
		if (*p) {
			ring[ring_pos] = p;
			ring_pos = (ring_pos + 1) % LOG_TAIL_MAX;
			if (ring_n < LOG_TAIL_MAX)
				ring_n++;
		}
		if (!e)
			break;
		p = e + 1;
	}

	for (i = 0; i < ring_n; i++) {
		int idx = (ring_pos + LOG_TAIL_MAX - ring_n + i) % LOG_TAIL_MAX;

		snprintf(log_tail[log_tail_count], sizeof(log_tail[0]), "%s",
			 ring[idx]);
		log_tail_count++;
	}
	free(buf);
}

static void paint(void)
{
	char kernel[128] = "";
	char host[128] = "";
	char line[256];
	char rule[128];
	int rule_len = con_cols - 4;
	int i;

	if (rule_len > 62)
		rule_len = 62;
	if (rule_len < 10)
		rule_len = 10;
	memset(rule, '-', (size_t)rule_len);
	rule[rule_len] = '\0';

	read_trim("/proc/sys/kernel/osrelease", kernel, sizeof(kernel));
	read_trim("/proc/sys/kernel/hostname", host, sizeof(host));

	out("\033[?25l\033[0m\033[44m\033[97m\033[2J\033[H");
	blank(1);
	center("Linux Kernel Panic");
	center(rule);
	nl();
	wrap("The system has stopped because the Linux kernel hit a fatal error. "
	     "The desktop and all user processes are gone.", "   ");
	wrap("This screen is drawn by the crash kernel that kexec started after "
	     "the panic.", "   ");
	nl();
	wrap(">>> LAST KERNEL LOG", "   ");
	if (log_tail_count == 0) {
		wrap("(pstore log not available; the full dump is in /proc/vmcore)",
		     "   ");
	} else {
		for (i = 0; i < log_tail_count; i++) {
			int max = con_cols - 6;
			size_t len = strlen(log_tail[i]);

			if (max < 16)
				max = 16;
			if ((int)len > max)
				len = (size_t)max;
			out("   ");
			write_all(log_tail[i], len);
			nl();
		}
	}
	nl();
	wrap(">>> SYSTEM", "   ");
	snprintf(line, sizeof(line), "   kernel : %s", kernel[0] ? kernel : "unknown");
	out(line);
	nl();
	snprintf(line, sizeof(line), "   host   : %s", host[0] ? host : "unknown");
	out(line);
	nl();
	wrap("board  : crash kernel (kexec)", "   ");
	nl();
	wrap("Do not power off. A technician must inspect this machine before "
	     "resetting it.", "   ");
	nl();
	out("\033[0m");
}

int main(void)
{
	struct winsize ws;

	mkdir("/proc", 0555);
	mkdir("/sys", 0555);
	mkdir("/dev", 0755);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);

	if (access("/dev/tty0", F_OK) != 0)
		mknod("/dev/tty0", S_IFCHR | 0600, makedev(4, 0));
	if (access("/dev/console", F_OK) != 0)
		mknod("/dev/console", S_IFCHR | 0600, makedev(5, 1));

	bring_up_display();

	/* pstore modules were loaded with the first batch, so mount it now. */
	mkdir("/sys/fs/pstore", 0755);
	mount("pstore", "/sys/fs/pstore", "pstore", 0, NULL);

	setup_console();

	if (ioctl(con_fd, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
		con_cols = ws.ws_col;
	if (con_cols > 100)
		con_cols = 100;
	if (con_cols < 40)
		con_cols = 40;

	collect_pstore_tail();
	usleep(300000);
	paint();

	sync();
	reboot(RB_HALT_SYSTEM);
	for (;;)
		pause();
}
