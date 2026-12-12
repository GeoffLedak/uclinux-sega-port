/*
 * notepad.c -- Text Editor, a plain text editor (and the Read Me viewer)
 *
 * A window with a menu bar, the text, and under it a find bar (Ctrl+F)
 * and a status bar. The text is one block of bytes, and rows[] holds
 * where each row on the screen starts (with word wrap, a long line is
 * several rows). An edit works out again only the rows of the lines it
 * touched.
 *
 * Redrawing: each row of the window has a checksum of what it shows, so
 * after a change only the rows that look different are drawn, and
 * scrolling copies the rows still in view.
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include "win.h"

#define MAX_TEXT	32000		/* (so a position fits in a short) */
#define NP_LINE_H	9
#define NSIG		(FB_H / NP_LINE_H + 2)
#define UNDO_N		100
#define STATUS_H	11
#define FIND_H		17

/* the settings, shared by all the windows */
static char opt_wrap, opt_numbers, opt_status = 1, opt_indent = 1;
static int tab_size = 8;		/* 2, 4 or 8 */

/* the column after column c with character ch (tab_size is a power of 2) */
#define ADV(c, ch)	((ch) == '\t' ? ((c) | (tab_size - 1)) + 1 : (c) + 1)

enum { U_NONE, U_TYPE, U_BACK, U_FWD };	/* what an undo step can grow by */

typedef struct {
	int pos, dlen, ilen, icap;	/* at pos, dlen bytes became ilen bytes */
	char *del, *ins;
	char kind;
} Undo;

typedef struct {
	Win *frame, *view;
	Win *fb[5];			/* the find bar: field, previous, next, case, close */
	char *t;			/* the text */
	int len, cap;
	unsigned short *ls;		/* where each row starts */
	int nls, lscap;
	int nlog;			/* lines (rows not counting wrapping) */
	int wrapw;			/* columns rows are wrapped at, 0: none */
	int gx;				/* the line numbers' width */
	int cur, anchor;		/* caret, other end of the selection */
	int top, left;			/* first row and column shown */
	int want;			/* column to keep on up/down */
	char path[PATH_LEN], name[44];
	char caret, dragging, readonly, ovr, undoing, find_open, match_case;
	char find[64], repl[64];
	int ver;			/* counts changes to the text */
	int maxw;			/* the widest row (columns; no wrap) */
	Undo undo[UNDO_N];
	int nundo, ucur, saved;		/* steps, how many are done, done when saved */
	int ln_row, ln_val;		/* row ln_row is in line ln_val */
	unsigned long dbl_at;		/* (a third click selects the line) */
	int dbl_x, dbl_y;
	const char *msg;		/* in the status bar, until the caret moves */
	char st_l[40], st_r[32];	/* the status bar, as drawn */
	char pend_l[40], pend_r[32];	/* and as it is to be */
	int st_cur, st_ver;
	/* what each row of the window shows (the caret aside), as a
	 * checksum, so a change redraws only the rows that look different;
	 * and what they were worked out from */
	u32 sig[NSIG];
	int sig_ok, sig_top, sig_left, sig_ver, sig_cur, sig_anchor;
	int sig_cl, sig_cc;		/* the caret: row, column (-1: none) */
} Note;

static int frame_proc(Win *w, int msg, int a, int b);
static void after_edit(Note *n);

/* ---------------- the clipboard ---------------- */

static char *clipboard;
static int clip_len;

void clip_set(const char *s, int n)
{
	free(clipboard);
	clipboard = malloc(n + 1);
	clip_len = clipboard ? n : 0;
	if (clipboard) {
		memcpy(clipboard, s, n);
		clipboard[n] = 0;
	}
}

const char *clip_get(int *n)
{
	*n = clip_len;
	return clipboard;
}

/* ---------------- menus ---------------- */

enum {
	NM_NEW = 1, NM_OPEN, NM_SAVE, NM_SAVEAS, NM_CLOSE, NM_QUIT,
	NM_UNDO, NM_REDO, NM_CUT, NM_COPY, NM_PASTE, NM_DELETE, NM_SELALL,
	NM_DUP, NM_DELLINE, NM_TIME,
	NM_FIND, NM_FINDNEXT, NM_FINDPREV, NM_REPLACE, NM_GOTO,
	NM_NUMBERS, NM_STATUS, NM_WRAP, NM_INDENT, NM_TAB2, NM_TAB4, NM_TAB8,
	NM_ABOUT
};

static MenuItem file_items[] = {
	{ "&New Window\tCtrl+N", NM_NEW, 0 },
	{ "&Open...\tCtrl+O", NM_OPEN, 0 },
	{ 0, 0, 0 },
	{ "&Save\tCtrl+S", NM_SAVE, 0 },
	{ "Save &As...\tCtrl+Shift+S", NM_SAVEAS, 0 },
	{ 0, 0, 0 },
	{ "&Close\tCtrl+W", NM_CLOSE, 0 },
	{ "&Quit\tCtrl+Q", NM_QUIT, 0 },
};
static MenuItem edit_items[] = {
	{ "&Undo\tCtrl+Z", NM_UNDO, 0 },
	{ "&Redo\tCtrl+Y", NM_REDO, 0 },
	{ 0, 0, 0 },
	{ "Cu&t\tCtrl+X", NM_CUT, 0 },
	{ "&Copy\tCtrl+C", NM_COPY, 0 },
	{ "&Paste\tCtrl+V", NM_PASTE, 0 },
	{ "&Delete\tDel", NM_DELETE, 0 },
	{ 0, 0, 0 },
	{ "Select &All\tCtrl+A", NM_SELALL, 0 },
	{ 0, 0, 0 },
	{ "D&uplicate Line\tCtrl+D", NM_DUP, 0 },
	{ "Delete &Line\tCtrl+Shift+Del", NM_DELLINE, 0 },
	{ "Insert Date/&Time\tF5", NM_TIME, 0 },
};
static MenuItem search_items[] = {
	{ "&Find...\tCtrl+F", NM_FIND, 0 },
	{ "Find &Next\tCtrl+G", NM_FINDNEXT, 0 },
	{ "Find &Previous\tCtrl+Shift+G", NM_FINDPREV, 0 },
	{ "Find and &Replace...\tCtrl+R", NM_REPLACE, 0 },
	{ 0, 0, 0 },
	{ "&Go to Line...\tCtrl+L", NM_GOTO, 0 },
};
static MenuItem view_items[] = {
	{ "&Line Numbers", NM_NUMBERS, 0 },
	{ "&Status Bar", NM_STATUS, 0 },
	{ "&Word Wrap", NM_WRAP, 0 },
};
static MenuItem doc_items[] = {
	{ "&Word Wrap", NM_WRAP, 0 },
	{ "&Auto Indent", NM_INDENT, 0 },
	{ 0, 0, 0 },
	{ "Tab Size &2", NM_TAB2, 0 },
	{ "Tab Size &4", NM_TAB4, 0 },
	{ "Tab Size &8", NM_TAB8, 0 },
};
static MenuItem help_items[] = {
	{ "&About Text Editor...", NM_ABOUT, 0 },
};
static Menu np_menus[] = {
	{ "&File", file_items, COUNT(file_items) },
	{ "&Edit", edit_items, COUNT(edit_items) },
	{ "&Search", search_items, COUNT(search_items) },
	{ "&View", view_items, COUNT(view_items) },
	{ "&Document", doc_items, COUNT(doc_items) },
	{ "&Help", help_items, COUNT(help_items) },
};
static MenuBar np_bar = { np_menus, COUNT(np_menus) };

static MenuItem ctx_items[] = {
	{ "&Undo", NM_UNDO, 0 },
	{ "&Redo", NM_REDO, 0 },
	{ 0, 0, 0 },
	{ "Cu&t", NM_CUT, 0 },
	{ "&Copy", NM_COPY, 0 },
	{ "&Paste", NM_PASTE, 0 },
	{ "&Delete", NM_DELETE, 0 },
	{ 0, 0, 0 },
	{ "Select &All", NM_SELALL, 0 },
};
static Menu ctx_menu = { 0, ctx_items, COUNT(ctx_items) };

/* keys for the commands */
static const struct { int key, cmd; } keymap[] = {
	{ CTRL('n'), NM_NEW }, { CTRL('o'), NM_OPEN }, { CTRL('s'), NM_SAVE },
	{ K_CTRL_SHIFT('s'), NM_SAVEAS }, { CTRL('w'), NM_CLOSE }, { CTRL('q'), NM_QUIT },
	{ CTRL('z'), NM_UNDO }, { CTRL('y'), NM_REDO }, { K_CTRL_SHIFT('z'), NM_REDO },
	{ CTRL('d'), NM_DUP }, { K_CTRL | K_SHIFT | K_DEL, NM_DELLINE }, { K_F1 + 4, NM_TIME },
	{ CTRL('f'), NM_FIND }, { CTRL('g'), NM_FINDNEXT }, { K_F1 + 2, NM_FINDNEXT },
	{ K_CTRL_SHIFT('g'), NM_FINDPREV }, { K_SHIFT | (K_F1 + 2), NM_FINDPREV },
	{ CTRL('r'), NM_REPLACE }, { CTRL('l'), NM_GOTO },
};

