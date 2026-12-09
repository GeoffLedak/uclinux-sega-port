/*
 * filemgr.c -- File Manager, running programs, and the music player
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include "win.h"

/* ---------------------------------------------------------------- */
/* Running Linux programs                                            */
/* ---------------------------------------------------------------- */

/* Start a program in the background, with its input and output on
 * /dev/null (the console is busy showing us). Returns its pid. */
int run_program(const char *cmd)
{
	char buf[PATH_LEN + 16], *argv[16], path[PATH_LEN], *p;
	int argc = 0, pid, fd;
	struct stat st;

	strncpy(buf, cmd, sizeof buf - 1);
	buf[sizeof buf - 1] = 0;
	for (p = strtok(buf, " \t"); p && argc < 15; p = strtok(0, " \t"))
		argv[argc++] = p;
	argv[argc] = 0;
	if (!argc)
		return -1;
	if (strchr(argv[0], '/'))
		snprintf(path, sizeof path, "%s", argv[0]);
	else
		sprintf(path, "/bin/%s", argv[0]);
	if (stat(path, &st) < 0 || !(st.st_mode & 0111))
		return -1;
	pid = vfork();
	if (pid == 0) {
		fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			dup2(fd, 2);
			if (fd > 2)
				close(fd);
		}
		execv(path, argv);
		_exit(127);
	}
	return pid;
}

/* ---------------- music ---------------- */

typedef struct {
	int pid;
	char name[40];
} Music;

static int music_proc(Win *w, int msg, int a, int b)
{
	Music *m = w->data;

	switch (msg) {
	case M_PAINT:
		draw_icon(8, 8, icon_music, 16);
		text(30, 8, m->pid > 0 ? "Playing:" : "Finished:", C_WHITE, F_BOLD);
		text(30, 18, m->name, C_SILVER, F_UI);
		return 1;
	case M_TIMER:
		if (m->pid > 0 && kill(m->pid, 0) < 0) {
			m->pid = 0;
			win_set_text(w, "Music");
			win_show(ctl_find(w, 1), 0);
			invalidate(w);
		}
		return 1;
	case M_COMMAND:
		if (a == 1) {
			send(w, M_CLOSE, 0, 0);
			return 1;
		}
		break;
	case M_DESTROY:
		if (m->pid > 0)
			kill(m->pid, SIGTERM);
		free(m);
		return 1;
	}
	return def_proc(w, msg, a, b);
}

static void play_music(const char *path)
{
	char cmd[PATH_LEN + 16];
	const char *base = strrchr(path, '/');
	Music *m = calloc(1, sizeof *m);
	Win *w;

	if (!m)
		return;
	snprintf(cmd, sizeof cmd, "vgmplay %s", path);
	m->pid = run_program(cmd);
	if (m->pid < 0) {
		free(m);
		msgbox(active, "Music", "Cannot start vgmplay.", MB_OK | MB_STOP);
		return;
	}
	strncpy(m->name, base ? base + 1 : path, sizeof m->name - 1);
	w = win_create(root, 90, 150, 150, 64, S_CAPTION | S_SYSMENU | S_MINBOX | S_BORDER,
		       "Music - Playing", music_proc, m);
	w->icon = icon_music;
	ctl_button(w, 52, 32, 44, 14, "Stop", 1, 1);
	set_timer(w, 30);
}

static int ends_with(const char *s, const char *e)
{
	int ls = strlen(s), le = strlen(e), i;

	if (ls < le)
		return 0;
	for (i = 0; i < le; i++) {
		int a = s[ls - le + i], b = e[i];
		if (a >= 'A' && a <= 'Z') a += 32;
		if (a != b)
			return 0;
	}
	return 1;
}

void open_file(const char *path)
{
	struct stat st;

	if (stat(path, &st) < 0) {
		msgbox(active, "File Manager", "Cannot find this file.", MB_OK | MB_EXCLAIM);
		return;
	}
	if (S_ISDIR(st.st_mode))
		app_filemgr(path);
	else if (ends_with(path, ".vgm") || ends_with(path, ".vgz"))
		play_music(path);
	else if (ends_with(path, ".bmp"))
		msgbox(active, "File Manager", "Open pictures from Paint\n(File, Open).", MB_OK | MB_INFO);
	else if (st.st_mode & 0111) {
		if (msgbox(active, "Run", "Programs run in the background, without\n"
			   "a screen: their output is thrown away.\n\nRun it anyway?",
			   MB_YESNO | MB_QUESTION) == ID_YES && run_program(path) < 0)
			msgbox(active, "Run", "Cannot run this program.", MB_OK | MB_STOP);
	} else
		app_notepad(path);
}


/* ---------------------------------------------------------------- */
/* File Manager                                                      */
/* ---------------------------------------------------------------- */

/*
 * A window on a folder: a toolbar (back, forward, up, the path as
 * buttons to click, the views), places down the left, the files, and a
 * status bar. Files are chosen with the mouse (Ctrl+click adds or takes
 * away one, Shift+click a run of them, dragging round them a box of
 * them) or the keyboard; then they are opened, cut or copied and
 * pasted, dragged to a folder or to another File Manager window,
 * renamed or deleted. The clipboard is the one the Text Editor uses:
 * copied files go on it as their paths, one a line, so a path copied
 * as text can be pasted as a file too.
 */

enum { V_ICONS, V_SMALL, V_LIST, V_DETAILS };		/* views */
enum { SORT_NAME, SORT_SIZE, SORT_TIME, SORT_TYPE };
enum { FK_DIR, FK_PROGRAM, FK_TEXT, FK_MUSIC, FK_PICTURE, FK_OTHER };

typedef struct {
	char *name;
	long size, mtime;
	unsigned short mode;
	unsigned char kind;
	unsigned char sel;	/* 1: chosen; 2: chosen when the box was started */
	unsigned char cut;	/* cut to the clipboard: drawn dimmed */
	short tw;		/* the name's width */
} Entry;

#define HIST	16		/* back and forward */
#define NSEG	24		/* the path's buttons */

typedef struct FileMgr FileMgr;
struct FileMgr {
	FileMgr *next;			/* all File Manager windows */
	Win *w, *view, *hdr, *places, *crumbs, *addr, *tb[6];
	char dir[PATH_LEN];
	Entry *e;
	int n, cap;
	int mode, sort, rev, dirs_first, hidden, show_places;
	int plw, pl_sizing;		/* places: how wide; being made wider */
	int cur, anchor, hover, drop;	/* items, -1 = none */
	int kbd;			/* the keyboard was used: show the focus */
	int scroll;			/* pixels down, or across in the list view */
	int hscroll;			/* details: pixels across */
	int colw[4];			/* details: name (0: fill the view), size, date, type */
	int resizing, rs_x0, rs_w0;	/* a column being made wider, from where */
	int namew;			/* small icons, list: the column width */
	int files, dirs, rdonly;
	long bytes, freeb;
	char *hist[HIST];
	int hn, hpos;
	/* the mouse */
	int px, py;			/* where the button went down (content) */
	int press, pressed_sel, dragging, banding, band_mods;
	int mx, my;			/* the pointer (view client) */
	Rect band;			/* content coordinates */
	int pdrop, phover;		/* places: the drop target, the pointer */
	/* typing the start of a name */
	char find[32];
	int nfind;
	unsigned long find_time;
	/* the path's buttons: where each ends in dir, and its place */
	int nseg, seg_first;
	short seg_end[NSEG], seg_l[NSEG], seg_r[NSEG];
};

static FileMgr *fms;
/* what new windows start with: what was chosen last */
static int def_mode = V_ICONS, def_sort = SORT_NAME, def_rev, def_dirs_first = 1,
	   def_hidden, def_places = 1;
static int def_colw[4] = { 0, 48, 46, 56 };
static const char *const col_names[4] = { "Name", "Size", "Date", "Type" };

#define TB_H	16		/* toolbar */
#define ST_H	11		/* status bar */
static int pl_w;			/* places, in a new window: as wide as the
				 * longest name, or as last dragged */
#define PL_W	f->plw
#define PL_MIN	24
#define HDR_H	11		/* the details view's column headings */
#define PAD	2
#define ICON_CW	54		/* icon view: least cell width */
#define ICON_CH	40
#define ROW_H	10
#define TBB	15		/* toolbar button */

enum {
	CM_NEWWIN = 1, CM_NEWFOLDER, CM_NEWFILE, CM_OPEN, CM_OPENWIN, CM_OPENTEXT,
	CM_RENAME, CM_DELETE, CM_PROPS, CM_RUN, CM_CLOSE,
	CM_CUT, CM_COPY, CM_PASTE, CM_PASTEINTO, CM_DUP, CM_SELALL, CM_INVERT, CM_COPYLOC,
	CM_V_ICONS, CM_V_SMALL, CM_V_LIST, CM_V_DETAILS,
	CM_S_NAME, CM_S_SIZE, CM_S_TIME, CM_S_TYPE, CM_S_DESC, CM_S_DIRS,
	CM_HIDDEN, CM_PLACES, CM_REFRESH, CM_BACK, CM_FWD, CM_UP, CM_LOCATION, CM_ABOUT,
	CM_DROPMOVE, CM_DROPCOPY, CM_DROPCANCEL,
	CM_GO = 60,		/* + place */
	TB_BACK = 80, TB_FWD, TB_UP, TB_ICONS, TB_LIST, TB_DETAILS
};

static const struct { const char *name, *path; } place[] = {
	{ "/", "/" },
	{ "Temp", "/tmp" },
	{ "Var", "/var" },
	{ "Config", "/etc" },
};
#define NPLACES	COUNT(place)

static MenuItem file_items[] = {
	{ "New &Window\tCtrl+N", CM_NEWWIN, 0 },
	{ "New &Folder...\tCtrl+Shift+N", CM_NEWFOLDER, 0 },
	{ "New &Text File...", CM_NEWFILE, 0 },
	{ 0, 0, 0 },
	{ "&Open\tEnter", CM_OPEN, 0 },
	{ "Open in New W&indow", CM_OPENWIN, 0 },
	{ "Open in Te&xt Editor", CM_OPENTEXT, 0 },
	{ 0, 0, 0 },
	{ "Re&name...\tF2", CM_RENAME, 0 },
	{ "&Delete...\tDel", CM_DELETE, 0 },
	{ "&Properties\tAlt+Enter", CM_PROPS, 0 },
	{ 0, 0, 0 },
	{ "&Run Command...", CM_RUN, 0 },
	{ "&Close\tCtrl+W", CM_CLOSE, 0 },
};
static MenuItem edit_items[] = {
	{ "Cu&t\tCtrl+X", CM_CUT, 0 },
	{ "&Copy\tCtrl+C", CM_COPY, 0 },
	{ "&Paste\tCtrl+V", CM_PASTE, 0 },
	{ "D&uplicate\tCtrl+D", CM_DUP, 0 },
	{ 0, 0, 0 },
	{ "Select &All\tCtrl+A", CM_SELALL, 0 },
	{ "&Invert Selection\tCtrl+Shift+A", CM_INVERT, 0 },
	{ 0, 0, 0 },
	{ "Copy &Location", CM_COPYLOC, 0 },
};
static MenuItem view_items[] = {
	{ "&Icons", CM_V_ICONS, 0 },
	{ "&Small Icons", CM_V_SMALL, 0 },
	{ "&List", CM_V_LIST, 0 },
	{ "&Details", CM_V_DETAILS, 0 },
	{ 0, 0, 0 },
	{ "Sort by &Name", CM_S_NAME, 0 },
	{ "Sort by Si&ze", CM_S_SIZE, 0 },
	{ "Sort by &Modified", CM_S_TIME, 0 },
	{ "Sort by &Type", CM_S_TYPE, 0 },
	{ "D&escending", CM_S_DESC, 0 },
	{ "&Folders First", CM_S_DIRS, 0 },
	{ 0, 0, 0 },
	{ "&Hidden Files\tAlt+.", CM_HIDDEN, 0 },
	{ "&Places Panel\tF9", CM_PLACES, 0 },
	{ 0, 0, 0 },
	{ "&Refresh\tF5", CM_REFRESH, 0 },
};
static MenuItem go_items[] = {
	{ "&Back\tAlt+Left", CM_BACK, 0 },
	{ "&Forward\tAlt+Right", CM_FWD, 0 },
	{ "&Up\tAlt+Up", CM_UP, 0 },
	{ "Edit &Location\tCtrl+L", CM_LOCATION, 0 },
	{ 0, 0, 0 },
	{ "&/", CM_GO + 0, 0 },
	{ "&Temp", CM_GO + 1, 0 },
	{ "&Var", CM_GO + 2, 0 },
	{ "&Config", CM_GO + 3, 0 },
};
static MenuItem help_items[] = {
	{ "&About File Manager...", CM_ABOUT, 0 },
};
static Menu fm_menus[] = {
	{ "&File", file_items, COUNT(file_items) },
	{ "&Edit", edit_items, COUNT(edit_items) },
	{ "&View", view_items, COUNT(view_items) },
	{ "&Go", go_items, COUNT(go_items) },
	{ "&Help", help_items, COUNT(help_items) },
};
static MenuBar fm_bar = { fm_menus, COUNT(fm_menus) };

/* right clicking a file or folder */
static MenuItem item_items[] = {
	{ "&Open", CM_OPEN, 0 },
	{ "Open in New W&indow", CM_OPENWIN, 0 },
	{ "Open in Te&xt Editor", CM_OPENTEXT, 0 },
	{ 0, 0, 0 },
	{ "Cu&t", CM_CUT, 0 },
	{ "&Copy", CM_COPY, 0 },
	{ "&Paste Into Folder", CM_PASTEINTO, 0 },
	{ "D&uplicate", CM_DUP, 0 },
	{ 0, 0, 0 },
	{ "Re&name...", CM_RENAME, 0 },
	{ "&Delete...", CM_DELETE, 0 },
	{ 0, 0, 0 },
	{ "Copy &Location", CM_COPYLOC, 0 },
	{ "P&roperties", CM_PROPS, 0 },
};
static Menu item_menu = { 0, item_items, COUNT(item_items) };

/* right clicking between them */
static MenuItem bg_items[] = {
	{ "&Paste", CM_PASTE, 0 },
	{ 0, 0, 0 },
	{ "New &Folder...", CM_NEWFOLDER, 0 },
	{ "New &Text File...", CM_NEWFILE, 0 },
	{ 0, 0, 0 },
	{ "Select &All", CM_SELALL, 0 },
	{ 0, 0, 0 },
	{ "&Icons", CM_V_ICONS, 0 },
	{ "&Small Icons", CM_V_SMALL, 0 },
	{ "&List", CM_V_LIST, 0 },
	{ "&Details", CM_V_DETAILS, 0 },
	{ 0, 0, 0 },
	{ "&Hidden Files", CM_HIDDEN, 0 },
	{ "&Refresh", CM_REFRESH, 0 },
	{ "P&roperties", CM_PROPS, 0 },
};
static Menu bg_menu = { 0, bg_items, COUNT(bg_items) };

/* dropping without Shift (move) or Ctrl (copy) held */
static MenuItem drop_items[] = {
	{ "&Move Here\tShift", CM_DROPMOVE, 0 },
	{ "&Copy Here\tCtrl", CM_DROPCOPY, 0 },
	{ 0, 0, 0 },
	{ "Cancel\tEsc", CM_DROPCANCEL, 0 },
};
static Menu drop_menu = { 0, drop_items, COUNT(drop_items) };

static const unsigned char *const big_icons[] = {
	icon_filemgr, icon_program, icon_doc, icon_music, icon_picture, icon_blank
};
static const unsigned char *const small_icons[] = {
	small_folder, small_program, small_file, small_music, small_picture, small_blank
};
static const char *const kind_names[] = {
	"Folder", "Program", "Text", "Music", "Picture", "File"
};

static int view_proc(Win *w, int msg, int a, int b);
static void fm_load(FileMgr *f);
static void fm_refresh(FileMgr *f);

/* ---------------- small helpers ---------------- */

static int lower(int c)
{
	return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int ci_cmp(const char *a, const char *b)
{
	while (*a && lower(*a) == lower(*b))
		a++, b++;
	return lower((unsigned char)*a) - lower((unsigned char)*b);
}

/* does s start with p (any case)? */
static int ci_prefix(const char *s, const char *p)
{
	while (*p && lower(*s) == lower(*p))
		s++, p++;
	return !*p;
}

static int file_kind(const char *name, int mode)
{
	static const char *const text_ext[] = {
		".txt", ".c", ".h", ".s", ".sh", ".md", ".cfg", ".conf", ".ini",
		".log", ".htm", ".html", ".csv", ".py", ".rc", ".asm", ".inc"
	};
	const char *dot = strrchr(name, '.');
	int i;

	if (S_ISDIR(mode))
		return FK_DIR;
	if (ends_with(name, ".vgm") || ends_with(name, ".vgz"))
		return FK_MUSIC;
	if (ends_with(name, ".bmp"))
		return FK_PICTURE;
	if (mode & 0111)
		return FK_PROGRAM;
	if (!dot || dot == name)
		return FK_TEXT;			/* (/etc: passwd, motd ...) */
	for (i = 0; i < COUNT(text_ext); i++)
		if (ends_with(name, text_ext[i]))
			return FK_TEXT;
	return FK_OTHER;
}

/* "Text", or for other files "IMG File" */
static const char *type_name(const Entry *e)
{
	static char b[16];
	const char *dot = strrchr(e->name, '.');
	int i;

	if (e->kind != FK_OTHER || !dot || dot == e->name || strlen(dot) > 5)
		return kind_names[e->kind];
	for (i = 0; dot[i + 1]; i++)
		b[i] = (dot[i + 1] >= 'a' && dot[i + 1] <= 'z') ? dot[i + 1] - 32 : dot[i + 1];
	strcpy(b + i, " File");
	return b;
}

static void fmt_size(char *b, long n)
{
	if (n < 1024)
		sprintf(b, "%ld B", n);
	else if (n < 10240)
		sprintf(b, "%ld.%ld KB", n >> 10, ((n & 1023) * 10) >> 10);
	else if (n < 1024L * 1024)
		sprintf(b, "%ld KB", (n + 512) >> 10);
	else
		sprintf(b, "%ld.%ld MB", n >> 20, ((n & 0xFFFFF) * 10) >> 20);
}

static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";

/* short (the details view): "14:32" today, "Dec 9" this year, else
 * "2025"; full: "9 Dec 2026, 14:32"; "" for none */
static void fmt_time(char *b, long t, int full)
{
	time_t tt = t, now = time(0);
	struct tm *tm;
	int year, yday;

	b[0] = 0;
	if (!t)
		return;
	tm = localtime(&now);
	year = tm->tm_year;
	yday = tm->tm_yday;
	tm = localtime(&tt);
	if (full)
		sprintf(b, "%d %.3s %d, %02d:%02d", tm->tm_mday, months + 3 * tm->tm_mon,
			1900 + tm->tm_year, tm->tm_hour, tm->tm_min);
	else if (tm->tm_year == year && tm->tm_yday == yday)
		sprintf(b, "%02d:%02d", tm->tm_hour, tm->tm_min);
	else if (tm->tm_year == year)
		sprintf(b, "%.3s %d", months + 3 * tm->tm_mon, tm->tm_mday);
	else
		sprintf(b, "%d", 1900 + tm->tm_year);
}

static void free_list(char **l, int n)
{
	int i;

	for (i = 0; i < n; i++)
		free(l[i]);
	free(l);
}

static char *dup_str(const char *s)
{
	char *d = malloc(strlen(s) + 1);

	if (d)
		strcpy(d, s);
	return d;
}

static const char *base_name(const char *path)
{
	const char *p = strrchr(path, '/');

	return (p && p[1]) ? p + 1 : path;
}

/* the folder path is in, into out (PATH_LEN) */
static void parent_dir(char *out, const char *path)
{
	char *p;

	snprintf(out, PATH_LEN, "%s", path);
	p = strrchr(out, '/');
	if (!p || p == out)
		strcpy(out, "/");
	else
		*p = 0;
}

/* in (relative to dir unless it starts with /) without ., .. and //,
 * into out (PATH_LEN) */
static void norm_path(char *out, const char *dir, const char *in)
{
	static char tmp[PATH_LEN];
	char *s, *o = out;

	path_join(tmp, dir, in);
	*o = 0;
	for (s = strtok(tmp, "/"); s; s = strtok(0, "/")) {
		if (!strcmp(s, "."))
			continue;
		if (!strcmp(s, "..")) {
			char *p = strrchr(out, '/');
			if (p)
				*p = 0;
			continue;
		}
		if (strlen(out) + strlen(s) + 2 >= PATH_LEN)
			break;
		strcat(out, "/");
		strcat(out, s);
	}
	if (!out[0])
		strcpy(out, "/");
}

/* is folder dir src, or inside it? (by the inodes: /tmp is /var/tmp) */
static int is_inside(const char *dir, const char *src)
{
	static char p[PATH_LEN];
	struct stat s, d, up;
	int k;

	if (stat(src, &s) < 0 || !S_ISDIR(s.st_mode))
		return 0;
	snprintf(p, sizeof p, "%s", dir);
	for (k = 0; k < 40; k++) {
		if (stat(p, &d) < 0)
			return 0;
		if (d.st_dev == s.st_dev && d.st_ino == s.st_ino)
			return 1;
		if (strlen(p) + 4 >= sizeof p)
			return 0;
		strcat(p, "/..");
		if (stat(p, &up) < 0 || (up.st_dev == d.st_dev && up.st_ino == d.st_ino))
			return 0;		/* (the root) */
	}
	return 0;
}

/* a name not yet used in dir: "base ext", or with copy, "base (copy) ext",
 * then "base (copy 2) ext"; without, "base 2 ext" ... (out: 256) */
static void free_name(const char *dir, const char *name, int copy, char *out)
{
	static char base[256], ext[32], path[PATH_LEN];
	const char *dot = strrchr(name, '.');
	struct stat st;
	int k, nb;

	nb = (dot && dot != name && strlen(dot) < sizeof ext) ? dot - name : (int)strlen(name);
	if (nb > 200)
		nb = 200;
	memcpy(base, name, nb);
	base[nb] = 0;
	strcpy(ext, (dot && dot != name && strlen(dot) < sizeof ext) ? dot : "");
	for (k = copy ? 1 : 0; k < 1000; k++) {
		if (!k)
			snprintf(out, 256, "%s%s", base, ext);
		else if (copy && k == 1)
			snprintf(out, 256, "%s (copy)%s", base, ext);
		else if (copy)
			snprintf(out, 256, "%s (copy %d)%s", base, k, ext);
		else if (k > 1)
			snprintf(out, 256, "%s %d%s", base, k, ext);
		else
			continue;
		path_join(path, dir, out);
		if (stat(path, &st) < 0)
			return;
	}
}

/* ---------------- copying, moving, deleting ---------------- */

static char copybuf[2048];
static int op_err;		/* why the first thing that failed failed (errno) */

static int fail(void)
{
	if (!op_err)
		op_err = errno ? errno : EIO;
	return -1;
}

static const char *short_path(const char *p);

/* why it failed, to show (b: n bytes); dir: where it was going */
static void why(char *b, int n, int err, const char *dir)
{
	struct statfs sf;
	char fr[24];

	switch (err) {
	case EROFS:
		snprintf(b, n, "%s is in the ROM, which is read-only. "
			 "Use Temp (/tmp) or Var (/var).", short_path(dir));
		break;
	case ENOSPC:
		if (statfs(dir, &sf) == 0) {
			fmt_size(fr, (long)sf.f_bavail * sf.f_bsize);
			snprintf(b, n, "There isn't enough room in %s: only %s is free.",
				 short_path(dir), fr);
		} else
			snprintf(b, n, "There isn't enough room in %s.", short_path(dir));
		break;
	case EACCES:
	case EPERM:
		snprintf(b, n, "Permission denied.");
		break;
	case ENOENT:
		snprintf(b, n, "It isn't there any more.");
		break;
	default:
		snprintf(b, n, "%s.", strerror(err));
	}
}

static int copy_file(const char *src, const char *dst, int mode)
{
	int in, out, n, ok = 1;

	in = open(src, O_RDONLY);
	if (in < 0)
		return fail();
	out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode & 0777);
	if (out < 0) {
		fail();
		close(in);
		return -1;
	}
	while ((n = read(in, copybuf, sizeof copybuf)) > 0) {
		int w = write(out, copybuf, n);
		if (w != n) {
			if (w >= 0)
				errno = ENOSPC;		/* (written short: full) */
			ok = fail() + 1;
			break;
		}
	}
	if (n < 0)
		ok = fail() + 1;
	close(in);
	if (close(out) < 0)
		ok = fail() + 1;
	if (!ok)
		unlink(dst);			/* (a disk full: don't leave half) */
	return ok ? 0 : -1;
}

/* (the paths are on the heap, a level at a time: the stack is small) */
static int copy_tree(const char *src, const char *dst, int depth)
{
	struct stat st;
	DIR *d;
	struct dirent *de;
	char *a;
	int r = 0;

	if (stat(src, &st) < 0 || depth > 24)
		return fail();
	if (!S_ISDIR(st.st_mode))
		return copy_file(src, dst, st.st_mode);
	if (mkdir(dst, (st.st_mode & 0777) | 0700) < 0)
		return fail();
	d = opendir(src);
	a = malloc(2 * PATH_LEN);
	if (!d || !a) {
		fail();
		if (d)
			closedir(d);
		free(a);
		return -1;
	}
	while ((de = readdir(d)) != 0) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		path_join(a, src, de->d_name);
		path_join(a + PATH_LEN, dst, de->d_name);
		if (copy_tree(a, a + PATH_LEN, depth + 1) < 0)
			r = -1;
	}
	closedir(d);
	free(a);
	return r;
}

/* (lstat: a link is deleted, not what it points to) */
static int delete_tree(const char *path, int depth)
{
	struct stat st;
	DIR *d;
	struct dirent *de;
	char *a;
	int r = 0;

	if (lstat(path, &st) < 0)
		return fail();
	if (!S_ISDIR(st.st_mode))
		return unlink(path) < 0 ? fail() : 0;
	if (depth > 24)
		return -1;
	d = opendir(path);
	a = malloc(PATH_LEN);
	if (d && a)
		while ((de = readdir(d)) != 0) {
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
				continue;
			path_join(a, path, de->d_name);
			if (delete_tree(a, depth + 1) < 0)
				r = -1;
		}
	if (d)
		closedir(d);
	free(a);
	if (rmdir(path) < 0)
		r = fail();
	return r;
}

/* the size of everything in path */
static void count_tree(const char *path, long *bytes, int *files, int *dirs, int depth)
{
	struct stat st;
	DIR *d;
	struct dirent *de;
	char *a;

	if (lstat(path, &st) < 0)
		return;
	if (!S_ISDIR(st.st_mode)) {
		*bytes += st.st_size;
		(*files)++;
		return;
	}
	if (depth)
		(*dirs)++;
	if (depth > 24 || !(d = opendir(path)))
		return;
	a = malloc(PATH_LEN);
	if (a)
		while ((de = readdir(d)) != 0) {
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
				continue;
			path_join(a, path, de->d_name);
			count_tree(a, bytes, files, dirs, depth + 1);
		}
	closedir(d);
	free(a);
}


static void refresh_all(void)
{
	FileMgr *g;

	for (g = fms; g; g = g->next)
		fm_refresh(g);
}

static void select_names(FileMgr *f, char **names, int n);

/*
 * Copy or move the files and folders in src (n paths) into folder dir;
 * then everything is shown afresh, and in show (if not 0) what arrived
 * is chosen. Asks before replacing anything.
 */
static void transfer(Win *owner, char **src, int n, const char *dir, int move, FileMgr *show)
{
	static char dst[PATH_LEN], name[256], msg[400], reason[160];
	char **done;
	struct stat ss, ds, dd;
	struct statfs sf;
	int i, r, nd = 0, failed = 0, kept = 0;

	op_err = 0;
	/* somewhere it can't go at all: say so now */
	if (access(dir, W_OK) < 0 || stat(dir, &dd) < 0) {
		why(reason, sizeof reason, errno, dir);
		snprintf(msg, sizeof msg, "Cannot %s anything there.\n\n%s", move ? "move" : "copy", reason);
		msgbox(owner, move ? "Move" : "Copy", msg, MB_OK | MB_EXCLAIM);
		return;
	}
	/* more than there is room for (what is copied: moving within a
	 * file system takes no room) */
	if (statfs(dir, &sf) == 0) {
		long need = 0, have = (long)sf.f_bavail * sf.f_bsize;
		int files = 0, dirs = 0;
		busy(1);
		for (i = 0; i < n; i++)
			if (stat(src[i], &ss) == 0 && (!move || ss.st_dev != dd.st_dev))
				count_tree(src[i], &need, &files, &dirs, 0);
		busy(0);
		if (need > have) {
			char a[24], b[24];
			fmt_size(a, need);
			fmt_size(b, have);
			if (n == 1)
				snprintf(msg, sizeof msg, "\"%.40s\" is %s, but there is only %s free in %s.",
					 base_name(src[0]), a, b, short_path(dir));
			else
				snprintf(msg, sizeof msg, "These %d items are %s, but there is only %s free in %s.",
					 n, a, b, short_path(dir));
			msgbox(owner, move ? "Move" : "Copy", msg, MB_OK | MB_EXCLAIM);
			return;
		}
	}
	done = calloc(n + 1, sizeof *done);
	if (!done)
		return;
	busy(1);
	for (i = 0; i < n; i++) {
		snprintf(name, sizeof name, "%s", base_name(src[i]));
		if (!strcmp(src[i], "/") || stat(src[i], &ss) < 0) {
			fail();
			failed++;
			continue;
		}
		if (S_ISDIR(ss.st_mode) && is_inside(dir, src[i])) {
			busy(0);
			snprintf(msg, sizeof msg, "\"%.60s\" can't go inside itself.", name);
			msgbox(owner, move ? "Move" : "Copy", msg, MB_OK | MB_EXCLAIM);
			busy(1);
			continue;
		}
		path_join(dst, dir, name);
		if (stat(dst, &ds) == 0) {
			if (ds.st_dev == ss.st_dev && ds.st_ino == ss.st_ino) {
				if (move)
					continue;	/* (it's there already) */
				free_name(dir, name, 1, name);
				path_join(dst, dir, name);
			} else {
				busy(0);
				snprintf(msg, sizeof msg, "\"%.60s\" is already there.\n\nReplace it?", name);
				r = msgbox(owner, move ? "Move" : "Copy", msg, MB_YESNOCANCEL | MB_QUESTION);
				busy(1);
				if (r == ID_CANCEL)
					break;
				if (r != ID_YES)
					continue;
				if (delete_tree(dst, 0) < 0) {
					failed++;
					continue;
				}
			}
		}
		if (move) {
			r = rename(src[i], dst);
			if (r < 0 && errno != EXDEV)
				fail();
			if (r < 0 && errno == EXDEV) {
				/* to another file system: copy, then delete */
				r = copy_tree(src[i], dst, 0);
				if (r == 0 && delete_tree(src[i], 0) < 0)
					kept++;
			}
		} else
			r = copy_tree(src[i], dst, 0);
		if (r < 0)
			failed++;
		else
			done[nd++] = dup_str(name);
	}
	busy(0);
	refresh_all();
	if (show)
		select_names(show, done, nd);
	free_list(done, nd);
	if (failed) {
		why(reason, sizeof reason, op_err, dir);
		snprintf(msg, sizeof msg, "%d item%s could not be %s.\n\n%s", failed, failed == 1 ? "" : "s",
			 move ? "moved" : "copied", reason);
		msgbox(owner, move ? "Move" : "Copy", msg, MB_OK | MB_EXCLAIM);
	} else if (kept) {
		parent_dir(dst, src[0]);
		why(reason, sizeof reason, op_err, dst);
		snprintf(msg, sizeof msg, "They were copied, but the originals\ncould not be deleted.\n\n%s", reason);
		msgbox(owner, "Move", msg, MB_OK | MB_EXCLAIM);
	}
}