/* ---------------- the text and its rows ---------------- */

/* does row r start a line (not just a wrapped part of one)? */
#define STARTS_LINE(n, r)	((n)->ls[r] == 0 || (n)->t[(n)->ls[r] - 1] == '\n')

static int line_of(Note *n, int off)		/* the row */
{
	int lo = 0, hi = n->nls - 1, mid;

	while (lo < hi) {
		mid = (lo + hi + 1) >> 1;
		if (n->ls[mid] <= off)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}

/* row l is ls[l] to row_end (and a newline there, if *nl) */
static int row_end(Note *n, int l, int *nl)
{
	if (l + 1 >= n->nls) {
		*nl = 0;
		return n->len;
	}
	*nl = STARTS_LINE(n, l + 1);
	return n->ls[l + 1] - *nl;
}

/* the last place the caret can be on row l (on a wrapped row, before its
 * last character: after it is the start of the next row) */
static int row_last(Note *n, int l)
{
	int nl, e = row_end(n, l, &nl);

	return (l + 1 < n->nls && !nl && e > n->ls[l]) ? e - 1 : e;
}

static int col_of(Note *n, int off)
{
	int i, col = 0;

	for (i = n->ls[line_of(n, off)]; i < off; i++)
		col = ADV(col, n->t[i]);
	return col;
}

static int off_at(Note *n, int l, int col)
{
	int i, c = 0, e;

	if (l < 0) l = 0;
	if (l >= n->nls) l = n->nls - 1;
	e = row_last(n, l);
	for (i = n->ls[l]; i < e; i++) {
		int nc = ADV(c, n->t[i]);
		if (nc > col)
			break;
		c = nc;
	}
	return i;
}

/* the line row r is in (counting from 0): from the last one asked for */
static int logical_line(Note *n, int r)
{
	int i, k = n->ln_val;

	if (!n->wrapw)
		return r;
	if (r >= n->nls)
		r = n->nls - 1;
	if (n->ln_row >= n->nls)
		n->ln_row = k = 0;
	for (i = n->ln_row + 1; i <= r; i++)
		k += STARTS_LINE(n, i);
	for (i = n->ln_row; i > r; i--)
		k -= STARTS_LINE(n, i);
	n->ln_row = r;
	n->ln_val = k;
	return k;
}

/* the first row of the line row r is in */
static int line_start_row(Note *n, int r)
{
	while (r > 0 && !STARTS_LINE(n, r))
		r--;
	return r;
}

static int push(unsigned short **p, int *n, int *cap, int v)
{
	if (*n == *cap) {
		int c = *cap ? *cap * 2 : 64;
		unsigned short *q = realloc(*p, c * sizeof *q);
		if (!q)
			return 0;
		*p = q;
		*cap = c;
	}
	(*p)[(*n)++] = v;
	return 1;
}

/*
 * Add the rows of the line starting at s; returns where the next line
 * starts, or -1 after the last. Wrapping breaks after the last space or
 * tab that fits (or, if there is none, where the row is full).
 */
static int flow(Note *n, int s, unsigned short **rows, int *nrows, int *cap)
{
	const char *t = n->t, *nl = memchr(t + s, '\n', n->len - s);
	int e = nl ? nl - t : n->len, i, rs = s, col = 0, sp = -1, ww = n->wrapw;

	if (!push(rows, nrows, cap, s))
		return -1;
	if (ww) {
		for (i = s; i < e; i++) {
			int nc = ADV(col, t[i]);
			if (nc > ww && i > rs) {
				rs = (sp > rs) ? sp : i;
				if (!push(rows, nrows, cap, rs))
					return -1;
				col = 0;
				sp = -1;
				i = rs - 1;
				continue;
			}
			col = nc;
			if (t[i] == ' ' || t[i] == '\t')
				sp = i + 1;
		}
	} else if (e - s > n->maxw || memchr(t + s, '\t', e - s)) {
		/* (only a line this long, or with tabs, can be the widest) */
		for (i = s; i < e; i++)
			col = ADV(col, t[i]);
		if (col > n->maxw)
			n->maxw = col;
	}
	return nl ? e + 1 : -1;
}

/* all the rows, from the start */
static void relines(Note *n)
{
	int s = 0;

	n->nls = 0;
	n->maxw = 0;
	do
		s = flow(n, s, &n->ls, &n->nls, &n->lscap);
	while (s >= 0);
	n->ln_row = n->ln_val = 0;
	if (!n->nls)
		n->ls[n->nls++] = 0;	/* (out of memory: the first row was there) */
}

/* the rows that an edit of a - b changes: from the start of a's line
 * (*r0) to the first that starts a line after b (*r1, or nls) */
static void edit_rows(Note *n, int a, int b, int *r0, int *r1)
{
	int r;

	*r0 = line_start_row(n, line_of(n, a));
	r = line_of(n, b) + 1;
	while (r < n->nls && !STARTS_LINE(n, r))
		r++;
	*r1 = r;
}

static unsigned short *tmp_rows;
static int tmp_cap;

/* after the edit (the text after it moved by d): rows r0 - r1 again */
static void rewrap(Note *n, int r0, int r1, int d)
{
	int end = (r1 < n->nls) ? n->ls[r1] + d : -1, s = n->ls[r0], k = 0, i;
	int tail = n->nls - r1, need;

	do
		s = flow(n, s, &tmp_rows, &k, &tmp_cap);
	while (s >= 0 && s != end);
	need = r0 + k + tail;
	if (need > n->lscap) {
		unsigned short *p = realloc(n->ls, (need + 64) * sizeof *p);
		if (!p) {
			relines(n);
			return;
		}
		n->ls = p;
		n->lscap = need + 64;
	}
	memmove(n->ls + r0 + k, n->ls + r1, tail * sizeof *n->ls);
	if (d)
		for (i = r0 + k; i < need; i++)
			n->ls[i] += d;
	memcpy(n->ls + r0, tmp_rows, k * sizeof *n->ls);
	n->nls = need;
	if (n->ln_row >= r0)
		n->ln_row = n->ln_val = 0;
}

/*
 * The width of the line numbers and where rows wrap: from the settings
 * and the window's size. 1 if that changed (then everything is laid out
 * and drawn again).
 */
static int geometry(Note *n)
{
	Rect c;
	int gx = 0, ww = 0, d = 1, k;

	if (opt_numbers) {
		for (k = n->nlog; k >= 10; k /= 10)
			d++;
		gx = (d < 2 ? 2 : d) * FIXED_W + 5;
	}
	if (opt_wrap && n->view) {
		win_client(n->view, &c);
		ww = (c.r - 2 - gx) / FIXED_W;
		if (ww < 8)
			ww = 8;
	}
	if (gx == n->gx && ww == n->wrapw)
		return 0;
	n->gx = gx;
	n->wrapw = ww;
	return 1;
}

static int sel_range(Note *n, int *a, int *b)
{
	*a = n->cur < n->anchor ? n->cur : n->anchor;
	*b = n->cur < n->anchor ? n->anchor : n->cur;
	return *a != *b;
}

static int modified(Note *n)
{
	return n->ucur != n->saved;
}

/* ---------------- undo ---------------- */

static void undo_clear(Note *n)
{
	while (n->nundo) {
		Undo *u = &n->undo[--n->nundo];
		free(u->del);
		free(u->ins);
	}
	n->ucur = n->saved = 0;
}

/* note the edit a - b to s (before it is made) */
static void record(Note *n, int a, int b, const char *s, int len, int kind)
{
	Undo *u;

	while (n->nundo > n->ucur) {		/* what could be redone goes */
		u = &n->undo[--n->nundo];
		free(u->del);
		free(u->ins);
	}
	if (n->saved > n->ucur)
		n->saved = -1;
	/* typing (or deleting) on from the last step: the same step */
	if (kind && n->ucur && n->saved != n->ucur) {
		u = &n->undo[n->ucur - 1];
		if (u->kind == kind && kind == U_TYPE && a == b && a == u->pos + u->ilen && len == 1) {
			if (u->ilen == u->icap) {
				char *p = realloc(u->ins, u->icap * 2 + 8);
				if (!p)
					goto fresh;
				u->ins = p;
				u->icap = u->icap * 2 + 8;
			}
			u->ins[u->ilen++] = *s;
			return;
		}
		if (u->kind == kind && len == 0 && b - a == 1 && !u->ilen &&
		    ((kind == U_BACK && b == u->pos) || (kind == U_FWD && a == u->pos))) {
			char *p = realloc(u->del, u->dlen + 1);
			if (!p)
				goto fresh;
			u->del = p;
			if (kind == U_BACK) {
				memmove(p + 1, p, u->dlen);
				p[0] = n->t[a];
				u->pos = a;
			} else
				p[u->dlen] = n->t[a];
			u->dlen++;
			return;
		}
	}
fresh:
	if (n->nundo == UNDO_N) {		/* the oldest goes */
		free(n->undo[0].del);
		free(n->undo[0].ins);
		memmove(n->undo, n->undo + 1, (UNDO_N - 1) * sizeof *n->undo);
		n->nundo--;
		n->ucur--;
		if (n->saved >= 0)
			n->saved--;
	}
	u = &n->undo[n->nundo];
	u->pos = a;
	u->dlen = b - a;
	u->ilen = len;
	u->icap = len;
	u->kind = kind;
	u->del = malloc(b - a + 1);
	u->ins = malloc(len + 1);
	if (!u->del || !u->ins) {
		/* no memory for it: the edit can't be undone, nor anything
		 * before it */
		free(u->del);
		free(u->ins);
		undo_clear(n);
		n->saved = -1;
		return;
	}
	memcpy(u->del, n->t + a, b - a);
	memcpy(u->ins, s, len);
	n->nundo++;
	n->ucur = n->nundo;
}

/*
 * Every change to the text comes here: a - b becomes the len bytes at s
 * (which must not be in the text). The caret goes after them.
 */
static int replace(Note *n, int a, int b, const char *s, int len, int kind)
{
	int d = len - (b - a), r0, r1, i, nl = 0;

	if (n->len + d > MAX_TEXT) {
		beep();
		n->msg = "The text is too long";
		return 0;
	}
	if (n->len + d + 1 > n->cap) {
		int cap = n->len + d + 1024;
		char *p = realloc(n->t, cap > MAX_TEXT + 1 ? MAX_TEXT + 1 : cap);
		if (!p) {
			beep();
			n->msg = "Not enough memory";
			return 0;
		}
		n->t = p;
		n->cap = cap > MAX_TEXT + 1 ? MAX_TEXT + 1 : cap;
	}
	if (!n->undoing)
		record(n, a, b, s, len, kind);
	for (i = a; i < b; i++)
		nl -= (n->t[i] == '\n');
	for (i = 0; i < len; i++)
		nl += (s[i] == '\n');
	edit_rows(n, a, b, &r0, &r1);
	memmove(n->t + a + len, n->t + b, n->len - b);
	memcpy(n->t + a, s, len);
	n->len += d;
	n->nlog += nl;
	n->cur = n->anchor = a + len;
	n->ver++;
	if (geometry(n)) {
		relines(n);
		n->sig_ok = 0;
	} else
		rewrap(n, r0, r1, d);
	return 1;
}

static void undo_step(Note *n, int redo)
{
	Undo *u;
	int ok;

	if (n->readonly || (redo ? n->ucur >= n->nundo : n->ucur <= 0)) {
		beep();
		return;
	}
	u = &n->undo[redo ? n->ucur : n->ucur - 1];
	n->undoing = 1;
	if (redo)
		ok = replace(n, u->pos, u->pos + u->dlen, u->ins, u->ilen, 0);
	else
		ok = replace(n, u->pos, u->pos + u->ilen, u->del, u->dlen, 0);
	n->undoing = 0;
	if (!ok)
		return;
	n->ucur += redo ? 1 : -1;
	if (!redo)
		n->anchor = u->pos;	/* what came back is selected */
	n->want = -1;
}

static void set_title(Note *n)
{
	char buf[80];

	sprintf(buf, "%s%.40s - Text Editor", modified(n) ? "*" : "", n->name);
	win_set_text(n->frame, buf);
}

static void set_name(Note *n, const char *path)
{
	const char *base = strrchr(path, '/');

	strncpy(n->path, path, sizeof n->path - 1);
	strncpy(n->name, path[0] ? (base ? base + 1 : path) : "Untitled", sizeof n->name - 1);
}

/* ---------------- the view ---------------- */

static void view_size(Note *n, int *rows, int *cols)
{
	Rect c;

	win_client(n->view, &c);
	*rows = c.b > 0 ? UDIV16(c.b, NP_LINE_H) : 0;
	*cols = c.r > 2 + n->gx ? UDIV16(c.r - 2 - n->gx, FIXED_W) : 0;
	if (*rows < 1) *rows = 1;
	if (*cols < 1) *cols = 1;
}

static void update_scroll(Note *n)
{
	int rows, cols;

	view_size(n, &rows, &cols);
	if (n->top > n->nls - rows)
		n->top = n->nls - rows;
	if (n->top < 0)
		n->top = 0;
	if (n->wrapw)
		n->left = 0;
	set_scroll(n->view, 1, n->top, n->nls - rows, rows);
	if (!n->wrapw)
		set_scroll(n->view, 0, n->left, n->maxw + 1 - cols, cols);
}

#define VIS_COLS	(FB_W / FIXED_W + 2)

/* columns that can be seen */
static int vis_cols(Note *n)
{
	Rect c;
	int vis;

	win_client(n->view, &c);
	vis = (c.r > 1 + n->gx ? UDIV16(c.r - 1 - n->gx, FIXED_W) : 0) + 2;
	return vis > VIS_COLS ? VIS_COLS : vis;
}

/* row l as shown: vis characters (tabs as spaces) in buf, and in fl
 * 0 past the end, 1 text, 2 selected */
static void line_cells(Note *n, int l, int vis, char *buf, char *fl)
{
	int a, b, sel = sel_range(n, &a, &b), nl, e = row_end(n, l, &nl), col = 0, i, k;

	memset(buf, ' ', vis);
	memset(fl, 0, vis);
	for (i = n->ls[l]; i <= e && col < n->left + vis; i++) {
		int ch = (i < e) ? (unsigned char)n->t[i] : ' ';
		int nc = (i < e) ? ADV(col, ch) : col + 1;
		int insel = sel && i >= a && i < b && i < e + nl;
		if (i == e && !nl && !(insel))
			break;		/* (the newline cell only if there is one) */
		for (k = col; k < nc; k++)
			if (k >= n->left && k < n->left + vis) {
				if (ch != '\t')
					buf[k - n->left] = ch;
				fl[k - n->left] = insel ? 2 : 1;
			}
		col = nc;
	}
}

/* the column of the caret in the window, if it is drawn; else -1 */
static int caret_col(Note *n, int *line)
{
	int a, b, rows, cols, i;

	if (!n->caret || win_focus() != n->view || sel_range(n, &a, &b))
		return -1;
	view_size(n, &rows, &cols);
	*line = line_of(n, n->cur);
	i = col_of(n, n->cur) - n->left;
	if (*line >= n->top && *line < n->top + rows && i >= 0 && i <= cols)
		return i;
	return -1;
}

/*
 * A checksum of everything that decides how row l looks: the bytes of
 * the row as far as they can be seen (each is at least one column),
 * whether it ends there, the part of it that is selected, the first
 * column shown and its line number. Laying the row out would be slower.
 * (The caret is kept apart: it blinks, and moves without changing
 * anything else.)
 */
#define MIX(h, v)	(h = ((h << 5) + h) ^ (u32)(v))

static u32 row_sig(Note *n, int l, int vis, int sel, int a, int b)
{
	u32 h = 0x811c9dc5;
	int s, e, end, i, sb, nl;
	const unsigned char *p;

	if (l >= n->nls)
		return 0;
	s = n->ls[l];
	e = row_end(n, l, &nl);
	end = (e - s > n->left + vis) ? s + n->left + vis : e;
	p = (const unsigned char *)n->t + s;
	for (i = end - s; i > 0; i--)
		MIX(h, *p++);
	MIX(h, end - s);
	MIX(h, n->left);
	sb = e + nl;			/* the newline can be selected too */
	if (b < sb)
		sb = b;
	if (sel && sb > a && sb > s) {
		MIX(h, (a > s ? a : s) - s);
		MIX(h, sb - s);
	}
	if (opt_numbers)
		MIX(h, STARTS_LINE(n, l) ? logical_line(n, l) + 1 : 0);
	return h ? h : 1;
}

static int sig_rows(Note *n)
{
	Rect c;
	int vrows;

	win_client(n->view, &c);
	vrows = c.b > 0 ? UDIV16(c.b + NP_LINE_H - 1, NP_LINE_H) : 0;
	return vrows > NSIG ? NSIG : vrows;
}

static void note_state(Note *n, int cl, int cc)
{
	n->sig_top = n->top;
	n->sig_left = n->left;
	n->sig_ver = n->ver;
	n->sig_cur = n->cur;
	n->sig_anchor = n->anchor;
	n->sig_cl = cl;
	n->sig_cc = cc;
	n->sig_ok = 1;
}

/* what the rows show now */
static void take_sigs(Note *n)
{
	int i, vrows = sig_rows(n), vis = vis_cols(n), cl = -1, cc = caret_col(n, &cl);
	int a, b, sel = sel_range(n, &a, &b);

	for (i = 0; i < vrows; i++)
		n->sig[i] = row_sig(n, n->top + i, vis, sel, a, b);
	note_state(n, cl, cc);
}

/* redraw the caret's column of pixels at row l, column c */
static void inval_caret(Note *n, const Rect *cs, int l, int c)
{
	Rect r;
	int x;

	if (c < 0 || l < n->top || l - n->top >= sig_rows(n))
		return;
	x = cs->l + n->gx + c * FIXED_W + (c == 0);
	set_rect(&r, x, cs->t + (l - n->top) * NP_LINE_H, x + 1, cs->t + (l - n->top + 1) * NP_LINE_H);
	if (rect_and(&r, cs))
		invalidate_screen(&r);
}

/*
 * The status bar: Line 12, Column 5. It is redrawn a few frames after
 * the caret stops (the frame's timer), not after every key: drawing it
 * each time made moving the caret half as fast again.
 */
/* write v (>= 0) at p; returns the end */
static char *put_num(char *p, int v)
{
	char d[8];
	int k = 0;

	do {
		d[k++] = '0' + v % 10;
		v /= 10;
	} while (v);
	while (k)
		*p++ = d[--k];
	*p = 0;
	return p;
}

static void status_update(Note *n)
{
	char l[40], r[32], *p;
	int row, s, i, col = 0;

	if (!opt_status || (n->cur == n->st_cur && n->ver == n->st_ver && !n->msg))
		return;
	n->st_cur = n->cur;
	n->st_ver = n->ver;
	if (n->msg) {
		strcpy(l, n->msg);
		n->msg = 0;
		n->st_cur = -1;		/* (it goes when the caret moves) */
	} else {
		row = line_of(n, n->cur);
		s = n->ls[line_start_row(n, row)];
		for (i = s; i < n->cur; i++)
			col = ADV(col, n->t[i]);
		/* (by hand: sprintf takes a few ms on the 68000) */
		strcpy(l, "Line ");
		p = put_num(l + 5, logical_line(n, row) + 1);
		strcpy(p, ", Column ");
		put_num(p + 9, col + 1);
	}
	strcpy(r, n->readonly ? "Read Only" : n->ovr ? "OVR" : "INS");
	if (strcmp(l, n->pend_l) || strcmp(r, n->pend_r)) {
		strcpy(n->pend_l, l);
		strcpy(n->pend_r, r);
		set_timer(n->frame, 4);
	}
}

/* (the frame's timer) draw it: from the first character that changed */
static void status_show(Note *n)
{
	Rect c;
	int i, w0, w1;

	set_timer(n->frame, 0);
	win_client(n->frame, &c);
	for (i = 0; n->pend_l[i] && n->pend_l[i] == n->st_l[i]; i++)
		;
	if (n->pend_l[i] || n->st_l[i]) {
		w0 = text_w(n->pend_l, F_UI);
		w1 = text_w(n->st_l, F_UI);
		invalidate_client(n->frame, 4 + textn_w(n->pend_l, i, F_UI), c.b - STATUS_H + 1,
				  5 + (w0 > w1 ? w0 : w1), c.b);
		strcpy(n->st_l, n->pend_l);
	}
	if (strcmp(n->pend_r, n->st_r)) {
		strcpy(n->st_r, n->pend_r);
		invalidate_client(n->frame, c.r / 2, c.b - STATUS_H + 1, c.r, c.b);
	}
}

/* redraw what changed since the last time */
static void refresh(Note *n)
{
	Rect cs, r;
	int vrows, vis, i, d, cl = -1, cc, a, b, sel;
	u32 old[NSIG], sg;

	status_update(n);
	win_client_screen(n->view, &cs);
	vrows = sig_rows(n);
	vis = vis_cols(n);
	cc = caret_col(n, &cl);
	sel = sel_range(n, &a, &b);
	d = n->top - n->sig_top;
	if (!n->sig_ok || d >= vrows || d <= -vrows) {
		invalidate_screen(&cs);
		take_sigs(n);
		return;
	}
	if (!d && n->ver == n->sig_ver && n->left == n->sig_left &&
	    ((n->cur == n->sig_cur && n->anchor == n->sig_anchor) ||
	     (n->cur == n->anchor && n->sig_cur == n->sig_anchor))) {
		/* the same text and selection, so only the caret can differ */
		if (cl != n->sig_cl || cc != n->sig_cc) {
			inval_caret(n, &cs, n->sig_cl, n->sig_cc);
			inval_caret(n, &cs, cl, cc);
		}
		note_state(n, cl, cc);
		return;
	}
	if (d) {
		/* move the rows that are still in view */
		scroll_client(n->view, 0, -d * NP_LINE_H);
		memcpy(old, n->sig, sizeof old);
		for (i = 0; i < vrows; i++)
			n->sig[i] = (i + d >= 0 && i + d < vrows) ? old[i + d] : 0xFFFFFFFF;
		n->sig_top = n->top;
	}
	for (i = 0; i < vrows; i++) {
		sg = row_sig(n, n->top + i, vis, sel, a, b);
		if (sg != n->sig[i]) {
			n->sig[i] = sg;
			set_rect(&r, cs.l, cs.t + i * NP_LINE_H, cs.r, cs.t + (i + 1) * NP_LINE_H);
			if (r.b > cs.b)
				r.b = cs.b;
			invalidate_screen(&r);
		}
	}
	if (cl != n->sig_cl || cc != n->sig_cc) {
		/* (its old place has moved with the rows, if they moved) */
		inval_caret(n, &cs, n->sig_cl, n->sig_cc);
		inval_caret(n, &cs, cl, cc);
	}
	note_state(n, cl, cc);
}

static void show_caret(Note *n)
{
	int rows, cols, l = line_of(n, n->cur), c = col_of(n, n->cur);

	view_size(n, &rows, &cols);
	if (l < n->top) n->top = l;
	if (l >= n->top + rows) n->top = l - rows + 1;
	if (!n->wrapw) {
		if (c < n->left) n->left = c > 4 ? c - 4 : 0;
		if (c >= n->left + cols) n->left = c - cols + 4;
	}
	update_scroll(n);
	refresh(n);
}

/* draw one run of a row: n columns of buf at x (window coordinates) */
static void paint_run(Note *nt, const char *buf, int n, int x, int y, int sel)
{
	if (sel)
		fill(x < nt->gx + 1 ? nt->gx + 1 : x, y, x + n * FIXED_W, y + NP_LINE_H, C_SELECT);
	textn(x, y + 1, buf, n, C_WHITE, F_FIXED);
}

static int note_paint(Note *n)
{
	Rect c;
	int l, y, i, k, start, vis;
	char buf[VIS_COLS], fl[VIS_COLS], num[12];

	win_client(n->view, &c);
	vis = vis_cols(n);
	if (n->gx)
		vline(n->gx - 2, 0, c.b, C_LINE);
	for (l = n->top, y = 0; l < n->nls && y < c.b; l++, y += NP_LINE_H) {
		/* skip rows outside the clip */
		if (org_y + y + NP_LINE_H <= clip.t || org_y + y >= clip.b)
			continue;
		if (n->gx && STARTS_LINE(n, l)) {
			sprintf(num, "%d", logical_line(n, l) + 1);
			text(n->gx - 4 - text_w(num, F_FIXED), y + 1, num, C_GRAY, F_FIXED);
		}
		line_cells(n, l, vis, buf, fl);
		/* draw it in runs of the same selection */
		for (start = 0; start < vis && fl[start]; start = k) {
			for (k = start; k < vis && fl[k] == fl[start]; k++)
				;
			paint_run(n, buf + start, k - start, n->gx + 1 + start * FIXED_W, y, fl[start] == 2);
		}
	}
	i = caret_col(n, &l);
	if (i >= 0)
		vline(n->gx + i * FIXED_W + (i == 0), (l - n->top) * NP_LINE_H,
		      (l - n->top + 1) * NP_LINE_H, C_WHITE);
	/* all of it drawn: now it's known what every row shows */
	if (clip.l <= org_x && clip.t <= org_y && clip.r >= org_x + c.r && clip.b >= org_y + c.b)
		take_sigs(n);
	return 1;
}

static int offset_at_point(Note *n, int x, int y)
{
	int l = n->top + (y < 0 ? -1 : UDIV16(y, NP_LINE_H));
	int cx = x - n->gx - 1 + FIXED_W / 2;
	int col = n->left + (cx < 0 ? -UDIV16(-cx, FIXED_W) : UDIV16(cx, FIXED_W));

	if (col < 0)
		col = 0;
	if (l >= n->nls)
		return n->len;
	if (l < 0)
		return 0;
	return off_at(n, l, col);
}

/* ---------------- files ---------------- */

static void set_text(Note *n, char *buf, int len, int cap)
{
	int i;

	free(n->t);
	n->t = buf;
	n->len = len;
	n->cap = cap;
	n->nlog = 1;
	for (i = 0; i < len; i++)
		n->nlog += (buf[i] == '\n');
	n->cur = n->anchor = n->top = n->left = 0;
	n->want = -1;
	n->ver++;
	undo_clear(n);
	geometry(n);
	relines(n);
	n->sig_ok = 0;
}

static int load(Note *n, const char *path)
{
	Win *w = n->frame;
	int fd = open(path, O_RDONLY), r, total = 0, i, j;
	char *buf;

	if (fd < 0) {
		msgbox(w, "Text Editor", "Cannot open this file.", MB_OK | MB_EXCLAIM);
		return 0;
	}
	buf = malloc(MAX_TEXT + 1);
	if (!buf) {
		close(fd);
		msgbox(w, "Text Editor", "Not enough memory.", MB_OK | MB_STOP);
		return 0;
	}
	while ((r = read(fd, buf + total, MAX_TEXT + 1 - total)) > 0)
		total += r;
	close(fd);
	if (total > MAX_TEXT) {
		free(buf);
		msgbox(w, "Text Editor", "This file is too large to open.", MB_OK | MB_EXCLAIM);
		return 0;
	}
	/* drop carriage returns and other control characters */
	for (i = j = 0; i < total; i++) {
		unsigned char ch = buf[i];
		if (ch == '\r' || (ch < 32 && ch != '\n' && ch != '\t'))
			continue;
		buf[j++] = ch;
	}
	set_text(n, buf, j, MAX_TEXT + 1);
	set_name(n, path);
	n->readonly = 0;
	set_title(n);
	update_scroll(n);
	refresh(n);
	return 1;
}

static int save(Note *n, int as)
{
	Win *w = n->frame;
	char path[PATH_LEN];
	int fd;

	if (as || !n->path[0]) {
		strcpy(path, n->path[0] ? n->path : "/tmp/untitled.txt");
		if (!file_dialog(w, "Save As", path, 1))
			return 0;
	} else
		strcpy(path, n->path);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || write(fd, n->t, n->len) != n->len) {
		if (fd >= 0)
			close(fd);
		msgbox(w, "Text Editor", "Cannot write this file.\n(The ROM file system is read-only:\ntry /tmp.)",
		       MB_OK | MB_EXCLAIM);
		return 0;
	}
	close(fd);
	set_name(n, path);
	n->saved = n->ucur;
	n->readonly = 0;
	n->st_ver = -1;
	set_title(n);
	status_update(n);
	return 1;
}