/* ---------------- the clipboard ---------------- */

static char *cb_cut;		/* the clipboard's text when files were cut */

static int clip_is_cut(void)
{
	int n;
	const char *t = clip_get(&n);

	return cb_cut && t && !strcmp(t, cb_cut);
}

/* the files on the clipboard: its lines that are paths of files */
static char **clip_paths(int *np)
{
	static char p[PATH_LEN];
	struct stat st;
	const char *t, *s, *e;
	char **l;
	int len, n = 0, k;

	*np = 0;
	t = clip_get(&len);
	if (!t || !len)
		return 0;
	for (s = t, k = 1; *s; s++)
		k += (*s == '\n');
	l = malloc(k * sizeof *l);
	if (!l)
		return 0;
	for (s = t; *s; s = *e ? e + 1 : e) {
		e = strchr(s, '\n');
		if (!e)
			e = s + strlen(s);
		if (*s == '/' && e - s < PATH_LEN) {
			memcpy(p, s, e - s);
			p[e - s] = 0;
			while (strlen(p) > 1 && p[strlen(p) - 1] == '/')
				p[strlen(p) - 1] = 0;
			if (stat(p, &st) == 0 && (l[n] = dup_str(p)) != 0)
				n++;
		}
	}
	*np = n;
	return l;
}

/* is path one of the clipboard's lines? */
static int clip_has(const char *t, const char *path)
{
	int n = strlen(path);
	const char *s;

	for (s = t; (s = strstr(s, path)) != 0; s += n)
		if ((s == t || s[-1] == '\n') && (s[n] == '\n' || !s[n]))
			return 1;
	return 0;
}

static void inval_item(FileMgr *f, int i);

/* cut files are drawn dimmed until they are pasted */
static void mark_cut(FileMgr *f)
{
	static char p[PATH_LEN];
	int i, c, n, cut = clip_is_cut();
	const char *t = clip_get(&n);

	for (i = 0; i < f->n; i++) {
		c = 0;
		if (cut) {
			path_join(p, f->dir, f->e[i].name);
			c = clip_has(t, p);
		}
		if (c != f->e[i].cut) {
			f->e[i].cut = c;
			inval_item(f, i);
		}
	}
}

/* ---------------- the view's shape ---------------- */

typedef struct {
	int cw, ch;		/* a cell */
	int per;		/* cells a row (or in the list view, a column) */
	int colmajor;		/* the list view: down, then across */
	int x0, y0;		/* the first cell */
	int len;		/* the view's height (width in the list view) */
	int vw;			/* the view's width */
} Geom;

static void columns(FileMgr *f, int W, int *x);

static void geom(FileMgr *f, Geom *g)
{
	Rect c;
	int avail, x[5], lines;

	win_client(f->view, &c);
	g->colmajor = 0;
	g->x0 = g->y0 = PAD;
	g->len = c.b;
	g->vw = c.r;
	avail = c.r > 2 * PAD ? c.r - 2 * PAD : 1;
	switch (f->mode) {
	case V_ICONS:
		g->per = UDIV16(c.r > 2 * PAD ? c.r - 2 * PAD : 1, ICON_CW);
		if (g->per < 1)
			g->per = 1;
		g->cw = UDIV16(c.r > 2 * PAD ? c.r - 2 * PAD : 1, g->per);
		if (g->cw < ICON_CW)
			g->cw = ICON_CW;
		g->ch = ICON_CH;
		break;
	case V_SMALL:
		/* as wide as the longest name, if the view is; the room left
		 * over is shared out */
		g->cw = f->namew < avail ? f->namew : avail;
		g->ch = ROW_H + 1;
		g->per = UDIV16(avail, g->cw);
		if (g->per < 1)
			g->per = 1;
		g->cw = UDIV16(avail, g->per);
		break;
	case V_LIST:
		g->cw = f->namew < avail ? f->namew : avail;
		g->ch = ROW_H;
		g->per = UDIV16(c.b > 2 * PAD ? c.b - 2 * PAD : 1, g->ch);
		if (g->per < 1)
			g->per = 1;
		lines = UDIV16(f->n + g->per - 1, g->per);
		if (lines > 0 && MUL16(lines, g->cw) < avail)
			g->cw = UDIV16(avail, lines);	/* (few columns: wider) */
		g->colmajor = 1;
		g->len = c.r;
		break;
	default:
		columns(f, c.r, x);
		g->cw = x[4] > c.r ? x[4] : c.r;
		g->ch = ROW_H;
		g->per = 1;
		g->x0 = -f->hscroll;
		g->y0 = 0;
	}
}

/* item i's cell, in the view's client coordinates */
static void cell(FileMgr *f, const Geom *g, int i, Rect *r)
{
	int maj = UDIV16(i, g->per), mn = i - MUL16(maj, g->per), x, y;

	if (g->colmajor) {
		x = MUL16(maj, g->cw) + g->x0 - f->scroll;
		y = MUL16(mn, g->ch) + g->y0;
	} else {
		x = MUL16(mn, g->cw) + g->x0;
		y = MUL16(maj, g->ch) + g->y0 - f->scroll;
	}
	set_rect(r, x, y, x + g->cw, y + g->ch);
}

/* the details view's columns: name, size, date, type, where each starts
 * (from the left of everything, before scrolling across); x[4] = the
 * right of the last. Unless its width was set, the name fills the
 * view's width W. */
static void columns(FileMgr *f, int W, int *x)
{
	int k, nw = f->colw[0];

	if (!nw) {
		nw = W - f->colw[1] - f->colw[2] - f->colw[3];
		if (nw < 96)
			nw = 96;
	}
	x[0] = 0;
	x[1] = nw;
	for (k = 1; k < 4; k++)
		x[k + 1] = x[k] + f->colw[k];
}

/* the part of cell r that is the item: its icon and name */
static void body(FileMgr *f, const Geom *g, int i, const Rect *r, Rect *b)
{
	int w;

	if (f->mode == V_ICONS) {
		set_rect(b, r->l + 3, r->t + 1, r->r - 3, r->b - 1);
		return;
	}
	w = 13 + f->e[i].tw + 3;
	if (f->mode == V_DETAILS) {
		int x[5];
		columns(f, g->vw, x);
		if (w > x[1])
			w = x[1];
	} else if (w > g->cw)
		w = g->cw;
	set_rect(b, r->l, r->t, r->l + w, r->b);
}

/* the item at (x, y) in the view, or -1; on its icon or name only if
 * exact (else anywhere in its cell) */
/* content minus client coordinates */
static int cdx(FileMgr *f, const Geom *g)
{
	return g->colmajor ? f->scroll : f->mode == V_DETAILS ? f->hscroll : 0;
}

static int cdy(FileMgr *f, const Geom *g)
{
	return g->colmajor ? 0 : f->scroll;
}

static int item_at(FileMgr *f, int x, int y, int exact)
{
	Geom g;
	Rect r, b;
	int cx, cy, col, row, i;

	geom(f, &g);
	cx = x - g.x0 + (g.colmajor ? f->scroll : 0);
	cy = y - g.y0 + (g.colmajor ? 0 : f->scroll);
	if (cx < 0 || cy < 0 || x < 0 || y < 0)
		return -1;
	col = UDIV16(cx, g.cw);
	row = UDIV16(cy, g.ch);
	if (g.colmajor) {
		if (row >= g.per)
			return -1;
		i = MUL16(col, g.per) + row;
	} else {
		if (col >= g.per)
			return -1;
		i = MUL16(row, g.per) + col;
	}
	if (i >= f->n)
		return -1;
	if (exact) {
		cell(f, &g, i, &r);
		body(f, &g, i, &r, &b);
		if (!in_rect(&b, x, y))
			return -1;
	}
	return i;
}

static void inval_item(FileMgr *f, int i)
{
	Geom g;
	Rect r;

	if (i < 0 || i >= f->n)
		return;
	geom(f, &g);
	cell(f, &g, i, &r);
	invalidate_client(f->view, r.l, r.t, r.r, r.b);
}

static void inval_status(FileMgr *f)
{
	Rect c;

	win_client(f->w, &c);
	invalidate_client(f->w, 0, c.b - ST_H, c.r, c.b);
}

/* the length of everything (down, or across in the list view) */
static int content_len(FileMgr *f, const Geom *g)
{
	int lines = UDIV16(f->n + g->per - 1, g->per);

	return MUL16(lines, g->colmajor ? g->cw : g->ch) + 2 * g->y0;
}

/* details: a scroll bar across only when the columns are wider than
 * the view */
static void details_hbar(FileMgr *f)
{
	Rect c;
	int x[5], want;

	if (f->mode != V_DETAILS)
		return;
	win_client(f->view, &c);
	columns(f, c.r, x);
	want = x[4] > c.r;
	if (!(f->view->style & S_HSCROLL) != !want) {
		f->view->style ^= S_HSCROLL;
		invalidate(f->view);
	}
}

static void update_scroll(FileMgr *f)
{
	Geom g;
	int max;

	if (f->mode == V_DETAILS) {
		Rect c;
		int x[5];
		win_client(f->view, &c);
		columns(f, c.r, x);
		max = x[4] - c.r;
		if (f->hscroll > max)
			f->hscroll = max;
		if (f->hscroll < 0)
			f->hscroll = 0;
		if (f->view->style & S_HSCROLL)
			set_scroll(f->view, 0, f->hscroll, max, c.r);
	} else
		f->hscroll = 0;
	geom(f, &g);
	max = content_len(f, &g) - g.len;
	if (max < 0)
		max = 0;
	if (f->scroll > max)
		f->scroll = max;
	if (f->scroll < 0)
		f->scroll = 0;
	set_scroll(f->view, !g.colmajor, f->scroll, max, g.len);
}

static void scroll_to(FileMgr *f, int pos)
{
	Geom g;
	int old = f->scroll, d;

	f->scroll = pos;
	update_scroll(f);
	d = f->scroll - old;
	if (!d)
		return;
	geom(f, &g);
	if (f->banding || d >= g.len || d <= -g.len)
		invalidate(f->view);		/* (the box's lines would move too) */
	else if (g.colmajor)
		scroll_client(f->view, -d, 0);
	else
		scroll_client(f->view, 0, -d);
}

/* details: scroll across to pos */
static void details_scroll(FileMgr *f, int pos)
{
	int old = f->hscroll;

	f->hscroll = pos;
	update_scroll(f);
	if (f->hscroll != old) {
		invalidate(f->view);
		invalidate(f->hdr);
	}
}

static void show_item(FileMgr *f, int i)
{
	Geom g;
	Rect r;
	int a, b;

	if (i < 0 || i >= f->n)
		return;
	geom(f, &g);
	cell(f, &g, i, &r);
	a = g.colmajor ? r.l : r.t;
	b = g.colmajor ? r.r : r.b;
	if (a < 0)
		scroll_to(f, f->scroll + a - (i < g.per ? g.y0 : 0));
	else if (b > g.len)
		scroll_to(f, f->scroll + b - g.len + (MUL16(UDIV16(i, g.per) + 1, g.per) >= f->n ? g.y0 : 0));
}

/* ---------------- choosing ---------------- */

static void sel_set(FileMgr *f, int i, int on)
{
	if ((f->e[i].sel & 1) != on) {
		f->e[i].sel = (f->e[i].sel & ~1) | on;
		inval_item(f, i);
	}
}

static void sel_none(FileMgr *f)
{
	int i;

	for (i = 0; i < f->n; i++)
		sel_set(f, i, 0);
	inval_status(f);
}

static void sel_only(FileMgr *f, int k)
{
	int i;

	for (i = 0; i < f->n; i++)
		sel_set(f, i, i == k);
	inval_status(f);
}

/* from a to b chosen; the rest too if keep, else not */
static void sel_range(FileMgr *f, int a, int b, int keep)
{
	int i;

	if (a < 0)
		a = b;
	if (a > b) {
		i = a;
		a = b;
		b = i;
	}
	for (i = 0; i < f->n; i++)
		if (i >= a && i <= b)
			sel_set(f, i, 1);
		else if (!keep)
			sel_set(f, i, 0);
	inval_status(f);
}

static int sel_count(FileMgr *f, long *bytes)
{
	int i, n = 0;

	if (bytes)
		*bytes = 0;
	for (i = 0; i < f->n; i++)
		if (f->e[i].sel & 1) {
			n++;
			if (bytes && f->e[i].kind != FK_DIR)
				*bytes += f->e[i].size;
		}
	return n;
}

static void set_cur(FileMgr *f, int i)
{
	int old = f->cur;

	f->cur = i;
	if (old != i) {
		inval_item(f, old);
		inval_item(f, i);
	}
	show_item(f, i);
}

/* the chosen items' paths (malloc'd) */
static char **sel_paths(FileMgr *f, int *np)
{
	static char p[PATH_LEN];
	char **l;
	int i, n = sel_count(f, 0);

	*np = 0;
	l = malloc((n + 1) * sizeof *l);
	if (!l)
		return 0;
	for (i = 0; i < f->n; i++)
		if (f->e[i].sel & 1) {
			path_join(p, f->dir, f->e[i].name);
			if ((l[*np] = dup_str(p)) != 0)
				(*np)++;
		}
	return l;
}

static void select_names(FileMgr *f, char **names, int n)
{
	int i, k, first = -1;

	if (!n)
		return;
	for (i = 0; i < f->n; i++) {
		for (k = 0; k < n; k++)
			if (!strcmp(f->e[i].name, names[k]))
				break;
		sel_set(f, i, k < n);
		if (k < n && first < 0)
			first = i;
	}
	if (first >= 0) {
		f->anchor = first;
		set_cur(f, first);
	}
	inval_status(f);
}

/* ---------------- reading the folder ---------------- */

static FileMgr *sorting;

static int cmp_entries(const void *pa, const void *pb)
{
	const Entry *a = pa, *b = pb;
	int r = 0;

	if (sorting->dirs_first && (a->kind == FK_DIR) != (b->kind == FK_DIR))
		return a->kind == FK_DIR ? -1 : 1;
	switch (sorting->sort) {
	case SORT_SIZE:
		if (a->kind != FK_DIR || b->kind != FK_DIR)
			r = a->size < b->size ? -1 : a->size > b->size;
		break;
	case SORT_TIME:
		r = a->mtime < b->mtime ? -1 : a->mtime > b->mtime;
		break;
	case SORT_TYPE:
		r = ci_cmp(type_name(a), type_name(b));
		if (!r) {
			const char *x = strrchr(a->name, '.'), *y = strrchr(b->name, '.');
			r = ci_cmp(x ? x : "", y ? y : "");
		}
		break;
	}
	if (!r)
		r = ci_cmp(a->name, b->name);
	if (!r)
		r = strcmp(a->name, b->name);
	return sorting->rev ? -r : r;
}

static void fm_sort(FileMgr *f)
{
	sorting = f;
	qsort(f->e, f->n, sizeof *f->e, cmp_entries);
}

static void set_title(FileMgr *f)
{
	char t[40];

	snprintf(t, sizeof t, "%.22s - File Manager", strcmp(f->dir, "/") ? base_name(f->dir) : "/");
	win_set_text(f->w, t);
}

static void free_entries(FileMgr *f)
{
	int i;

	for (i = 0; i < f->n; i++)
		free(f->e[i].name);
	f->n = 0;
}

static void fm_load(FileMgr *f)
{
	static char path[PATH_LEN];	/* (static: the stack is small) */
	struct statfs sf;
	struct stat st;
	struct dirent *de;
	DIR *d;
	Entry *e;
	int w, maxw = 0;

	busy(1);
	free_entries(f);
	f->files = f->dirs = 0;
	f->bytes = 0;
	f->hover = f->drop = -1;
	d = opendir(f->dir);
	if (d) {
		while ((de = readdir(d)) != 0) {
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
				continue;
			if (de->d_name[0] == '.' && !f->hidden)
				continue;
			path_join(path, f->dir, de->d_name);
			if (stat(path, &st) < 0 && lstat(path, &st) < 0)
				continue;
			if (f->n == f->cap) {
				int cap = f->cap ? f->cap * 2 : 32;
				Entry *ne = realloc(f->e, cap * sizeof *ne);
				if (!ne)
					break;
				f->e = ne;
				f->cap = cap;
			}
			e = &f->e[f->n];
			if (!(e->name = dup_str(de->d_name)))
				break;
			e->size = st.st_size;
			e->mtime = st.st_mtime;
			e->mode = st.st_mode;
			e->kind = file_kind(e->name, st.st_mode);
			e->sel = e->cut = 0;
			e->tw = w = text_w(e->name, F_UI);
			if (w > maxw)
				maxw = w;
			if (e->kind == FK_DIR)
				f->dirs++;
			else {
				f->files++;
				f->bytes += st.st_size;
			}
			f->n++;
		}
		closedir(d);
	}
	fm_sort(f);
	f->namew = maxw + 18;		/* (geom() keeps it within the view) */
	if (f->namew < 56)
		f->namew = 56;
	f->rdonly = access(f->dir, W_OK) < 0;
	f->freeb = -1;
	if (!f->rdonly && statfs(f->dir, &sf) == 0)
		f->freeb = (long)sf.f_bavail * sf.f_bsize;
	if (f->cur >= f->n)
		f->cur = f->n - 1;
	if (f->anchor >= f->n)
		f->anchor = f->cur;
	mark_cut(f);
	update_scroll(f);
	invalidate(f->view);
	if (f->hdr)
		invalidate(f->hdr);
	invalidate(f->crumbs);
	invalidate(f->places);
	inval_status(f);
	set_title(f);
	busy(0);
}

/* read it again, keeping what was chosen */
static void fm_refresh(FileMgr *f)
{
	char **names, *cur = 0;
	int n, i, k;

	names = malloc((f->n + 1) * sizeof *names);
	n = 0;
	if (names)
		for (i = 0; i < f->n; i++)
			if ((f->e[i].sel & 1) && (names[n] = dup_str(f->e[i].name)) != 0)
				n++;
	if (f->cur >= 0 && f->cur < f->n)
		cur = dup_str(f->e[f->cur].name);
	fm_load(f);
	for (i = 0; i < f->n; i++) {
		for (k = 0; k < n; k++)
			if (!strcmp(f->e[i].name, names[k]))
				f->e[i].sel = 1;
		if (cur && !strcmp(f->e[i].name, cur))
			f->cur = i;
	}
	if (names)
		free_list(names, n);
	free(cur);
}

/* ---------------- going places ---------------- */

static void update_toolbar(FileMgr *f)
{
	int i, off[3];

	off[0] = f->hpos <= 0;
	off[1] = f->hpos >= f->hn - 1;
	off[2] = !strcmp(f->dir, "/");
	for (i = 0; i < 3; i++)
		if (!(f->tb[i]->style & S_DISABLED) != !off[i]) {
			f->tb[i]->style ^= S_DISABLED;
			invalidate(f->tb[i]);
		}
	for (i = 0; i < 3; i++) {
		int on = (i == 0 && (f->mode == V_ICONS || f->mode == V_SMALL)) ||
			 (i == 1 && f->mode == V_LIST) || (i == 2 && f->mode == V_DETAILS);
		if (f->tb[3 + i]->vpos != on) {
			f->tb[3 + i]->vpos = on;
			invalidate(f->tb[3 + i]);
		}
	}
}

/* show folder path (relative to the one shown, or from /); choose the
 * item called select; hist: remember it for Back */
static int fm_go(FileMgr *f, const char *path, const char *select, int hist)
{
	static char p[PATH_LEN], msg[PATH_LEN + 40];
	struct stat st;
	char *sel = select ? dup_str(select) : 0;
	int i;

	norm_path(p, f->dir, path);
	if (stat(p, &st) < 0 || !S_ISDIR(st.st_mode)) {
		snprintf(msg, sizeof msg, "Cannot find the folder\n%.60s", p);
		msgbox(f->w, "File Manager", msg, MB_OK | MB_EXCLAIM);
		free(sel);
		return 0;
	}
	if (hist) {
		while (f->hn > f->hpos + 1)
			free(f->hist[--f->hn]);
		if (f->hn == HIST) {
			free(f->hist[0]);
			memmove(f->hist, f->hist + 1, (HIST - 1) * sizeof f->hist[0]);
			f->hn--;
		}
		f->hist[f->hn++] = dup_str(p);
		f->hpos = f->hn - 1;
	}
	strcpy(f->dir, p);
	f->scroll = f->hscroll = 0;
	f->cur = f->anchor = 0;
	f->nfind = 0;
	fm_load(f);
	if (sel) {
		for (i = 0; i < f->n; i++)
			if (!strcmp(f->e[i].name, sel)) {
				f->e[i].sel = 1;
				f->anchor = i;
				set_cur(f, i);
			}
		free(sel);
	}
	if (f->n == 0)
		f->cur = -1;
	update_toolbar(f);
	return 1;
}

static void fm_up(FileMgr *f)
{
	static char p[PATH_LEN];

	if (!strcmp(f->dir, "/"))
		return;
	parent_dir(p, f->dir);
	fm_go(f, p, base_name(f->dir), 1);
}

static void fm_history(FileMgr *f, int d)
{
	static char from[PATH_LEN];
	int to = f->hpos + d;

	if (to < 0 || to >= f->hn)
		return;
	strcpy(from, f->dir);
	f->hpos = to;
	/* going back up: the folder come from is chosen */
	if (!fm_go(f, f->hist[to], 0, 0))
		return;
	{
		int n = strlen(f->dir);
		if (!strncmp(from, f->dir, n) && (from[n] == '/' || !strcmp(f->dir, "/"))) {
			const char *s = from + (strcmp(f->dir, "/") ? n + 1 : 1);
			char name[256];
			int k = strcspn(s, "/");
			if (k < (int)sizeof name) {
				memcpy(name, s, k);
				name[k] = 0;
				for (n = 0; n < f->n; n++)
					if (!strcmp(f->e[n].name, name)) {
						sel_only(f, n);
						f->anchor = n;
						set_cur(f, n);
					}
			}
		}
	}
}

static void set_mode(FileMgr *f, int mode);

/* open item i: a folder here, files by their kind */
static void open_item(FileMgr *f, int i, int new_window)
{
	static char p[PATH_LEN];

	if (i < 0 || i >= f->n)
		return;
	path_join(p, f->dir, f->e[i].name);
	if (f->e[i].kind == FK_DIR) {
		if (new_window)
			app_filemgr(p);
		else
			fm_go(f, p, 0, 1);
		return;
	}
	busy(1);
	repaint_now();
	hw_flush();
	open_file(p);
	busy(0);
}

static void open_selection(FileMgr *f, int new_window)
{
	int i, n = sel_count(f, 0), k = 0;

	if (n == 1) {
		for (i = 0; i < f->n; i++)
			if (f->e[i].sel & 1) {
				open_item(f, i, new_window);	/* (may show another folder) */
				return;
			}
	}
	/* several: folders in windows of their own, at most 8 things */
	for (i = 0; i < f->n && k < 8; i++)
		if (f->e[i].sel & 1) {
			open_item(f, i, 1);
			k++;
		}
}

/* ---------------- painting the view ---------------- */

/* how many characters of s fit in w pixels, breaking after a space,
 * - or _, or else before a . in the second half */
static int wrap_at(const char *s, int w)
{
	int i, x = 0, j;

	for (i = 0; s[i]; i++) {
		x += char_w(s[i], F_UI);
		if (x > w)
			break;
	}
	if (!s[i] || i < 2)
		return i;
	for (j = i; j > 1; j--)
		if (s[j - 1] == ' ' || s[j - 1] == '-' || s[j - 1] == '_')
			return j;
	for (j = i; j > i / 2; j--)
		if (s[j] == '.')
			return j;
	return i;
}

static void paint_item(FileMgr *f, const Geom *g, int i, const Rect *r, int focus)
{
	static char b[32];
	Entry *e = &f->e[i];
	Rect bd;
	int sel = (e->sel & 1) || i == f->drop, colr, selc = focus ? C_SELECT : C_LINE;

	colr = e->cut ? C_GRAY : e->name[0] == '.' ? C_SILVER : C_WHITE;
	body(f, g, i, r, &bd);
	if (f->mode == V_ICONS) {
		int k, w2, cw = r->r - r->l;
		const char *s = e->name;
		if (sel)
			round_fill(bd.l, bd.t, bd.r, bd.b, i == f->drop ? C_SELECT : selc);
		else if (i == f->hover)
			round_fill(bd.l, bd.t, bd.r, bd.b, C_BG);
		if (i == f->drop || (i == f->cur && f->kbd && focus))
			round_frame(bd.l, bd.t, bd.r, bd.b, C_ACCENT);
		draw_icon(r->l + (cw - 16) / 2, r->t + 3, big_icons[e->kind], 16);
		/* the name, on two lines */
		k = wrap_at(s, cw - 4);
		w2 = textn_w(s, k, F_UI);
		textn(r->l + (cw - w2) / 2, r->t + 21, s, k, colr, F_UI);
		s += k;
		if (*s) {
			w2 = text_w(s, F_UI);
			if (w2 <= cw - 4)
				text(r->l + (cw - w2) / 2, r->t + 30, s, colr, F_UI);
			else
				text_fit(r->l + 2, r->t + 30, s, cw - 4, colr, F_UI);
		}
		return;
	}
	if (sel)
		fill(bd.l, bd.t, f->mode == V_DETAILS ? r->r : bd.r, bd.b, i == f->drop ? C_SELECT : selc);
	else if (i == f->hover)
		fill(bd.l, bd.t, f->mode == V_DETAILS ? r->r : bd.r, bd.b, C_BG);
	if (i == f->drop || (i == f->cur && f->kbd && focus))
		frame(bd.l, bd.t, f->mode == V_DETAILS ? r->r : bd.r, bd.b, C_ACCENT);
	draw_icon(r->l + 2, r->t + 1, small_icons[e->kind], 8);
	if (f->mode != V_DETAILS) {
		text_fit(r->l + 13, r->t + 1, e->name, bd.r - bd.l - 14, colr, F_UI);
		return;
	}
	{
		int x[5], c2 = sel ? C_WHITE : C_SILVER, L = r->l, tw;
		columns(f, g->vw, x);
		text_fit(L + 13, r->t + 1, e->name, x[1] - 16, colr, F_UI);
		if (e->kind != FK_DIR) {
			fmt_size(b, e->size);
			tw = text_w(b, F_UI);
			if (tw <= x[2] - x[1] - 6)
				text(L + x[2] - 4 - tw, r->t + 1, b, c2, F_UI);
			else
				text_fit(L + x[1] + 4, r->t + 1, b, x[2] - x[1] - 6, c2, F_UI);
		}
		fmt_time(b, e->mtime, 0);
		text_fit(L + x[2] + 4, r->t + 1, b, x[3] - x[2] - 6, c2, F_UI);
		text_fit(L + x[3] + 4, r->t + 1, type_name(e), x[4] - x[3] - 6, c2, F_UI);
	}
}