/* 1 = go ahead, 0 = cancelled */
static int ask_save(Note *n)
{
	char msg[120];
	int r;

	if (!modified(n) || n->readonly)
		return 1;
	win_activate(n->frame);
	sprintf(msg, "Save the changes to \"%.40s\"\nbefore closing?", n->name);
	r = msgbox(n->frame, "Text Editor", msg, MB_YESNOCANCEL | MB_EXCLAIM);
	if (r == ID_CANCEL)
		return 0;
	if (r == ID_YES)
		return save(n, 0);
	return 1;
}

/* ---------------- finding ---------------- */

static int lower(int c)
{
	return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int match_at(Note *n, int i, const char *f, int fl)
{
	int k;

	if (n->match_case)
		return !memcmp(n->t + i, f, fl);
	for (k = 0; k < fl; k++)
		if (lower((unsigned char)n->t[i + k]) != lower((unsigned char)f[k]))
			return 0;
	return 1;
}

/* the next place (from from, going back or on, round the end) the find
 * text is: selected. 0 if it isn't there */
static int search(Note *n, int from, int back)
{
	int fl = strlen(n->find), span = n->len - fl + 1, i, k;

	if (!fl || span <= 0)
		return 0;
	i = back ? from - 1 : from;
	for (k = 0; k < span; k++) {
		if (i < 0)
			i = span - 1;
		if (i >= span)
			i = back ? span - 1 : 0;
		if (match_at(n, i, n->find, fl)) {
			n->anchor = i;
			n->cur = i + fl;
			return 1;
		}
		i += back ? -1 : 1;
	}
	return 0;
}

static void find_next(Note *n, int back)
{
	int a, b;

	if (!n->find[0])
		return;
	sel_range(n, &a, &b);
	if (!search(n, back ? a : b, back)) {
		n->msg = "Not found";
		beep();
	}
	n->want = -1;
	show_caret(n);
}

/* ---------------- editing ---------------- */

static void copy_sel(Note *n)
{
	int a, b;

	if (sel_range(n, &a, &b))
		clip_set(n->t + a, b - a);
}

static int cls(int c)		/* 2 word, 1 space, 0 other */
{
	if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	    c == '_' || c >= 128)
		return 2;
	return (c == ' ' || c == '\t') ? 1 : 0;
}

static int word_left(Note *n, int i)
{
	while (i > 0 && cls((unsigned char)n->t[i - 1]) != 2 && n->t[i - 1] != '\n')
		i--;
	if (i > 0 && n->t[i - 1] == '\n' && (i < 2 || cls((unsigned char)n->t[i - 2]) != 2))
		return i - 1;
	while (i > 0 && cls((unsigned char)n->t[i - 1]) == 2)
		i--;
	return i;
}

static int word_right(Note *n, int i)
{
	if (i < n->len && n->t[i] == '\n')
		return i + 1;
	while (i < n->len && cls((unsigned char)n->t[i]) == 2)
		i++;
	while (i < n->len && cls((unsigned char)n->t[i]) != 2 && n->t[i] != '\n')
		i++;
	return i;
}

/* where the line with offset i starts and ends (after its newline) */
static void line_bounds(Note *n, int i, int *s, int *e)
{
	const char *p;

	*s = n->ls[line_start_row(n, line_of(n, i))];
	p = memchr(n->t + i, '\n', n->len - i);
	*e = p ? p - n->t + 1 : n->len;
}

static void insert_time(Note *n)
{
	time_t t = time(0);
	struct tm *tm = localtime(&t);
	char buf[40];
	int a, b;

	sprintf(buf, "%d:%02d %s %d/%d/%04d", tm->tm_hour % 12 ? tm->tm_hour % 12 : 12,
		tm->tm_min, tm->tm_hour < 12 ? "AM" : "PM",
		tm->tm_mon + 1, tm->tm_mday, tm->tm_year + 1900);
	sel_range(n, &a, &b);
	replace(n, a, b, buf, strlen(buf), U_NONE);
}