static void paint_view(FileMgr *f)
{
	Geom g;
	Rect c, d, r;
	int i, i0, i1, a0, a1, focus = win_focus() == f->view;

	win_client(f->view, &c);
	/* the part to draw, in client coordinates */
	set_rect(&d, clip.l - org_x, clip.t - org_y, clip.r - org_x, clip.b - org_y);
	if (!rect_and(&d, &c))
		return;
	fill(d.l, d.t, d.r, d.b, C_BLACK);
	if (!f->n) {
		static const char s[] = "This folder is empty.";
		text((c.r - text_w(s, F_UI)) / 2, c.b / 2 - 4, s, C_GRAY, F_UI);
		return;
	}
	geom(f, &g);
	/* the rows (columns in the list view) that show in d */
	if (g.colmajor) {
		a0 = d.l + f->scroll - g.x0;
		a1 = d.r - 1 + f->scroll - g.x0;
		a0 = a0 < 0 ? 0 : UDIV16(a0, g.cw);
		a1 = a1 < 0 ? 0 : UDIV16(a1, g.cw);
	} else {
		a0 = d.t + f->scroll - g.y0;
		a1 = d.b - 1 + f->scroll - g.y0;
		a0 = a0 < 0 ? 0 : UDIV16(a0, g.ch);
		a1 = a1 < 0 ? 0 : UDIV16(a1, g.ch);
	}
	i0 = MUL16(a0, g.per);
	i1 = MUL16(a1 + 1, g.per);
	if (i1 > f->n)
		i1 = f->n;
	for (i = i0; i < i1; i++) {
		cell(f, &g, i, &r);
		if (r.r > d.l && r.l < d.r && r.b > d.t && r.t < d.b)
			paint_item(f, &g, i, &r, focus);
	}
	if (f->banding) {
		int dx = cdx(f, &g), dy = cdy(f, &g);
		frame(f->band.l - dx, f->band.t - dy, f->band.r - dx, f->band.b - dy, C_ACCENT);
	}
}

/* ---------------- the box dragged round files ---------------- */

static void inval_frame(Win *w, const Rect *r)
{
	invalidate_client(w, r->l, r->t, r->r, r->t + 1);
	invalidate_client(w, r->l, r->b - 1, r->r, r->b);
	invalidate_client(w, r->l, r->t, r->l + 1, r->b);
	invalidate_client(w, r->r - 1, r->t, r->r, r->b);
}

static void band_update(FileMgr *f)
{
	Geom g;
	Rect old = f->band, r, b, bc;
	int i, in, dx, dy, cx, cy;

	geom(f, &g);
	dx = cdx(f, &g);
	dy = cdy(f, &g);
	cx = f->mx + dx;
	cy = f->my + dy;
	set_rect(&f->band, f->px < cx ? f->px : cx, f->py < cy ? f->py : cy,
		 (f->px > cx ? f->px : cx) + 1, (f->py > cy ? f->py : cy) + 1);
	if (old.l == f->band.l && old.t == f->band.t && old.r == f->band.r && old.b == f->band.b)
		return;
	set_rect(&r, old.l - dx, old.t - dy, old.r - dx, old.b - dy);
	inval_frame(f->view, &r);
	set_rect(&bc, f->band.l - dx, f->band.t - dy, f->band.r - dx, f->band.b - dy);
	inval_frame(f->view, &bc);
	for (i = 0; i < f->n; i++) {
		cell(f, &g, i, &r);
		body(f, &g, i, &r, &b);
		in = b.l < bc.r && b.r > bc.l && b.t < bc.b && b.b > bc.t;
		if (f->band_mods & K_CTRL)
			in ^= (f->e[i].sel >> 1) & 1;
		else if (f->band_mods & K_SHIFT)
			in |= (f->e[i].sel >> 1) & 1;
		sel_set(f, i, in);
	}
	inval_status(f);
}

static void band_end(FileMgr *f)
{
	Geom g;
	Rect r;
	int dx, dy;

	geom(f, &g);
	dx = cdx(f, &g);
	dy = cdy(f, &g);
	set_rect(&r, f->band.l - dx, f->band.t - dy, f->band.r - dx, f->band.b - dy);
	f->banding = 0;
	inval_frame(f->view, &r);
}

/* ---------------- dragging files ---------------- */

static FileMgr *drop_fm;		/* showing where they would go */
static int drop_places;			/* (in its places panel) */

static void inval_place(FileMgr *f, int i);

static void drop_show(FileMgr *g, int places, int i)
{
	if (drop_fm && (drop_fm != g || drop_places != places ||
			(places ? drop_fm->pdrop : drop_fm->drop) != i)) {
		if (drop_places) {
			inval_place(drop_fm, drop_fm->pdrop);
			drop_fm->pdrop = -1;
		} else {
			inval_item(drop_fm, drop_fm->drop);
			drop_fm->drop = -1;
		}
	}
	drop_fm = g;
	drop_places = places;
	if (!g)
		return;
	if (places) {
		if (g->pdrop != i) {
			g->pdrop = i;
			inval_place(g, i);
		}
	} else if (g->drop != i) {
		g->drop = i;
		inval_item(g, i);
	}
}

static int place_at(FileMgr *f, int y);

/* where the files dragged from f would go if dropped at screen (sx, sy):
 * 1 and the folder in dir if they can */
static int drag_target(FileMgr *f, int sx, int sy, char *dir)
{
	static char p[PATH_LEN];
	Win *t = win_at(sx, sy);
	FileMgr *g;
	Rect cs;
	int i, k;

	for (g = fms; g; g = g->next)
		if (t && (t == g->view || t == g->places))
			break;
	if (!g) {
		drop_show(0, 0, -1);
		return 0;
	}
	win_client_screen(t, &cs);
	if (t == g->view) {
		i = item_at(g, sx - cs.l, sy - cs.t, 1);
		if (i >= 0 && g->e[i].kind == FK_DIR && !(g == f && (g->e[i].sel & 1))) {
			path_join(dir, g->dir, g->e[i].name);
			drop_show(g, 0, i);
		} else {
			strcpy(dir, g->dir);
			drop_show(g, 0, -1);
		}
	} else {
		i = place_at(g, sy - cs.t);
		if (i < 0) {
			drop_show(0, 0, -1);
			return 0;
		}
		strcpy(dir, place[i].path);
		drop_show(g, 1, i);
	}
	if (!strcmp(dir, f->dir))
		return 0;			/* (where they are) */
	/* not into one of them */
	for (k = 0; k < f->n; k++)
		if ((f->e[k].sel & 1) && f->e[k].kind == FK_DIR) {
			int n;
			path_join(p, f->dir, f->e[k].name);
			n = strlen(p);
			if (!strncmp(dir, p, n) && (dir[n] == 0 || dir[n] == '/'))
				return 0;
		}
	return 1;
}

static void drag_track(FileMgr *f)
{
	static char dir[PATH_LEN];
	Rect cs;

	win_client_screen(f->view, &cs);
	if (drag_target(f, cs.l + f->mx, cs.t + f->my, dir))
		set_pointer((mouse_mods & K_CTRL) ? PTR_DRAG_COPY : PTR_DRAG_MOVE);
	else
		set_pointer(PTR_NO_DROP);
}

static void drag_drop(FileMgr *f)
{
	static char dir[PATH_LEN];
	FileMgr *g;
	Rect cs;
	char **l;
	int ok, n, move, mods = mouse_mods;

	win_client_screen(f->view, &cs);
	ok = drag_target(f, cs.l + f->mx, cs.t + f->my, dir);
	g = drop_places ? 0 : drop_fm;
	if (g && g->drop >= 0)
		g = 0;			/* (into a folder in it: nothing new shows) */
	set_pointer(PTR_ARROW);
	if (!ok) {
		drop_show(0, 0, -1);
		return;
	}
	if (mods & K_CTRL)
		move = 0;
	else if (mods & K_SHIFT)
		move = 1;
	else {
		int id;
		repaint_now();
		id = popup_menu(f->w, &drop_menu, cs.l + f->mx, cs.t + f->my);
		if (id != CM_DROPMOVE && id != CM_DROPCOPY) {
			drop_show(0, 0, -1);
			return;
		}
		move = id == CM_DROPMOVE;
	}
	drop_show(0, 0, -1);
	l = sel_paths(f, &n);
	if (l) {
		transfer(f->w, l, n, dir, move, g);
		free_list(l, n);
	}
}

/* ---------------- the view: mouse and keyboard ---------------- */

static void view_key_move(FileMgr *f, int to, int k)
{
	if (!f->n)
		return;
	if (to < 0)
		to = 0;
	if (to >= f->n)
		to = f->n - 1;
	f->kbd = 1;
	if (k & K_SHIFT)
		sel_range(f, f->anchor, to, (k & K_CTRL) != 0);
	else if (!(k & K_CTRL)) {
		sel_only(f, to);
		f->anchor = to;
	}
	if (f->cur == to)
		inval_item(f, to);
	set_cur(f, to);
}

/* typing: the next item whose name starts with what was typed */
static int find_typed(FileMgr *f, int ch)
{
	unsigned long now = hw_frames();
	int i, k, start;

	if (now - f->find_time > 60)
		f->nfind = 0;
	f->find_time = now;
	if (f->nfind == 1 && lower(f->find[0]) == lower(ch))
		start = f->cur + 1;	/* the same letter again: the next one */
	else {
		if (f->nfind < (int)sizeof f->find - 1)
			f->find[f->nfind++] = ch;
		start = f->nfind == 1 ? f->cur + 1 : f->cur;
	}
	f->find[f->nfind] = 0;
	if (start < 0)
		start = 0;
	for (k = 0; k < f->n; k++) {
		i = start + k;
		if (i >= f->n)
			i -= f->n;
		if (ci_prefix(f->e[i].name, f->find))
			return i;
	}
	return -1;
}

static int view_proc(Win *w, int msg, int a, int b)
{
	FileMgr *f = w->data;
	Geom g;
	int i, to, k, mods;

	switch (msg) {
	case M_PAINT:
		paint_view(f);
		return 1;
	case M_SIZE:
		details_hbar(f);
		update_scroll(f);
		invalidate(w);
		if (f->hdr)
			invalidate(f->hdr);
		return 1;
	case M_FOCUS:
		if (f->addr && win_shown(f->addr) && a) {
			win_show(f->addr, 0);
			win_show(f->crumbs, 1);
		}
		for (i = 0; i < f->n; i++)
			if ((f->e[i].sel & 1) || i == f->cur)
				inval_item(f, i);
		return 1;
	case M_HSCROLL:
		if (f->mode == V_DETAILS) {
			Rect c;
			win_client(w, &c);
			to = f->hscroll;
			switch (a) {
			case SB_LINEUP: to -= 16; break;
			case SB_LINEDOWN: to += 16; break;
			case SB_PAGEUP: to -= c.r - 16; break;
			case SB_PAGEDOWN: to += c.r - 16; break;
			case SB_THUMB: to = b; break;
			case SB_TOP: to = 0; break;
			case SB_BOTTOM: to = 30000; break;
			default: return 1;
			}
			details_scroll(f, to);
			return 1;
		}
		/* fall through */
	case M_VSCROLL:
		geom(f, &g);
		k = g.colmajor ? g.cw : g.ch;
		switch (a) {
		case SB_LINEUP: to = f->scroll - k; break;
		case SB_LINEDOWN: to = f->scroll + k; break;
		case SB_PAGEUP: to = f->scroll - (g.len - k > k ? g.len - k : k); break;
		case SB_PAGEDOWN: to = f->scroll + (g.len - k > k ? g.len - k : k); break;
		case SB_THUMB: to = b; break;
		case SB_TOP: to = 0; break;
		case SB_BOTTOM: to = 30000; break;
		default: return 1;
		}
		scroll_to(f, to);
		return 1;
	case M_CURSOR:
		i = item_at(f, a, b, 1);
		if (i != f->hover) {
			inval_item(f, f->hover);
			f->hover = i;
			inval_item(f, i);
		}
		return PTR_ARROW;
	case M_HOVER:
		if (!a && f->hover >= 0) {
			inval_item(f, f->hover);
			f->hover = -1;
		}
		return 1;
	case M_LDOWN:
		mods = mouse_mods;
		f->kbd = 0;
		f->mx = a;
		f->my = b;
		geom(f, &g);
		f->px = a + cdx(f, &g);
		f->py = b + cdy(f, &g);
		f->dragging = f->banding = 0;
		i = f->press = item_at(f, a, b, 1);
		if (i >= 0) {
			f->pressed_sel = f->e[i].sel & 1;
			if (mods & K_CTRL) {
				sel_set(f, i, !f->pressed_sel);
				f->anchor = i;
				inval_status(f);
			} else if (mods & K_SHIFT)
				sel_range(f, f->anchor, i, 0);
			else {
				if (!f->pressed_sel)
					sel_only(f, i);
				f->anchor = i;
			}
			set_cur(f, i);
		} else {
			if (!(mods & (K_CTRL | K_SHIFT)))
				sel_none(f);
			for (k = 0; k < f->n; k++)
				f->e[k].sel = (f->e[k].sel & 1) * 3;
			f->banding = 1;
			f->band_mods = mods;
			set_rect(&f->band, f->px, f->py, f->px + 1, f->py + 1);
		}
		set_timer(w, 3);
		return 1;
	case M_LDBL:
		f->press = -1;
		f->banding = 0;
		i = item_at(f, a, b, 1);
		if (i >= 0) {
			sel_only(f, i);
			f->anchor = i;
			set_cur(f, i);
			repaint_now();
			open_item(f, i, 0);
		}
		return 1;
	case M_MOVE:
		f->mx = a;
		f->my = b;
		if (f->press >= 0 && !f->dragging) {
			geom(f, &g);
			k = abs(a + cdx(f, &g) - f->px) + abs(b + cdy(f, &g) - f->py);
			if (k > 4 && (f->e[f->press].sel & 1))
				f->dragging = 1;
		}
		if (f->dragging)
			drag_track(f);
		else if (f->banding)
			band_update(f);
		return 1;
	case M_LUP:
		set_timer(w, 0);
		f->mx = a;
		f->my = b;
		if (f->dragging)
			drag_drop(f);
		else if (f->banding) {
			band_update(f);		/* (where it was let go) */
			band_end(f);
		}
		else if (f->press >= 0 && f->pressed_sel && !(mouse_mods & (K_CTRL | K_SHIFT)))
			sel_only(f, f->press);
		f->press = -1;
		f->dragging = f->banding = 0;
		set_pointer(PTR_ARROW);
		return 1;
	case M_TIMER:
		/* dragging past the edge: scroll */
		if (!f->dragging && !f->banding)
			return 1;
		{
			Rect c;
			int pos, cross, lim, d = 0;
			geom(f, &g);
			win_client(w, &c);
			pos = g.colmajor ? f->mx : f->my;
			cross = g.colmajor ? f->my : f->mx;
			lim = g.colmajor ? c.b : c.r;
			if (f->banding) {
				if (pos < 0)
					d = pos / 2 - 4;
				else if (pos >= g.len)
					d = (pos - g.len) / 2 + 4;
			} else if (cross >= 0 && cross < lim) {
				if (pos >= 0 && pos < 8)
					d = -6;
				else if (pos >= g.len - 8 && pos < g.len)
					d = 6;
			}
			if (d) {
				scroll_to(f, f->scroll + d);
				if (f->banding)
					band_update(f);
				else
					drag_track(f);
			}
		}
		return 1;
	case M_RDOWN:
		f->kbd = 0;
		i = item_at(f, a, b, 1);
		if (i >= 0) {
			if (!(f->e[i].sel & 1)) {
				sel_only(f, i);
				f->anchor = i;
			}
			set_cur(f, i);
		} else
			sel_none(f);
		{
			Rect cs;
			int id;
			repaint_now();
			send(f->w, M_INITMENU, 0, 0);
			win_client_screen(w, &cs);
			id = popup_menu(f->w, i >= 0 ? &item_menu : &bg_menu, cs.l + a, cs.t + b);
			if (id)
				send(f->w, M_COMMAND, id, 0);
		}
		return 1;
	case M_KEY:
		if (!f->n && a != K_ESC)
			return 0;
		geom(f, &g);
		k = a & (K_SHIFT | K_CTRL);
		to = -2;
		switch (a & ~(K_SHIFT | K_CTRL)) {
		case K_UP:
			to = f->cur - ((g.colmajor || f->mode == V_DETAILS) ? 1 : g.per);
			break;
		case K_DOWN:
			to = f->cur + ((g.colmajor || f->mode == V_DETAILS) ? 1 : g.per);
			if (f->cur < 0)
				to = 0;
			break;
		case K_LEFT:
			if (f->mode == V_DETAILS) {
				details_scroll(f, f->hscroll - 16);
				return 1;
			}
			to = f->cur - (g.colmajor ? g.per : 1);
			break;
		case K_RIGHT:
			if (f->mode == V_DETAILS) {
				details_scroll(f, f->hscroll + 16);
				return 1;
			}
			to = f->cur + (g.colmajor ? g.per : 1);
			if (f->cur < 0)
				to = 0;
			break;
		case K_PGUP:
		case K_PGDN:
			i = UDIV16(g.len, g.colmajor ? g.cw : g.ch);
			if (i < 1)
				i = 1;
			i = MUL16(i, g.per);
			to = f->cur + ((a & ~(K_SHIFT | K_CTRL)) == K_PGUP ? -i : i);
			break;
		case K_HOME:
			to = 0;
			break;
		case K_END:
			to = f->n - 1;
			break;
		}
		if (to != -2) {
			view_key_move(f, to, k);
			return 1;
		}
		if (a == (K_CTRL | ' ') || a == 0) {	/* (Ctrl+Space is 0) */
			if (f->cur >= 0) {
				f->kbd = 1;
				sel_set(f, f->cur, !(f->e[f->cur].sel & 1));
				f->anchor = f->cur;
				inval_status(f);
			}
			return 1;
		}
		if (a == K_ESC) {
			sel_none(f);
			return 1;
		}
		if (a > ' ' && a < 127 && a != '/') {
			i = find_typed(f, a);
			if (i >= 0)
				view_key_move(f, i, 0);
			return 1;
		}
		if (a == ' ' && f->nfind && hw_frames() - f->find_time < 60) {
			i = find_typed(f, a);
			if (i >= 0)
				view_key_move(f, i, 0);
			return 1;
		}
		return 0;
	}
	return def_proc(w, msg, a, b);
}