/* the line (or the selection) once more, after itself */
static void duplicate(Note *n)
{
	int a, b, s, e, c = n->cur, an = n->anchor, k = 0, has = sel_range(n, &a, &b);
	char *p;

	if (has) {
		s = a;
		e = b;
	} else
		line_bounds(n, n->cur, &s, &e);
	p = malloc(e - s + 2);
	if (!p)
		return;
	if (!has && (e == s || n->t[e - 1] != '\n'))
		p[k++] = '\n';		/* the last line, with no newline: one first */
	memcpy(p + k, n->t + s, e - s);
	k += e - s;
	if (replace(n, e, e, p, k, U_NONE)) {
		n->cur = c;
		n->anchor = an;
	}
	free(p);
}

static void delete_lines(Note *n)
{
	int a, b, s, e, s2;

	sel_range(n, &a, &b);
	line_bounds(n, a, &s, &e);
	if (b > a)
		line_bounds(n, b - (b > a && n->t[b - 1] == '\n'), &s2, &e);
	if (e == n->len && s > 0 && (e == s || n->t[e - 1] != '\n'))
		s--;			/* the last line: the newline before it */
	replace(n, s, e, "", 0, U_NONE);
}

/* Enter: a newline, and the spaces the line starts with (auto indent) */
static void newline(Note *n, int a, int b)
{
	char buf[80];
	int s, e, k = 1;

	buf[0] = '\n';
	if (opt_indent) {
		line_bounds(n, a, &s, &e);
		while (s < a && k < (int)sizeof buf && (n->t[s] == ' ' || n->t[s] == '\t'))
			buf[k++] = n->t[s++];
	}
	replace(n, a, b, buf, k, U_NONE);
}

static int note_key(Note *n, int k)
{
	int a, b, l, rows, cols, has = sel_range(n, &a, &b), mv = -1, c;
	int shift = (k & K_SHIFT) != 0, base = k & ~K_SHIFT;
	char ch;
	const char *clip;

	view_size(n, &rows, &cols);
	switch (base) {
	case K_LEFT:
		mv = (has && !shift) ? a : (n->cur > 0 ? n->cur - 1 : 0);
		break;
	case K_RIGHT:
		mv = (has && !shift) ? b : (n->cur < n->len ? n->cur + 1 : n->len);
		break;
	case K_CTRL | K_LEFT:
		mv = word_left(n, n->cur);
		break;
	case K_CTRL | K_RIGHT:
		mv = word_right(n, n->cur);
		break;
	case K_UP: case K_DOWN: case K_PGUP: case K_PGDN:
		if (n->want < 0)
			n->want = col_of(n, n->cur);
		l = line_of(n, n->cur);
		l += (base == K_UP) ? -1 : (base == K_DOWN) ? 1 : (base == K_PGUP) ? -(rows - 1) : rows - 1;
		if (base == K_PGUP)
			n->top -= rows - 1;
		if (base == K_PGDN)
			n->top += rows - 1;
		if (l < 0) l = 0;
		if (l >= n->nls) l = n->nls - 1;
		c = n->want;
		n->cur = off_at(n, l, c);
		if (!shift)
			n->anchor = n->cur;
		n->want = c;
		goto moved;
	case K_HOME:
		/* the first thing on the row that isn't a space; again: the start */
		l = line_of(n, n->cur);
		for (mv = n->ls[l]; mv < row_last(n, l) && (n->t[mv] == ' ' || n->t[mv] == '\t'); mv++)
			;
		if (mv == n->cur)
			mv = n->ls[l];
		break;
	case K_END:
		mv = row_last(n, line_of(n, n->cur));
		break;
	case K_CTRL | K_HOME:
		mv = 0;
		break;
	case K_CTRL | K_END:
		mv = n->len;
		break;
	case K_CTRL | K_UP:
	case K_CTRL | K_DOWN:
		/* scroll a row, the caret staying where it is */
		n->top += (base == (K_CTRL | K_UP)) ? -1 : 1;
		update_scroll(n);
		refresh(n);
		return 1;
	}
	if (mv >= 0) {
		n->cur = mv;
		if (!shift)
			n->anchor = mv;
		n->want = -1;
		goto moved;
	}
	if (k == CTRL('c')) {
		copy_sel(n);
		return 1;
	}
	if (k == CTRL('a')) {
		n->anchor = 0;
		n->cur = n->len;
		goto moved;
	}
	if (k == K_INS) {
		n->ovr = !n->ovr;
		n->st_ver = -1;
		status_update(n);
		return 1;
	}
	if (!(k == K_BS || k == K_DEL || k == (K_CTRL | K_DEL) || k == CTRL('x') || k == CTRL('v') ||
	      k == K_ENTER || k == K_TAB || (k >= 32 && k < 256 && k != 127)))
		return 0;
	if (n->readonly) {
		beep();
		return 1;
	}
	switch (k) {
	case K_BS:
		if (has)
			replace(n, a, b, "", 0, U_NONE);
		else if (n->cur > 0)
			replace(n, n->cur - 1, n->cur, "", 0, U_BACK);
		break;
	case K_DEL:
		if (has)
			replace(n, a, b, "", 0, U_NONE);
		else if (n->cur < n->len)
			replace(n, n->cur, n->cur + 1, "", 0, U_FWD);
		break;
	case K_CTRL | K_DEL:
		replace(n, a, has ? b : word_right(n, n->cur), "", 0, U_NONE);
		break;
	case CTRL('x'):
		copy_sel(n);
		if (has)
			replace(n, a, b, "", 0, U_NONE);
		break;
	case CTRL('v'):
		clip = clip_get(&c);
		if (clip)
			replace(n, a, b, clip, c, U_NONE);
		break;
	case K_ENTER:
		newline(n, a, b);
		break;
	default:
		ch = (k == K_TAB) ? '\t' : k;
		if (n->ovr && !has && n->cur < n->len && n->t[n->cur] != '\n')
			replace(n, n->cur, n->cur + 1, &ch, 1, U_NONE);
		else
			replace(n, a, b, &ch, 1, has ? U_NONE : U_TYPE);
		break;
	}
	n->want = -1;
moved:
	after_edit(n);
	return 1;
}

/* after any change of the text or the caret */
static void after_edit(Note *n)
{
	n->caret = 1;
	n->view->timer_left = n->view->timer;
	show_caret(n);
	set_title(n);
}

/* a word (double click) */
static void select_word(Note *n, int i)
{
	int s, e, k;

	if (i >= n->len || n->t[i] == '\n') {
		if (i == 0 || n->t[i - 1] == '\n')
			return;
		i--;
	}
	k = cls((unsigned char)n->t[i]);
	for (s = i; s > 0 && n->t[s - 1] != '\n' && cls((unsigned char)n->t[s - 1]) == k; s--)
		;
	for (e = i; e < n->len && n->t[e] != '\n' && cls((unsigned char)n->t[e]) == k; e++)
		;
	n->anchor = s;
	n->cur = e;
}

static void set_menu_flags(Note *n)
{
	MenuItem *lists[2] = { edit_items, ctx_items };
	int counts[2] = { COUNT(edit_items), COUNT(ctx_items) };
	int a, b, sel = sel_range(n, &a, &b), i, k, f, cl;

	clip_get(&cl);
	for (k = 0; k < 2; k++)
		for (i = 0; i < counts[k]; i++) {
			MenuItem *it = &lists[k][i];
			f = 0;
			switch (it->id) {
			case NM_UNDO: f = n->ucur > 0 && !n->readonly ? 0 : MF_GRAY; break;
			case NM_REDO: f = n->ucur < n->nundo && !n->readonly ? 0 : MF_GRAY; break;
			case NM_CUT: case NM_DELETE: f = sel && !n->readonly ? 0 : MF_GRAY; break;
			case NM_COPY: f = sel ? 0 : MF_GRAY; break;
			case NM_PASTE: f = cl && !n->readonly ? 0 : MF_GRAY; break;
			case NM_DUP: case NM_DELLINE: case NM_TIME: f = n->readonly ? MF_GRAY : 0; break;
			}
			it->flags = f;
		}
	search_items[1].flags = search_items[2].flags = n->find[0] ? 0 : MF_GRAY;
	search_items[3].flags = n->readonly ? MF_GRAY : 0;
	view_items[0].flags = opt_numbers ? MF_CHECK : 0;
	view_items[1].flags = opt_status ? MF_CHECK : 0;
	view_items[2].flags = doc_items[0].flags = opt_wrap ? MF_CHECK : 0;
	doc_items[1].flags = opt_indent ? MF_CHECK : 0;
	doc_items[3].flags = tab_size == 2 ? MF_CHECK : 0;
	doc_items[4].flags = tab_size == 4 ? MF_CHECK : 0;
	doc_items[5].flags = tab_size == 8 ? MF_CHECK : 0;
}