/* ---------------- the details view's headings ---------------- */

/* column k as wide as what is in it */
static void fit_column(FileMgr *f, int k)
{
	char b[32];
	const char *t;
	int i, w = text_w(col_names[k], F_UI) + 16, tw;

	for (i = 0; i < f->n; i++) {
		Entry *e = &f->e[i];
		switch (k) {
		case 0:
			tw = 13 + e->tw + 6;
			break;
		case 1:
			if (e->kind == FK_DIR)
				continue;
			fmt_size(b, e->size);
			tw = text_w(b, F_UI) + 10;
			break;
		case 2:
			fmt_time(b, e->mtime, 0);
			tw = text_w(b, F_UI) + 10;
			break;
		default:
			t = type_name(e);
			tw = text_w(t, F_UI) + 10;
		}
		if (tw > w)
			w = tw;
	}
	if (w > 400)
		w = 400;
	f->colw[k] = def_colw[k] = w;
}

/* the line between column k and the next under x (header coordinates),
 * or -1 */
static int col_edge(FileMgr *f, const int *x, int a)
{
	int k;

	for (k = 3; k >= 0; k--)
		if (a >= x[k + 1] - f->hscroll - 3 && a <= x[k + 1] - f->hscroll + 2)
			return k;
	return -1;
}

static void columns_changed(FileMgr *f)
{
	details_hbar(f);
	update_scroll(f);
	invalidate(f->hdr);
	invalidate(f->view);
}

/* the details view's headings: click one to sort by it (again: the
 * other way); drag the line at a heading's right to make it wider or
 * narrower, double click the line to fit what is in the column */
static int hdr_proc(Win *w, int msg, int a, int b)
{
	FileMgr *f = w->data;
	Rect c, vc;
	int x[5], k, cx, nw;

	if (!f->view || (msg != M_PAINT && msg != M_LDOWN && msg != M_LDBL && msg != M_MOVE &&
			 msg != M_LUP && msg != M_CURSOR))
		return def_proc(w, msg, a, b);
	win_client(w, &c);
	win_client(f->view, &vc);
	columns(f, vc.r, x);
	switch (msg) {
	case M_PAINT:
		fill(0, 0, c.r, c.b, C_BG);
		hline(0, c.r, c.b - 1, C_LINE);
		for (k = 0; k < 4; k++) {
			int l = x[k] - f->hscroll, r = x[k + 1] - f->hscroll, tw;
			if (r <= 0 || l >= c.r)
				continue;
			vline(r - 1, 1, c.b - 2, f->resizing == k ? C_ACCENT : C_LINE);
			tw = text_w(col_names[k], F_UI);
			if (k == 1 && tw <= r - l - 8) {
				text(r - 5 - tw, 1, col_names[k], f->sort == k ? C_WHITE : C_SILVER, F_UI);
				cx = r - 5 - tw - 6;
			} else {
				text_fit(l + (k ? 4 : 13), 1, col_names[k], r - l - (k ? 8 : 16),
					 f->sort == k ? C_WHITE : C_SILVER, F_UI);
				cx = l + (k ? 4 : 13) + tw + 6;
				if (cx > r - 5)
					cx = -1;
			}
			if (f->sort == k && cx >= 0)
				chevron(cx, 5, !f->rev, C_ACCENT);
		}
		return 1;
	case M_CURSOR:
		return col_edge(f, x, a) >= 0 ? PTR_SIZE_WE : PTR_ARROW;
	case M_LDOWN:
		k = col_edge(f, x, a);
		if (k >= 0) {
			f->resizing = k;
			f->rs_x0 = a;
			f->rs_w0 = x[k + 1] - x[k];
			set_pointer(PTR_SIZE_WE);
			invalidate(w);
			return 1;
		}
		for (k = 0; k < 4; k++)
			if (a + f->hscroll >= x[k] && a + f->hscroll < x[k + 1])
				send(f->w, M_COMMAND, k == f->sort ? CM_S_DESC : CM_S_NAME + k, 0);
		return 1;
	case M_LDBL:
		k = col_edge(f, x, a);
		if (k >= 0) {
			fit_column(f, k);
			columns_changed(f);
		} else
			for (k = 0; k < 4; k++)
				if (a + f->hscroll >= x[k] && a + f->hscroll < x[k + 1])
					send(f->w, M_COMMAND, k == f->sort ? CM_S_DESC : CM_S_NAME + k, 0);
		return 1;
	case M_MOVE:
		k = f->resizing;
		if (k < 0)
			return 1;
		nw = f->rs_w0 + a - f->rs_x0;
		if (nw < (k ? 24 : 40))
			nw = k ? 24 : 40;
		if (nw > 400)
			nw = 400;
		if (nw != x[k + 1] - x[k]) {
			f->colw[k] = def_colw[k] = nw;
			columns_changed(f);
		}
		return 1;
	case M_LUP:
		if (f->resizing >= 0) {
			f->resizing = -1;
			invalidate(w);
			set_pointer(PTR_ARROW);
		}
		return 1;
	}
	return def_proc(w, msg, a, b);
}

/* ---------------- places ---------------- */

#define PLACE_Y	12
#define PLACE_H	11

static int place_at(FileMgr *f, int y)
{
	int i;

	(void)f;
	if (y < PLACE_Y)
		return -1;
	i = UDIV16(y - PLACE_Y, PLACE_H);
	return i < (int)NPLACES ? i : -1;
}

static void inval_place(FileMgr *f, int i)
{
	Rect c;

	if (i < 0)
		return;
	win_client(f->places, &c);
	invalidate_client(f->places, 0, PLACE_Y + i * PLACE_H, c.r, PLACE_Y + (i + 1) * PLACE_H);
}

static void fm_layout(FileMgr *f);

/* the line between the places and the files: x (in the window's
 * client, the same across as the places') near it? */
static int on_pl_edge(FileMgr *f, int x)
{
	return f->show_places && x >= PL_W - 3 && x <= PL_W + 1;
}

/* dragging the line: M_LDOWN, M_MOVE, M_LUP at x */
static int pl_size(FileMgr *f, int msg, int x)
{
	Rect c;
	int nw;

	switch (msg) {
	case M_LDOWN:
		if (!on_pl_edge(f, x))
			return 0;
		f->pl_sizing = 1;
		set_pointer(PTR_SIZE_WE);
		return 1;
	case M_MOVE:
		if (!f->pl_sizing)
			return 0;
		win_client(f->w, &c);
		nw = x;
		if (nw > c.r - 60)
			nw = c.r - 60;
		if (nw < PL_MIN)
			nw = PL_MIN;
		if (nw != f->plw) {
			f->plw = pl_w = nw;
			fm_layout(f);
		}
		return 1;
	case M_LUP:
		if (!f->pl_sizing)
			return 0;
		f->pl_sizing = 0;
		set_pointer(PTR_ARROW);
		return 1;
	}
	return 0;
}

static int places_proc(Win *w, int msg, int a, int b)
{
	FileMgr *f = w->data;
	Rect c;
	int i, y;

	switch (msg) {
	case M_PAINT:
		win_client(w, &c);
		fill(0, 0, c.r, c.b, C_BG);
		text(4, 2, "Places", C_SILVER, F_UI);
		for (i = 0; i < (int)NPLACES; i++) {
			y = PLACE_Y + i * PLACE_H;
			if (!strcmp(f->dir, place[i].path) || i == f->pdrop)
				round_fill(1, y, c.r - 1, y + PLACE_H, C_SELECT);
			else if (i == f->phover)
				round_fill(1, y, c.r - 1, y + PLACE_H, C_LINE);
			if (i == f->pdrop)
				round_frame(1, y, c.r - 1, y + PLACE_H, C_ACCENT);
			draw_icon(4, y + 1, small_folder, 8);
			text_fit(15, y + 2, place[i].name, c.r - 17, C_WHITE, F_UI);
		}
		return 1;
	case M_CURSOR:
		i = on_pl_edge(f, a) ? -1 : place_at(f, b);
		if (i != f->phover) {
			inval_place(f, f->phover);
			f->phover = i;
			inval_place(f, i);
		}
		return on_pl_edge(f, a) ? PTR_SIZE_WE : PTR_ARROW;
	case M_MOVE:
	case M_LUP:
		pl_size(f, msg, a);
		return 1;
	case M_HOVER:
		if (!a && f->phover >= 0) {
			inval_place(f, f->phover);
			f->phover = -1;
		}
		return 1;
	case M_LDOWN:
	case M_LDBL:
		if (pl_size(f, M_LDOWN, a))
			return 1;
		i = place_at(f, b);
		if (i >= 0 && strcmp(f->dir, place[i].path))
			fm_go(f, place[i].path, 0, 1);
		return 1;
	case M_RDOWN:
		i = place_at(f, b);
		if (i >= 0) {
			static MenuItem items[] = {
				{ "&Open", 1, 0 },
				{ "Open in New &Window", 2, 0 },
			};
			static Menu m = { 0, items, COUNT(items) };
			Rect cs;
			win_client_screen(w, &cs);
			switch (popup_menu(f->w, &m, cs.l + a, cs.t + b)) {
			case 1: fm_go(f, place[i].path, 0, 1); break;
			case 2: app_filemgr(place[i].path); break;
			}
		}
		return 1;
	}
	return def_proc(w, msg, a, b);
}

/* ---------------- the path as buttons ---------------- */

#define SEP_W	9		/* the > between them */

/* where each part of the path shows; parts that don't fit are left off
 * the start, and "..." shown instead */
static void crumbs_layout(FileMgr *f, int W)
{
	static int wd[NSEG];
	const char *d = f->dir;
	int n = 0, i, x, total;

	/* the parts: /, then each folder's name */
	f->seg_end[n] = 1;
	wd[n++] = text_w("/", F_UI) + 6;
	for (i = 1; d[i] && n < NSEG; ) {
		int s = i;
		while (d[i] && d[i] != '/')
			i++;
		f->seg_end[n] = i;
		wd[n++] = textn_w(d + s, i - s, F_UI) + 6;
		if (d[i])
			i++;
	}
	if (!strcmp(d, "/"))
		n = 1;
	f->nseg = n;
	total = 0;
	for (i = 0; i < n; i++)
		total += wd[i] + (i ? SEP_W : 0);
	f->seg_first = 0;
	while (f->seg_first < n - 1 && total + (f->seg_first ? 14 : 0) > W - 6) {
		total -= wd[f->seg_first] + SEP_W;
		f->seg_first++;
	}
	x = 3 + (f->seg_first ? 14 : 0);
	for (i = f->seg_first; i < n; i++) {
		if (i > f->seg_first)
			x += SEP_W;
		f->seg_l[i] = x;
		f->seg_r[i] = x + wd[i];
		x += wd[i];
	}
}

static int crumbs_proc(Win *w, int msg, int a, int b)
{
	FileMgr *f = w->data;
	Rect c;
	int i;

	win_client(w, &c);
	switch (msg) {
	case M_PAINT:
		crumbs_layout(f, c.r);
		round_fill(0, 0, c.r, c.b, C_BLACK);
		round_frame(0, 0, c.r, c.b, w->hover ? C_ACCENT : C_GRAY);
		if (f->seg_first)
			text(4, 3, "...", C_SILVER, F_UI);
		for (i = f->seg_first; i < f->nseg; i++) {
			/* (after the root's end comes the name; after the others', a /) */
			int s = i > 1 ? f->seg_end[i - 1] + 1 : 1, last = i == f->nseg - 1;
			if (i > f->seg_first)
				text(f->seg_l[i] - SEP_W + 2, 3, ">", C_GRAY, F_UI);
			if (i == 0)
				text(f->seg_l[i] + 3, 3, "/", last ? C_WHITE : C_SILVER, F_UI);
			else
				textn(f->seg_l[i] + 3, 3, f->dir + s, f->seg_end[i] - s,
				      last ? C_WHITE : C_SILVER, F_UI);
		}
		return 1;
	case M_LDOWN:
	case M_LDBL:
		crumbs_layout(f, c.r);
		for (i = f->seg_first; i < f->nseg; i++)
			if (a >= f->seg_l[i] && a < f->seg_r[i]) {
				static char p[PATH_LEN], name[256];
				int n = f->seg_end[i], s, e;
				if (i == f->nseg - 1)
					break;		/* (the folder shown: edit it) */
				s = i ? f->seg_end[i] + 1 : 1;
				e = f->seg_end[i + 1];
				memcpy(p, f->dir, n);
				p[n] = 0;
				/* the folder below it on the way here is chosen */
				if (e - s > 0 && e - s < (int)sizeof name) {
					memcpy(name, f->dir + s, e - s);
					name[e - s] = 0;
				} else
					name[0] = 0;
				fm_go(f, p, name[0] ? name : 0, 1);
				return 1;
			}
		send(f->w, M_COMMAND, CM_LOCATION, 0);
		return 1;
	case M_HOVER:
		invalidate(w);
		return 1;
	}
	return def_proc(w, msg, a, b);
}