static int view_proc(Win *w, int msg, int a, int b)
{
	Note *n = w->data;
	int s, e;

	switch (msg) {
	case M_PAINT:
		return note_paint(n);
	case M_TIMER:
		n->caret = !n->caret;
		refresh(n);
		return 1;
	case M_FOCUS:
		n->caret = 1;
		set_timer(w, a ? 30 : 0);
		refresh(n);
		return 1;
	case M_ACTIVATE:
		return 1;		/* (the window's M_ACTIVATE sees to the caret) */
	case M_SIZE:
		if (geometry(n))
			relines(n);
		n->sig_ok = 0;
		update_scroll(n);
		return 1;
	case M_CURSOR:
		return PTR_IBEAM;
	case M_LDOWN:
	case M_LDBL:
		n->cur = offset_at_point(n, a, b);
		if (msg == M_LDBL) {
			select_word(n, n->cur);
			n->dbl_at = hw_frames();
			n->dbl_x = a;
			n->dbl_y = b;
		} else if (hw_frames() - n->dbl_at < (unsigned long)dbl_time &&
			   abs(a - n->dbl_x) < 6 && abs(b - n->dbl_y) < 6) {
			/* a third click: the line */
			line_bounds(n, n->cur, &s, &e);
			n->anchor = s;
			n->cur = e;
			n->dbl_at = 0;
		} else
			n->anchor = n->cur;
		n->dragging = (msg == M_LDOWN);
		n->want = -1;
		n->caret = 1;
		refresh(n);
		return 1;
	case M_MOVE:
		if (n->dragging) {
			int old = n->cur;
			n->cur = offset_at_point(n, a, b);
			if (n->cur != old)
				show_caret(n);
		}
		return 1;
	case M_LUP:
		n->dragging = 0;
		return 1;
	case M_RDOWN:
		{
			Rect cs;
			int id;
			win_client_screen(w, &cs);
			set_menu_flags(n);
			id = popup_menu(n->frame, &ctx_menu, cs.l + a, cs.t + b);
			if (id)
				send(n->frame, M_COMMAND, id, 0);
		}
		return 1;
	case M_VSCROLL:
	case M_HSCROLL:
		{
			int rows, cols, *p = (msg == M_VSCROLL) ? &n->top : &n->left;
			int page;
			view_size(n, &rows, &cols);
			page = (msg == M_VSCROLL) ? rows : cols;
			switch (a) {
			case SB_LINEUP: (*p)--; break;
			case SB_LINEDOWN: (*p)++; break;
			case SB_PAGEUP: *p -= page; break;
			case SB_PAGEDOWN: *p += page; break;
			case SB_THUMB: *p = b; break;
			}
			if (*p > ((msg == M_VSCROLL) ? w->vmax : w->hmax))
				*p = (msg == M_VSCROLL) ? w->vmax : w->hmax;
			if (*p < 0)
				*p = 0;
			update_scroll(n);
			refresh(n);
		}
		return 1;
	case M_KEY:
		return note_key(n, a);
	case M_DESTROY:
		return 1;		/* (the frame frees it all) */
	}
	return def_proc(w, msg, a, b);
}

/* ---------------- the window ---------------- */

#define ID_FINDTEXT	200
#define ID_FINDPREV	201
#define ID_FINDNEXT	202
#define ID_FINDCASE	203
#define ID_FINDCLOSE	204

static int view_h(Note *n)
{
	Rect c;
	int h;

	win_client(n->frame, &c);
	h = c.b - (opt_status ? STATUS_H : 0) - (n->find_open ? FIND_H : 0);
	return h < NP_LINE_H ? NP_LINE_H : h;
}

static void note_layout(Note *n)
{
	Rect c;
	int h = view_h(n), y = h + 2, x, ew;

	win_client(n->frame, &c);
	win_move(n->view, 0, 0, c.r, h);
	if (!n->fb[0])
		return;
	ew = c.r - 138;
	if (ew < 30)
		ew = 30;
	win_move(n->fb[0], 3, y, ew, 13);
	x = 3 + ew + 3;
	win_move(n->fb[1], x, y, 14, 13);
	win_move(n->fb[2], x + 16, y, 14, 13);
	win_move(n->fb[3], x + 34, y + 1, 78, 11);
	win_move(n->fb[4], c.r - 17, y, 14, 13);
}

static void find_bar(Note *n, int open)
{
	int i, a, b;

	if (open && !n->fb[0]) {
		Win *f = n->frame;
		n->fb[0] = ctl_edit(f, 0, 0, 10, 13, n->find, ID_FINDTEXT);
		n->fb[1] = ctl_button(f, 0, 0, 14, 13, "", ID_FINDPREV, 0);
		n->fb[1]->icon = small_prev;
		n->fb[2] = ctl_button(f, 0, 0, 14, 13, "", ID_FINDNEXT, 0);
		n->fb[2]->icon = small_next;
		n->fb[3] = ctl_check(f, 0, 0, 60, 11, "Match case", ID_FINDCASE, 0);
		n->fb[4] = ctl_button(f, 0, 0, 14, 13, "", ID_FINDCLOSE, 0);
		n->fb[4]->icon = small_close;
	} else if (n->fb[0] && open != n->find_open)
		for (i = 0; i < 5; i++)
			win_show(n->fb[i], open);
	n->find_open = open;
	note_layout(n);
	invalidate(n->frame);
	if (open) {
		/* the selection, if it is a few words, is what to find */
		if (sel_range(n, &a, &b) && b - a < (int)sizeof n->find && !memchr(n->t + a, '\n', b - a)) {
			memcpy(n->find, n->t + a, b - a);
			n->find[b - a] = 0;
		}
		edit_set(n->fb[0], n->find);
		check_set(n->fb[3], n->match_case);
		win_set_focus(n->fb[0]);
	} else
		win_set_focus(n->view);
}

/* ---------------- Find and Replace, Go to Line ---------------- */

#define ID_RFIND	300
#define ID_RREPL	301
#define ID_RALL		302
#define ID_RCASE	303

typedef struct {
	Note *n;
	Win *find, *repl, *mcase, *info;
} ReplDlg;

static int replace_all(Note *n)
{
	int fl = strlen(n->find), rl = strlen(n->repl), i, cnt = 0, first = -1, end = 0, size, k;
	char *out;

	if (!fl)
		return 0;
	for (i = 0; i + fl <= n->len; )
		if (match_at(n, i, n->find, fl)) {
			if (first < 0)
				first = i;
			cnt++;
			i += fl;
			end = i;
		} else
			i++;
	if (!cnt)
		return 0;
	size = end - first + cnt * (rl - fl);
	out = malloc(size + 1);
	if (!out) {
		beep();
		return 0;
	}
	for (i = first, k = 0; i < end; )
		if (match_at(n, i, n->find, fl)) {
			memcpy(out + k, n->repl, rl);
			k += rl;
			i += fl;
		} else
			out[k++] = n->t[i++];
	if (!replace(n, first, end, out, size, U_NONE))
		cnt = 0;
	free(out);
	return cnt;
}

static int repl_proc(Win *w, int msg, int a, int b)
{
	ReplDlg *d = w->data;
	Note *n = d->n;
	int s, e, k;
	char buf[40];

	if (msg != M_COMMAND || (a != ID_RFIND && a != ID_RREPL && a != ID_RALL))
		return def_proc(w, msg, a, b);
	strncpy(n->find, edit_text(d->find), sizeof n->find - 1);
	strncpy(n->repl, edit_text(d->repl), sizeof n->repl - 1);
	n->match_case = check_get(d->mcase);
	if (n->fb[0]) {
		edit_set(n->fb[0], n->find);
		check_set(n->fb[3], n->match_case);
	}
	buf[0] = 0;
	if (a == ID_RALL) {
		k = replace_all(n);
		sprintf(buf, k ? "Replaced %d." : "Not found.", k);
	} else {
		if (a == ID_RREPL && sel_range(n, &s, &e) && e - s == (int)strlen(n->find) &&
		    match_at(n, s, n->find, e - s))
			replace(n, s, e, n->repl, strlen(n->repl), U_NONE);
		sel_range(n, &s, &e);
		if (!search(n, e, 0))
			strcpy(buf, "Not found.");
	}
	win_set_text(d->info, buf);
	invalidate(d->info);
	n->want = -1;
	after_edit(n);
	return 1;
}

static void replace_dialog(Note *n)
{
	ReplDlg d;
	Win *dlg;

	if (n->readonly) {
		beep();
		return;
	}
	d.n = n;
	dlg = dialog_create(n->frame, 224, 76, "Find and Replace", repl_proc, &d);
	ctl_label(dlg, 6, 6, 60, 10, "Find:");
	d.find = ctl_edit(dlg, 72, 4, 146, 13, n->find, 100);
	ctl_label(dlg, 6, 22, 64, 10, "Replace with:");
	d.repl = ctl_edit(dlg, 72, 20, 146, 13, n->repl, 101);
	d.mcase = ctl_check(dlg, 6, 38, 70, 11, "Match case", ID_RCASE, 0);
	check_set(d.mcase, n->match_case);
	d.info = ctl_label(dlg, 84, 39, 134, 10, "");
	ctl_button(dlg, 6, 56, 58, 14, "Replace All", ID_RALL, 0);
	ctl_button(dlg, 70, 56, 46, 14, "Replace", ID_RREPL, 0);
	ctl_button(dlg, 122, 56, 46, 14, "Find", ID_RFIND, 1);
	ctl_button(dlg, 174, 56, 44, 14, "Close", ID_CANCEL, 0);
	win_set_focus(d.find);
	dialog_run(dlg);
}

static void goto_line(Note *n)
{
	char buf[16], prompt[40];
	int k, r;

	sprintf(prompt, "Line number (1 - %d):", n->nlog);
	sprintf(buf, "%d", logical_line(n, line_of(n, n->cur)) + 1);
	if (!input_box(n->frame, "Go to Line", prompt, buf, sizeof buf))
		return;
	k = atoi(buf) - 1;
	if (k < 0)
		k = 0;
	for (r = 0; r < n->nls; r++)
		if (STARTS_LINE(n, r) && k-- == 0)
			break;
	if (r >= n->nls)
		r = n->nls - 1;
	n->cur = n->anchor = n->ls[line_start_row(n, r)];
	n->want = -1;
	after_edit(n);
}