/* ---------------- toolbar buttons ---------------- */

/* vpos: on (a view chosen), hpos: held down */
static int tb_proc(Win *w, int msg, int a, int b)
{
	Rect c;
	int W, H, col, x, y;

	win_client(w, &c);
	W = c.r;
	H = c.b;
	switch (msg) {
	case M_PAINT:
		col = (w->style & S_DISABLED) ? C_GRAY : C_WHITE;
		if (w->hpos || w->vpos)
			round_fill(0, 0, W, H, C_SELECT);
		else if (w->hover && !(w->style & S_DISABLED))
			round_fill(0, 0, W, H, C_LINE);
		if (w->hover && !(w->style & S_DISABLED))
			round_frame(0, 0, W, H, C_ACCENT);
		x = W / 2;
		y = H / 2;
		switch (w->id) {
		case TB_BACK:
		case TB_FWD:
			{
				int s = w->id == TB_BACK ? 1 : -1;
				line(x + 2 * s, y - 4, x - 2 * s, y, col);
				line(x - 2 * s, y, x + 2 * s, y + 4, col);
				line(x + 2 * s + s, y - 4, x - 2 * s + s, y, col);
				line(x - 2 * s + s, y, x + 2 * s + s, y + 4, col);
			}
			break;
		case TB_UP:
			line(x - 4, y + 2, x, y - 2, col);
			line(x, y - 2, x + 4, y + 2, col);
			line(x - 4, y + 3, x, y - 1, col);
			line(x, y - 1, x + 4, y + 3, col);
			break;
		case TB_ICONS:
			fill(x - 5, y - 5, x - 1, y - 1, col);
			fill(x + 1, y - 5, x + 5, y - 1, col);
			fill(x - 5, y + 1, x - 1, y + 5, col);
			fill(x + 1, y + 1, x + 5, y + 5, col);
			break;
		case TB_LIST:
			for (y = H / 2 - 4; y <= H / 2 + 4; y += 4) {
				fill(x - 5, y - 1, x - 3, y + 1, col);
				hline(x - 2, x + 6, y, col);
			}
			break;
		case TB_DETAILS:
			hline(x - 5, x + 6, y - 4, col);
			hline(x - 5, x + 6, y - 3, col);
			hline(x - 5, x + 6, y, col);
			hline(x - 5, x + 6, y + 3, col);
			vline(x + 1, y - 2, y + 5, col);
			break;
		}
		return 1;
	case M_LDOWN:
	case M_LDBL:
		w->hpos = 1;
		invalidate(w);
		return 1;
	case M_MOVE:
		if (w->hpos != in_rect(&c, a, b)) {
			w->hpos = !w->hpos;
			invalidate(w);
		}
		return 1;
	case M_LUP:
		if (w->hpos) {
			w->hpos = 0;
			invalidate(w);
			send(w->parent, M_COMMAND, w->id, 0);
		}
		return 1;
	case M_HOVER:
		invalidate(w);
		return 1;
	}
	return def_proc(w, msg, a, b);
}

/* ---------------- the window ---------------- */

static void fm_layout(FileMgr *f)
{
	Rect c;
	int x, y, vw, vh, xr;

	win_client(f->w, &c);
	/* the toolbar: back, forward, up, the path, the views */
	for (x = 0; x < 3; x++)
		win_move(f->tb[x], 2 + x * (TBB + 1), 1, TBB, TBB - 1);
	xr = c.r - 2 - 3 * (TBB + 1);
	for (x = 0; x < 3; x++)
		win_move(f->tb[3 + x], xr + 2 + x * (TBB + 1), 1, TBB, TBB - 1);
	x = 2 + 3 * (TBB + 1) + 2;
	win_move(f->crumbs, x, 1, xr - x > 20 ? xr - x : 20, TBB - 1);
	win_move(f->addr, x, 1, xr - x > 20 ? xr - x : 20, TBB - 1);
	/* places, the headings and the files */
	x = f->show_places ? PL_W + 1 : 0;
	y = TB_H;
	vw = c.r - x;
	vh = c.b - TB_H - ST_H;
	win_show(f->places, f->show_places);
	win_move(f->places, 0, TB_H, PL_W, vh > 0 ? vh : 1);
	win_show(f->hdr, f->mode == V_DETAILS);
	if (f->mode == V_DETAILS) {
		win_move(f->hdr, x, y, vw, HDR_H);
		y += HDR_H;
		vh -= HDR_H;
	}
	win_move(f->view, x, y, vw > 8 ? vw : 8, vh > 8 ? vh : 8);
	details_hbar(f);
	update_scroll(f);
	invalidate(f->w);
}

static void set_mode(FileMgr *f, int mode)
{
	int keep = f->cur;

	f->mode = def_mode = mode;
	f->view->style &= ~(S_VSCROLL | S_HSCROLL);
	f->view->style |= mode == V_LIST ? S_HSCROLL : S_VSCROLL;
	f->scroll = f->hscroll = 0;
	f->view->vpos = f->view->hpos = 0;
	fm_layout(f);
	invalidate(f->view);
	update_toolbar(f);
	show_item(f, keep);
}

static void fm_paint(FileMgr *f)
{
	char buf[80], fr[24];
	Rect c;
	long sb;
	int ns, x;

	win_client(f->w, &c);
	fill(0, 0, c.r, TB_H, C_BG);
	hline(0, c.r, TB_H - 1, C_LINE);
	if (f->show_places)
		vline(PL_W, TB_H, c.b - ST_H, C_LINE);
	/* the status bar */
	fill(0, c.b - ST_H, c.r, c.b, C_BG);
	hline(0, c.r, c.b - ST_H, C_LINE);
	ns = sel_count(f, &sb);
	if (ns) {
		fmt_size(fr, sb);
		sprintf(buf, sb ? "%d selected (%s)" : "%d selected", ns, fr);
	} else {
		fmt_size(fr, f->bytes);
		sprintf(buf, f->files ? "%d folder%s, %d file%s (%s)" : "%d folder%s, %d file%s",
			f->dirs, f->dirs == 1 ? "" : "s", f->files, f->files == 1 ? "" : "s", fr);
	}
	if (f->rdonly)
		strcpy(fr, "Read-only");
	else if (f->freeb >= 0) {
		fmt_size(fr, f->freeb);
		strcat(fr, " free");
	} else
		fr[0] = 0;
	x = c.r - 3 - text_w(fr, F_UI);
	text_fit(3, c.b - ST_H + 2, buf, x - 8, C_SILVER, F_UI);
	text(x, c.b - ST_H + 2, fr, C_SILVER, F_UI);
}

static void set_flags(MenuItem *m, int n, int id, int flags, int on)
{
	int i;

	for (i = 0; i < n; i++)
		if (m[i].id == id)
			m[i].flags = on ? (m[i].flags | flags) : (m[i].flags & ~flags);
}

static void flag(int id, int flags, int on)
{
	set_flags(file_items, COUNT(file_items), id, flags, on);
	set_flags(edit_items, COUNT(edit_items), id, flags, on);
	set_flags(view_items, COUNT(view_items), id, flags, on);
	set_flags(go_items, COUNT(go_items), id, flags, on);
	set_flags(item_items, COUNT(item_items), id, flags, on);
	set_flags(bg_items, COUNT(bg_items), id, flags, on);
}

static void menu_flags(FileMgr *f)
{
	int ns = sel_count(f, 0), np, i, cur_dir, cur_file;
	char **l = clip_paths(&np);

	free_list(l, np);
	cur_dir = f->cur >= 0 && (f->e[f->cur].sel & 1) && f->e[f->cur].kind == FK_DIR;
	cur_file = f->cur >= 0 && (f->e[f->cur].sel & 1) && f->e[f->cur].kind != FK_DIR;
	flag(CM_OPEN, MF_GRAY, !ns);
	flag(CM_OPENWIN, MF_GRAY, !cur_dir);
	flag(CM_OPENTEXT, MF_GRAY, !cur_file);
	flag(CM_CUT, MF_GRAY, !ns || f->rdonly);
	flag(CM_COPY, MF_GRAY, !ns);
	flag(CM_PASTE, MF_GRAY, !np || f->rdonly);
	flag(CM_PASTEINTO, MF_GRAY, !np || !cur_dir || ns != 1);
	flag(CM_DUP, MF_GRAY, !ns || f->rdonly);
	flag(CM_RENAME, MF_GRAY, ns != 1 || f->rdonly);
	flag(CM_DELETE, MF_GRAY, !ns || f->rdonly);
	flag(CM_NEWFOLDER, MF_GRAY, f->rdonly);
	flag(CM_NEWFILE, MF_GRAY, f->rdonly);
	flag(CM_SELALL, MF_GRAY, !f->n);
	flag(CM_INVERT, MF_GRAY, !f->n);
	flag(CM_BACK, MF_GRAY, f->hpos <= 0);
	flag(CM_FWD, MF_GRAY, f->hpos >= f->hn - 1);
	flag(CM_UP, MF_GRAY, !strcmp(f->dir, "/"));
	for (i = 0; i < 4; i++) {
		flag(CM_V_ICONS + i, MF_CHECK, f->mode == i);
		flag(CM_S_NAME + i, MF_CHECK, f->sort == i);
	}
	flag(CM_S_DESC, MF_CHECK, f->rev);
	flag(CM_S_DIRS, MF_CHECK, f->dirs_first);
	flag(CM_HIDDEN, MF_CHECK, f->hidden);
	flag(CM_PLACES, MF_CHECK, f->show_places);
	for (i = 0; i < (int)NPLACES; i++)
		flag(CM_GO + i, MF_CHECK, !strcmp(f->dir, place[i].path));
}

static void copy_selection(FileMgr *f, int cut)
{
	char **l, *t;
	int n, i, len = 0;

	l = sel_paths(f, &n);
	if (!l)
		return;
	if (!n) {
		free(l);
		return;
	}
	for (i = 0; i < n; i++)
		len += strlen(l[i]) + 1;
	t = malloc(len + 1);
	if (t) {
		t[0] = 0;
		for (i = 0; i < n; i++) {
			strcat(t, l[i]);
			if (i < n - 1)
				strcat(t, "\n");
		}
		clip_set(t, strlen(t));
		free(cb_cut);
		cb_cut = cut ? t : 0;
		if (!cut)
			free(t);
	}
	free_list(l, n);
	{
		FileMgr *g;
		for (g = fms; g; g = g->next)
			mark_cut(g);
	}
}

static void paste(FileMgr *f, const char *dir)
{
	char **l;
	int n, cut = clip_is_cut();

	l = clip_paths(&n);
	if (!n) {
		free(l);
		beep();
		return;
	}
	transfer(f->w, l, n, dir, cut, strcmp(dir, f->dir) ? 0 : f);
	free_list(l, n);
	if (cut) {
		/* moved: they're not on the clipboard any more */
		clip_set("", 0);
		free(cb_cut);
		cb_cut = 0;
	}
}

/* the end of a long path: ".../fmtest/pics" (in: 40 bytes) */
static const char *short_path(const char *p)
{
	static char b[40];
	int n = strlen(p);

	if (n <= 32)
		return p;
	snprintf(b, sizeof b, "...%s", p + n - 29);
	return b;
}

static void properties(FileMgr *f)
{
	static char msg[600], p[PATH_LEN], in[PATH_LEN], a[40], t[40];
	struct stat st;
	long bytes = 0;
	int files = 0, dirs = 0, ns = sel_count(f, 0), i;

	busy(1);
	if (ns > 1) {
		for (i = 0; i < f->n; i++)
			if (f->e[i].sel & 1) {
				path_join(p, f->dir, f->e[i].name);
				count_tree(p, &bytes, &files, &dirs, 1);
			}
		fmt_size(a, bytes);
		sprintf(msg, "%d items selected\n\nContents: %d file%s, %d folder%s\nSize: %s (%ld bytes)",
			ns, files, files == 1 ? "" : "s", dirs, dirs == 1 ? "" : "s", a, bytes);
		busy(0);
		msgbox(f->w, "Properties", msg, MB_OK | MB_INFO);
		return;
	}
	if (ns == 1 && f->cur >= 0 && (f->e[f->cur].sel & 1))
		path_join(p, f->dir, f->e[f->cur].name);
	else if (ns == 1) {
		for (i = 0; i < f->n; i++)
			if (f->e[i].sel & 1)
				path_join(p, f->dir, f->e[i].name);
	} else
		strcpy(p, f->dir);
	if (stat(p, &st) < 0) {
		busy(0);
		return;
	}
	{
		char perm[10];
		static const char rwx[] = "rwxrwxrwx";
		Entry e;
		for (i = 0; i < 9; i++)
			perm[i] = (st.st_mode & (0400 >> i)) ? rwx[i] : '-';
		perm[9] = 0;
		e.name = (char *)base_name(p);
		e.kind = file_kind(e.name, st.st_mode);
		fmt_time(t, st.st_mtime, 1);
		if (S_ISDIR(st.st_mode)) {
			count_tree(p, &bytes, &files, &dirs, 0);
			fmt_size(a, bytes);
			parent_dir(in, p);
			sprintf(msg, "Name: %.40s\nType: Folder\nIn: %s\n\nContents: %d file%s, %d folder%s\n"
				"Size: %s\nModified: %s\nPermissions: %s",
				strcmp(p, "/") ? e.name : "/", short_path(in), files, files == 1 ? "" : "s",
				dirs, dirs == 1 ? "" : "s", a, t[0] ? t : "-", perm);
		} else {
			fmt_size(a, st.st_size);
			parent_dir(in, p);
			sprintf(msg, "Name: %.40s\nType: %s\nIn: %s\n\nSize: %s (%ld bytes)\n"
				"Modified: %s\nPermissions: %s",
				e.name, type_name(&e), short_path(in), a, (long)st.st_size, t[0] ? t : "-", perm);
		}
	}
	busy(0);
	msgbox(f->w, "Properties", msg, MB_OK | MB_INFO);
}

static void delete_selection(FileMgr *f)
{
	static char msg[400], p[PATH_LEN];
	int i, ns = sel_count(f, 0), failed = 0;

	if (!ns)
		return;
	if (ns == 1) {
		for (i = 0; i < f->n; i++)
			if (f->e[i].sel & 1)
				snprintf(msg, sizeof msg, "Delete \"%.60s\"?\n\nIt can't be brought back.",
					 f->e[i].name);
	} else
		sprintf(msg, "Delete these %d items?\n\nThey can't be brought back.", ns);
	if (msgbox(f->w, "Delete", msg, MB_YESNO | MB_QUESTION) != ID_YES)
		return;
	busy(1);
	op_err = 0;
	for (i = 0; i < f->n; i++)
		if (f->e[i].sel & 1) {
			path_join(p, f->dir, f->e[i].name);
			if (delete_tree(p, 0) < 0)
				failed++;
		}
	busy(0);
	refresh_all();
	if (failed) {
		static char reason[160];
		why(reason, sizeof reason, op_err, f->dir);
		snprintf(msg, sizeof msg, "%d item%s could not be deleted.\n\n%s", failed,
			 failed == 1 ? "" : "s", reason);
		msgbox(f->w, "Delete", msg, MB_OK | MB_EXCLAIM);
	}
}

static void rename_item(FileMgr *f)
{
	static char name[256], from[PATH_LEN], to[PATH_LEN];
	struct stat st;
	char *names[1];
	int i, k = -1;

	for (i = 0; i < f->n; i++)
		if (f->e[i].sel & 1)
			k = (k == -1) ? i : -2;
	if (k < 0)
		return;
	snprintf(name, sizeof name, "%s", f->e[k].name);
	if (!input_box(f->w, "Rename", "New name:", name, 255) || !name[0] ||
	    !strcmp(name, f->e[k].name))
		return;
	if (strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) {
		msgbox(f->w, "Rename", "A name can't have / in it.", MB_OK | MB_EXCLAIM);
		return;
	}
	path_join(from, f->dir, f->e[k].name);
	path_join(to, f->dir, name);
	if (stat(to, &st) == 0) {
		msgbox(f->w, "Rename", "There is already something with that name.", MB_OK | MB_EXCLAIM);
		return;
	}
	if (rename(from, to) < 0) {
		static char msg[200];
		why(from, 160, errno, f->dir);
		snprintf(msg, sizeof msg, "Cannot rename it.\n\n%s", from);
		msgbox(f->w, "Rename", msg, MB_OK | MB_EXCLAIM);
		return;
	}
	refresh_all();
	names[0] = name;
	select_names(f, names, 1);
}

static void new_item(FileMgr *f, int folder)
{
	static char name[256], p[PATH_LEN];
	char *names[1];
	int fd;

	free_name(f->dir, folder ? "New Folder" : "New File.txt", 0, name);
	if (!input_box(f->w, folder ? "New Folder" : "New Text File", "Name:", name, 255) || !name[0])
		return;
	if (strchr(name, '/')) {
		msgbox(f->w, "File Manager", "A name can't have / in it.", MB_OK | MB_EXCLAIM);
		return;
	}
	path_join(p, f->dir, name);
	if (folder)
		fd = mkdir(p, 0755);
	else {
		fd = open(p, O_WRONLY | O_CREAT | O_EXCL, 0644);
		if (fd >= 0)
			close(fd);
	}
	if (fd < 0) {
		static char msg[200];
		if (errno == EEXIST)
			strcpy(msg, "There is already something with that name.");
		else {
			strcpy(msg, "Cannot make it.\n\n");
			why(msg + strlen(msg), 160, errno, f->dir);
		}
		msgbox(f->w, "File Manager", msg, MB_OK | MB_EXCLAIM);
		return;
	}
	refresh_all();
	names[0] = name;
	select_names(f, names, 1);
}

static void location_edit(FileMgr *f)
{
	edit_set(f->addr, f->dir);
	win_show(f->crumbs, 0);
	win_show(f->addr, 1);
	win_set_focus(f->addr);
}

static void location_done(FileMgr *f, int go)
{
	static char p[PATH_LEN];
	struct stat st;

	if (go) {
		snprintf(p, sizeof p, "%s", edit_text(f->addr));
		norm_path(p, f->dir, p);
		if (stat(p, &st) == 0 && !S_ISDIR(st.st_mode)) {
			/* a file: open it */
			win_set_focus(f->view);
			open_file(p);
			return;
		}
		if (!fm_go(f, p, 0, 1))
			return;
	}
	win_set_focus(f->view);		/* (and the path's buttons come back) */
}

static void sort_by(FileMgr *f, int sort, int rev)
{
	f->sort = def_sort = sort;
	f->rev = def_rev = rev;
	fm_refresh(f);
	if (f->hdr)
		invalidate(f->hdr);
	show_item(f, f->cur);
}

static int fm_command(FileMgr *f, int id)
{
	Win *w = f->w;
	char buf[220];
	int i;

	switch (id) {
	case CM_NEWWIN: app_filemgr(f->dir); break;
	case CM_NEWFOLDER: if (!f->rdonly) new_item(f, 1); else beep(); break;
	case CM_NEWFILE: if (!f->rdonly) new_item(f, 0); else beep(); break;
	case CM_OPEN: open_selection(f, 0); break;
	case CM_OPENWIN: open_selection(f, 1); break;
	case CM_OPENTEXT:
		if (f->cur >= 0 && f->e[f->cur].kind != FK_DIR) {
			static char p[PATH_LEN];
			path_join(p, f->dir, f->e[f->cur].name);
			app_notepad(p);
		}
		break;
	case CM_RENAME: rename_item(f); break;
	case CM_DELETE: delete_selection(f); break;
	case CM_PROPS: properties(f); break;
	case CM_RUN:
		buf[0] = 0;
		if (input_box(w, "Run Command", "Command line:", buf, 200) && buf[0] &&
		    run_program(buf) < 0)
			msgbox(w, "Run Command", "Cannot run the program.", MB_OK | MB_STOP);
		break;
	case CM_CLOSE: send(w, M_CLOSE, 0, 0); break;
	case CM_CUT: if (!f->rdonly) copy_selection(f, 1); else beep(); break;
	case CM_COPY: copy_selection(f, 0); break;
	case CM_PASTE: if (!f->rdonly) paste(f, f->dir); else beep(); break;
	case CM_PASTEINTO:
		if (f->cur >= 0 && f->e[f->cur].kind == FK_DIR) {
			static char p[PATH_LEN];
			path_join(p, f->dir, f->e[f->cur].name);
			paste(f, p);
		}
		break;
	case CM_DUP:
		{
			char **l;
			int n;
			if (f->rdonly) {
				beep();
				break;
			}
			l = sel_paths(f, &n);
			if (l) {
				transfer(w, l, n, f->dir, 0, f);
				free_list(l, n);
			}
		}
		break;
	case CM_SELALL:
		for (i = 0; i < f->n; i++)
			sel_set(f, i, 1);
		inval_status(f);
		break;
	case CM_INVERT:
		for (i = 0; i < f->n; i++)
			sel_set(f, i, !(f->e[i].sel & 1));
		inval_status(f);
		break;
	case CM_COPYLOC:
		{
			static char p[PATH_LEN];
			if (sel_count(f, 0) && f->cur >= 0 && (f->e[f->cur].sel & 1))
				path_join(p, f->dir, f->e[f->cur].name);
			else
				strcpy(p, f->dir);
			clip_set(p, strlen(p));
			free(cb_cut);
			cb_cut = 0;
		}
		break;
	case CM_V_ICONS: case CM_V_SMALL: case CM_V_LIST: case CM_V_DETAILS:
		set_mode(f, id - CM_V_ICONS);
		break;
	case CM_S_NAME: case CM_S_SIZE: case CM_S_TIME: case CM_S_TYPE:
		sort_by(f, id - CM_S_NAME, 0);
		break;
	case CM_S_DESC: sort_by(f, f->sort, !f->rev); break;
	case CM_S_DIRS:
		f->dirs_first = def_dirs_first = !f->dirs_first;
		sort_by(f, f->sort, f->rev);
		break;
	case CM_HIDDEN:
		f->hidden = def_hidden = !f->hidden;
		fm_refresh(f);
		break;
	case CM_PLACES:
		f->show_places = def_places = !f->show_places;
		fm_layout(f);
		break;
	case CM_REFRESH: fm_refresh(f); break;
	case CM_BACK: fm_history(f, -1); break;
	case CM_FWD: fm_history(f, 1); break;
	case CM_UP: fm_up(f); break;
	case CM_LOCATION: location_edit(f); break;
	case CM_ABOUT:
		msgbox(w, "About File Manager", "File Manager\n\n"
		       "Ctrl+click: choose more files\n"
		       "Shift+click: choose a run of them\n"
		       "Drag round files to choose them,\n"
		       "drag them to a folder or another\n"
		       "File Manager to move or copy them.\n"
		       "Right click for more.", MB_OK | MB_INFO);
		break;
	case TB_BACK: fm_history(f, -1); break;
	case TB_FWD: fm_history(f, 1); break;
	case TB_UP: fm_up(f); break;
	case TB_ICONS: set_mode(f, f->mode == V_ICONS ? V_SMALL : V_ICONS); break;
	case TB_LIST: set_mode(f, V_LIST); break;
	case TB_DETAILS: set_mode(f, V_DETAILS); break;
	default:
		if (id >= CM_GO && id < CM_GO + (int)NPLACES) {
			fm_go(f, place[id - CM_GO].path, 0, 1);
			break;
		}
		return 0;
	}
	return 1;
}

static const struct { int key, cmd; } fm_keys[] = {
	{ CTRL('n'), CM_NEWWIN },
	{ K_CTRL_SHIFT('n'), CM_NEWFOLDER },
	{ K_F1 + 1, CM_RENAME },
	{ K_DEL, CM_DELETE },
	{ K_SHIFT | K_DEL, CM_DELETE },
	{ K_ALT | K_ENTER, CM_PROPS },
	{ CTRL('w'), CM_CLOSE },
	{ CTRL('x'), CM_CUT },
	{ CTRL('c'), CM_COPY },
	{ CTRL('v'), CM_PASTE },
	{ CTRL('d'), CM_DUP },
	{ CTRL('a'), CM_SELALL },
	{ K_CTRL_SHIFT('a'), CM_INVERT },
	{ K_ALT | '.', CM_HIDDEN },
	{ K_F1 + 8, CM_PLACES },
	{ K_F1 + 4, CM_REFRESH },
	{ K_ALT | K_LEFT, CM_BACK },
	{ K_ALT | K_RIGHT, CM_FWD },
	{ K_ALT | K_UP, CM_UP },
	{ K_BS, CM_UP },
	{ CTRL('l'), CM_LOCATION },
};

static int fm_proc(Win *w, int msg, int a, int b)
{
	FileMgr *f = w->data;
	int i;

	if (!f->view && msg != M_DESTROY)
		return def_proc(w, msg, a, b);	/* (still being made) */
	switch (msg) {
	case M_PAINT:
		fm_paint(f);
		return 1;
	case M_SIZE:
		fm_layout(f);
		return 1;
	case M_CURSOR:
		if (on_pl_edge(f, a) && b >= TB_H)
			return PTR_SIZE_WE;
		break;
	case M_LDOWN:
	case M_LDBL:
		if (b >= TB_H && pl_size(f, M_LDOWN, a))
			return 1;
		break;
	case M_MOVE:
	case M_LUP:
		if (pl_size(f, msg, a))
			return 1;
		break;
	case M_ACTIVATE:
		if (a) {
			if (!win_shown(f->addr))
				win_set_focus(f->view);
			mark_cut(f);		/* (the clipboard may have changed) */
		}
		return 1;
	case M_INITMENU:
		menu_flags(f);
		return 1;
	case M_KEY:
		if (win_shown(f->addr) && win_focus() == f->addr) {
			if (a == K_ENTER) {
				location_done(f, 1);
				return 1;
			}
			if (a == K_ESC) {
				location_done(f, 0);
				return 1;
			}
		}
		if (a == K_ENTER) {
			open_selection(f, 0);
			return 1;
		}
		for (i = 0; i < COUNT(fm_keys); i++)
			if (fm_keys[i].key == a) {
				send(w, M_COMMAND, fm_keys[i].cmd, 0);
				return 1;
			}
		return 0;
	case M_COMMAND:
		if (fm_command(f, a))
			return 1;
		break;
	case M_DESTROY:
		{
			FileMgr **pp;
			for (pp = &fms; *pp; pp = &(*pp)->next)
				if (*pp == f) {
					*pp = f->next;
					break;
				}
			if (drop_fm == f)
				drop_fm = 0;
			free_entries(f);
			free(f->e);
			for (i = 0; i < f->hn; i++)
				free(f->hist[i]);
			free(f);
		}
		return 1;
	}
	return def_proc(w, msg, a, b);
}

void app_filemgr(const char *dir)
{
	static const int tb_ids[6] = { TB_BACK, TB_FWD, TB_UP, TB_ICONS, TB_LIST, TB_DETAILS };
	FileMgr *f = calloc(1, sizeof *f);
	static int nx = 8, ny = 4;
	Rect wa;
	Win *w;
	int i, ww = 272, wh = 168;

	if (!f)
		return;
	if (!pl_w) {
		pl_w = text_w("Places", F_UI) + 8;
		for (i = 0; i < (int)NPLACES; i++)
			if (text_w(place[i].name, F_UI) + 19 > pl_w)
				pl_w = text_w(place[i].name, F_UI) + 19;
	}
	work_area(&wa);
	if (ww > wa.r - wa.l)
		ww = wa.r - wa.l;
	if (wh > wa.b - wa.t)
		wh = wa.b - wa.t;
	if (nx + ww > wa.r)
		nx = wa.l;
	if (ny + wh > wa.b)
		ny = wa.t;
	f->mode = def_mode;
	f->sort = def_sort;
	f->rev = def_rev;
	f->dirs_first = def_dirs_first;
	f->hidden = def_hidden;
	f->show_places = def_places;
	memcpy(f->colw, def_colw, sizeof f->colw);
	f->resizing = -1;
	f->cur = f->anchor = f->hover = f->drop = f->pdrop = f->phover = f->press = -1;
	strcpy(f->dir, "/");
	w = win_create(root, nx, ny, ww, wh, S_OVERLAPPED, "File Manager", fm_proc, f);
	nx += 12;
	ny += 10;
	if (nx > 40)
		nx = 8;
	if (ny > 30)
		ny = 4;
	f->w = w;
	w->menu = &fm_bar;
	w->icon = icon_filemgr;
	for (i = 0; i < 6; i++) {
		f->tb[i] = win_create(w, 0, 0, TBB, TBB, S_CHILD, 0, tb_proc, f);
		f->tb[i]->id = tb_ids[i];
	}
	f->crumbs = win_create(w, 0, 0, 20, TBB, S_CHILD, 0, crumbs_proc, f);
	f->addr = ctl_edit(w, 0, 0, 20, TBB, "", 0);
	win_show(f->addr, 0);
	f->plw = pl_w;
	f->places = win_create(w, 0, 0, PL_W, 20, S_CHILD, 0, places_proc, f);
	f->hdr = win_create(w, 0, 0, 20, HDR_H, S_CHILD, 0, hdr_proc, f);
	f->view = win_create(w, 0, 0, 20, 20, S_CHILD | S_TABSTOP |
			     (f->mode == V_LIST ? S_HSCROLL : S_VSCROLL), 0, view_proc, f);
	f->view->bg = C_BLACK;
	f->next = fms;
	fms = f;
	fm_layout(f);
	if (!fm_go(f, dir, 0, 1))
		fm_go(f, "/", 0, 1);
	if (f->n)
		f->cur = 0;
	win_set_focus(f->view);
}