/* ---------------- settings ---------------- */

/* the settings changed: every window shows them */
static void apply_settings(void)
{
	Win *w;
	Note *n;

	for (w = root->child; w; w = w->next) {
		if (w->proc != frame_proc || w->dead)
			continue;
		n = w->data;
		if (opt_wrap)
			n->view->style &= ~S_HSCROLL;
		else
			n->view->style |= S_HSCROLL;
		n->gx = -1;		/* (so it's worked out again) */
		note_layout(n);
		geometry(n);
		relines(n);
		n->sig_ok = 0;
		n->st_ver = -1;
		invalidate(w);
		show_caret(n);
	}
}

/* ---------------- the frame ---------------- */

static void quit_all(void)
{
	Win *list[32], *w;
	int k = 0, i;

	for (w = root->child; w && k < 32; w = w->next)
		if (w->proc == frame_proc && !w->dead)
			list[k++] = w;
	for (i = 0; i < k; i++) {
		if (list[i]->dead)
			continue;
		send(list[i], M_CLOSE, 0, 0);
		if (!list[i]->dead)
			return;		/* (cancelled) */
	}
}

static int frame_proc(Win *w, int msg, int a, int b)
{
	Note *n = w->data;
	Rect c;
	char path[PATH_LEN];
	int i, h;

	if (!n->view && msg != M_DESTROY)
		return def_proc(w, msg, a, b);	/* (being made) */
	switch (msg) {
	case M_PAINT:
		win_client(w, &c);
		h = view_h(n);
		if (n->find_open)
			hline(0, c.r, h, C_LINE);
		if (opt_status) {
			hline(0, c.r, c.b - STATUS_H, C_LINE);
			text(4, c.b - STATUS_H + 2, n->st_l, C_SILVER, F_UI);
			text(c.r - 4 - text_w(n->st_r, F_UI), c.b - STATUS_H + 2, n->st_r, C_SILVER, F_UI);
		}
		return 1;
	case M_SIZE:
		note_layout(n);
		return 1;
	case M_TIMER:
		status_show(n);
		return 1;
	case M_ACTIVATE:
		set_timer(n->view, a && w->focus == n->view ? 30 : 0);
		n->caret = 1;
		refresh(n);
		return 1;
	case M_INITMENU:
		set_menu_flags(n);
		return 1;
	case M_KEY:
		for (i = 0; i < COUNT(keymap); i++)
			if (keymap[i].key == a) {
				send(w, M_COMMAND, keymap[i].cmd, 0);
				return 1;
			}
		if (n->find_open && (a == K_ESC || (a == K_ENTER && w->focus == n->fb[0]))) {
			if (a == K_ESC)
				find_bar(n, 0);
			else
				find_next(n, 0);
			return 1;
		}
		if ((a == K_TAB || a == (K_SHIFT | K_TAB)) && w->focus != n->view) {
			win_set_focus(n->view);
			return 1;
		}
		return 0;
	case M_COMMAND:
		switch (a) {
		case ID_FINDTEXT:
			if (b == N_CHANGE) {
				/* find as it is typed: from the start of the selection */
				int s, e;
				strncpy(n->find, edit_text(n->fb[0]), sizeof n->find - 1);
				sel_range(n, &s, &e);
				if (n->find[0] && !search(n, s, 0)) {
					n->msg = "Not found";
					n->anchor = n->cur = s;
				}
				show_caret(n);
			}
			return 1;
		case ID_FINDPREV:
		case ID_FINDNEXT:
			find_next(n, a == ID_FINDPREV);
			return 1;
		case ID_FINDCASE:
			n->match_case = check_get(n->fb[3]);
			return 1;
		case ID_FINDCLOSE:
			find_bar(n, 0);
			return 1;
		case NM_NEW:
			app_notepad(0);
			return 1;
		case NM_OPEN:
			strcpy(path, n->path[0] ? n->path : "/etc/");
			if (file_dialog(w, "Open", path, 0)) {
				if (!n->path[0] && !n->len && !n->readonly)
					load(n, path);	/* (into this window, if it's empty) */
				else
					app_notepad(path);
			}
			return 1;
		case NM_SAVE: save(n, 0); return 1;
		case NM_SAVEAS: save(n, 1); return 1;
		case NM_CLOSE: send(w, M_CLOSE, 0, 0); return 1;
		case NM_QUIT: quit_all(); return 1;
		case NM_UNDO: undo_step(n, 0); after_edit(n); return 1;
		case NM_REDO: undo_step(n, 1); after_edit(n); return 1;
		case NM_CUT: note_key(n, CTRL('x')); return 1;
		case NM_COPY: note_key(n, CTRL('c')); return 1;
		case NM_PASTE: note_key(n, CTRL('v')); return 1;
		case NM_DELETE: note_key(n, K_DEL); return 1;
		case NM_SELALL: note_key(n, CTRL('a')); return 1;
		case NM_DUP:
		case NM_DELLINE:
		case NM_TIME:
			if (n->readonly) {
				beep();
				return 1;
			}
			if (a == NM_DUP)
				duplicate(n);
			else if (a == NM_DELLINE)
				delete_lines(n);
			else
				insert_time(n);
			n->want = -1;
			after_edit(n);
			return 1;
		case NM_FIND: find_bar(n, 1); return 1;
		case NM_FINDNEXT: find_next(n, 0); return 1;
		case NM_FINDPREV: find_next(n, 1); return 1;
		case NM_REPLACE: replace_dialog(n); return 1;
		case NM_GOTO: goto_line(n); return 1;
		case NM_NUMBERS: opt_numbers = !opt_numbers; apply_settings(); return 1;
		case NM_STATUS: opt_status = !opt_status; apply_settings(); return 1;
		case NM_WRAP: opt_wrap = !opt_wrap; apply_settings(); return 1;
		case NM_INDENT: opt_indent = !opt_indent; return 1;
		case NM_TAB2: tab_size = 2; apply_settings(); return 1;
		case NM_TAB4: tab_size = 4; apply_settings(); return 1;
		case NM_TAB8: tab_size = 8; apply_settings(); return 1;
		case NM_ABOUT:
			msgbox(w, "About Text Editor", "Text Editor\n\nA plain text editor.", MB_OK | MB_INFO);
			return 1;
		}
		break;
	case M_CLOSE:
		if (ask_save(n))
			win_destroy(w);
		return 1;
	case M_DESTROY:
		undo_clear(n);
		free(n->t);
		free(n->ls);
		free(n);
		return 1;
	}
	return def_proc(w, msg, a, b);
}

static int next_x = 20, next_y = 12;

static Win *new_note(void)
{
	Note *n = calloc(1, sizeof *n);
	Win *w;

	if (!n)
		return 0;
	n->cap = 1024;
	n->t = malloc(n->cap);
	n->lscap = 64;
	n->ls = malloc(n->lscap * sizeof *n->ls);
	if (!n->t || !n->ls) {
		free(n->t);
		free(n->ls);
		free(n);
		return 0;
	}
	n->want = -1;
	n->caret = 1;
	n->nlog = 1;
	n->st_cur = -1;
	set_name(n, "");
	w = win_create(root, next_x, next_y, 250, 150, S_OVERLAPPED, "Untitled - Text Editor", frame_proc, n);
	next_x = (next_x + 12) % 60;
	next_y = (next_y + 12) % 40;
	w->menu = &np_bar;
	w->icon = icon_notepad;
	n->frame = w;
	n->view = win_create(w, 0, 0, 10, 10,
			     S_CHILD | S_TABSTOP | S_VSCROLL | (opt_wrap ? 0 : S_HSCROLL), 0, view_proc, n);
	n->view->bg = C_BLACK;
	note_layout(n);
	geometry(n);
	relines(n);
	update_scroll(n);
	win_set_focus(n->view);
	set_timer(n->view, 30);
	set_title(n);
	return w;
}

void app_notepad(const char *file)
{
	Win *w = new_note();

	if (w && file)
		load(w->data, file);
}

void app_notepad_text(const char *title, const char *text)
{
	Win *w = new_note();
	Note *n;
	Rect wa;
	int len = strlen(text);
	char *buf;

	if (!w)
		return;
	n = w->data;
	buf = malloc(len + 1);
	if (buf) {
		memcpy(buf, text, len);
		set_text(n, buf, len, len + 1);
	}
	n->readonly = 1;
	strncpy(n->name, title, sizeof n->name - 1);
	set_title(n);
	work_area(&wa);
	win_move(w, 8, 6, wa.r - 16 > 300 ? 300 : wa.r - 16, wa.b - 12);
	update_scroll(n);
	refresh(n);
}
