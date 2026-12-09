/*
 * term.c -- Terminal: the shell (/bin/sh) in a window
 *
 * The shell runs on a pseudo-terminal (/dev/ptyp0 - 7 and /dev/ttyp0 -
 * 7): what it writes is read here a few times a frame and interpreted as
 * a VT102 would (the same escape sequences as the console, see
 * genesis_term.c in the kernel, plus colours); keys are sent to it as a
 * VT102 keyboard sends them. The window's size is the terminal's: when
 * it changes, the kernel tells the programs (TIOCSWINSZ, SIGWINCH).
 *
 * Lines that scroll off the top are kept (SBMAX of them) and shown with
 * the scroll bar or Shift+PgUp / PgDn. Dragging the mouse selects text; the right
 * button gives Copy and Paste (also Ctrl+Shift+C and Ctrl+Shift+V).
 */
#ifdef HOST
#define _GNU_SOURCE		/* (posix_openpt) */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <termios.h>
#include <sys/ioctl.h>
#undef CTRL			/* (win.h has its own) */
#include "win.h"
#include "art.h"

#define CW	FIXED_W		/* a character cell */
#define CH	FONT_H
#define LPAD	2		/* (left; at the top there is none: see flush) */
#define MAXC	60		/* at most (the screen is 320 pixels) */
#define MAXR	28
#define SBMAX	200		/* lines kept above the screen */
#define NL	(SBMAX + MAXR)	/* the ring of lines */

/* a cell: the character, and its colours: the foreground in the low
 * nibble, the background in the high one; 0 - 7 are the ANSI colours,
 * 8 the usual text colour, 9 the usual background */
typedef struct { unsigned char ch, at; } Cell;
#define AT_DEFAULT	0x98
#define SWAP(a)		((unsigned char)(((a) >> 4) | ((a) << 4)))

static const signed char fg_color[10] = {
	C_GRAY, C_RED, C_GREEN, C_YELLOW, C_BLUE, C_PURPLE, C_TEAL, C_WHITE, C_WHITE, C_BLACK
};
static const signed char bg_color[10] = {
	C_BLACK, C_RED, C_GREEN, C_YELLOW, C_BLUE, C_PURPLE, C_TEAL, C_SILVER, C_WHITE, C_BLACK
};

/* the escape sequence parser */
enum { S_NORMAL, S_ESC, S_CSI, S_SKIP1 };
#define NPAR	8

typedef struct {
	Win *w;
	int fd, pid;
	int cols, rows;
	Cell (*ln)[MAXC];	/* NL lines */
	int head;		/* the ring index of the screen's top line */
	int nsb;		/* lines kept above it */
	long seq0;		/* the screen's top line's number (from the start) */
	int view;		/* lines scrolled back (0: the screen) */
	/* the terminal */
	int cx, cy, wrapnext;
	int top, bot;		/* the scroll region (inclusive) */
	char autowrap, insert, cursor_shown, app_cursor;
	unsigned char at;	/* for new characters (before reverse) */
	char rev;
	int sx, sy;		/* saved cursor */
	unsigned char sat;
	char srev;
	char state, priv, inter;
	int par[NPAR], npar;
	/* drawing what changed */
	unsigned char dirty[MAXR];
	int scrolled;		/* whole lines the screen moved up since */
	int ocx, ocy;		/* where the cursor was drawn */
	char focused;
	int idle;		/* ticks with nothing to read */
	/* the selection: line numbers (seq) and columns; a0 == a1: none */
	long sl0, sl1;
	int sc0, sc1;
	char selecting, has_sel;
	long anchor_l;
	int anchor_c;
} Term;

static int nterms;

/* ---------------- the lines ---------------- */

/* line i of the screen (negative: above it) */
static Cell *tline(Term *t, int i)
{
	i += t->head;
	while (i < 0)
		i += NL;
	while (i >= NL)
		i -= NL;
	return t->ln[i];
}

static void blank(Cell *c, int n)
{
	while (n-- > 0) {
		c->ch = ' ';
		c->at = AT_DEFAULT;
		c++;
	}
}

static void mark(Term *t, int r)
{
	if (r >= 0 && r < t->rows)
		t->dirty[r] = 1;
}

static void mark_all(Term *t)
{
	memset(t->dirty, 1, sizeof t->dirty);
}

/* the region top - bot up n lines; with the whole screen, the top line
 * goes into what is kept */
static void scroll_up(Term *t, int top, int bot, int n)
{
	int i;

	if (n > bot - top + 1)
		n = bot - top + 1;
	if (n <= 0)
		return;
	if (top == 0 && bot == t->rows - 1) {
		for (i = 0; i < n; i++) {
			if (++t->head >= NL)
				t->head -= NL;
			t->seq0++;
			if (t->nsb < SBMAX)
				t->nsb++;
			blank(tline(t, t->rows - 1), MAXC);
			if (t->view) {
				/* (looking back: what is shown stays put) */
				if (t->view < t->nsb)
					t->view++;
			} else {
				memmove(t->dirty, t->dirty + 1, t->rows - 1);
				t->scrolled++;
			}
			t->dirty[t->rows - 1] = 1;
		}
		return;
	}
	for (i = top; i <= bot; i++) {
		if (i + n <= bot)
			memcpy(tline(t, i), tline(t, i + n), sizeof(Cell) * MAXC);
		else
			blank(tline(t, i), MAXC);
		mark(t, i);
	}
}

static void scroll_down(Term *t, int top, int bot, int n)
{
	int i;

	if (n > bot - top + 1)
		n = bot - top + 1;
	for (i = bot; i >= top; i--) {
		if (i - n >= top)
			memcpy(tline(t, i), tline(t, i - n), sizeof(Cell) * MAXC);
		else
			blank(tline(t, i), MAXC);
		mark(t, i);
	}
}

static void erase(Term *t, int r, int from, int to)
{
	if (r < 0 || r >= t->rows)
		return;
	if (to > MAXC)
		to = MAXC;
	if (from < 0)
		from = 0;
	if (from < to)
		blank(tline(t, r) + from, to - from);
	mark(t, r);
}

static void linefeed(Term *t)
{
	if (t->cy == t->bot)
		scroll_up(t, t->top, t->bot, 1);
	else if (t->cy < t->rows - 1)
		t->cy++;
}

static void reverse_index(Term *t)
{
	if (t->cy == t->top)
		scroll_down(t, t->top, t->bot, 1);
	else if (t->cy > 0)
		t->cy--;
}

static void put_char(Term *t, int c)
{
	Cell *l;

	if (t->wrapnext) {
		t->wrapnext = 0;
		t->cx = 0;
		linefeed(t);
	}
	l = tline(t, t->cy);
	if (t->insert && t->cx < t->cols - 1) {
		memmove(l + t->cx + 1, l + t->cx, sizeof(Cell) * (t->cols - t->cx - 1));
	}
	l[t->cx].ch = c;
	l[t->cx].at = t->rev ? SWAP(t->at) : t->at;
	mark(t, t->cy);
	if (t->cx < t->cols - 1)
		t->cx++;
	else if (t->autowrap)
		t->wrapnext = 1;
}

static void reset(Term *t)
{
	int i;

	t->cx = t->cy = t->wrapnext = 0;
	t->top = 0;
	t->bot = t->rows - 1;
	t->autowrap = 1;
	t->insert = 0;
	t->cursor_shown = 1;
	t->app_cursor = 0;
	t->at = AT_DEFAULT;
	t->rev = 0;
	t->sx = t->sy = 0;
	t->sat = AT_DEFAULT;
	t->srev = 0;
	t->state = S_NORMAL;
	for (i = 0; i < t->rows; i++)
		erase(t, i, 0, MAXC);
}

/* ---------------- the escape sequences ---------------- */

static void send_bytes(Term *t, const char *s, int n)
{
	if (t->fd >= 0 && n > 0)
		if (write(t->fd, s, n) < 0)
			;			/* (full: the shell is busy; lost) */
}

static void send_str(Term *t, const char *s)
{
	send_bytes(t, s, strlen(s));
}

static int P(Term *t, int i, int def)
{
	return (i < t->npar && t->par[i]) ? t->par[i] : def;
}

static void clamp(Term *t)
{
	if (t->cx < 0)
		t->cx = 0;
	if (t->cx > t->cols - 1)
		t->cx = t->cols - 1;
	if (t->cy < 0)
		t->cy = 0;
	if (t->cy > t->rows - 1)
		t->cy = t->rows - 1;
}

static void sgr(Term *t)
{
	int i, p;

	if (!t->npar) {
		t->at = AT_DEFAULT;
		t->rev = 0;
		return;
	}
	for (i = 0; i < t->npar; i++) {
		p = t->par[i];
		if (p == 0) {
			t->at = AT_DEFAULT;
			t->rev = 0;
		} else if (p == 7)
			t->rev = 1;
		else if (p == 27)
			t->rev = 0;
		else if (p >= 30 && p <= 37)
			t->at = (t->at & 0xF0) | (p - 30);
		else if (p == 39)
			t->at = (t->at & 0xF0) | 8;
		else if (p >= 40 && p <= 47)
			t->at = (t->at & 0x0F) | ((p - 40) << 4);
		else if (p == 49)
			t->at = (t->at & 0x0F) | 0x90;
		/* (bold, underline, blinking ...: shown as they are) */
	}
}

static void do_csi(Term *t, int f)
{
	Cell *l;
	char tmp[32];
	int n, i, lim;

	t->wrapnext = 0;
	if (t->priv == '?') {
		if (f == 'h' || f == 'l')
			for (i = 0; i < t->npar; i++)
				switch (t->par[i]) {
				case 1: t->app_cursor = f == 'h'; break;
				case 7: t->autowrap = f == 'h'; break;
				case 25: t->cursor_shown = f == 'h'; break;
				}
		return;
	}
	if (t->priv || t->inter)
		return;
	switch (f) {
	case 'A':				/* cursor up */
	case 'F':
		lim = t->cy >= t->top ? t->top : 0;
		t->cy -= P(t, 0, 1);
		if (t->cy < lim)
			t->cy = lim;
		if (f == 'F')
			t->cx = 0;
		break;
	case 'B':				/* cursor down */
	case 'e':
	case 'E':
		lim = t->cy <= t->bot ? t->bot : t->rows - 1;
		t->cy += P(t, 0, 1);
		if (t->cy > lim)
			t->cy = lim;
		if (f == 'E')
			t->cx = 0;
		break;
	case 'C':				/* cursor right */
	case 'a':
		t->cx += P(t, 0, 1);
		break;
	case 'D':				/* cursor left */
		t->cx -= P(t, 0, 1);
		break;
	case 'G':				/* to a column */
	case '`':
		t->cx = P(t, 0, 1) - 1;
		break;
	case 'd':				/* to a row */
		t->cy = P(t, 0, 1) - 1;
		break;
	case 'H':				/* to row;column */
	case 'f':
		t->cy = P(t, 0, 1) - 1;
		t->cx = P(t, 1, 1) - 1;
		break;
	case 'J':				/* erase in the screen */
		n = t->npar ? t->par[0] : 0;
		if (n == 0) {
			erase(t, t->cy, t->cx, MAXC);
			for (i = t->cy + 1; i < t->rows; i++)
				erase(t, i, 0, MAXC);
		} else if (n == 1) {
			for (i = 0; i < t->cy; i++)
				erase(t, i, 0, MAXC);
			erase(t, t->cy, 0, t->cx + 1);
		} else
			for (i = 0; i < t->rows; i++)
				erase(t, i, 0, MAXC);
		break;
	case 'K':				/* erase in the line */
		n = t->npar ? t->par[0] : 0;
		if (n == 0)
			erase(t, t->cy, t->cx, MAXC);
		else if (n == 1)
			erase(t, t->cy, 0, t->cx + 1);
		else
			erase(t, t->cy, 0, MAXC);
		break;
	case 'L':				/* insert lines */
		if (t->cy >= t->top && t->cy <= t->bot) {
			scroll_down(t, t->cy, t->bot, P(t, 0, 1));
			t->cx = 0;
		}
		break;
	case 'M':				/* delete lines */
		if (t->cy >= t->top && t->cy <= t->bot) {
			scroll_up(t, t->cy, t->bot, P(t, 0, 1));
			t->cx = 0;
		}
		break;
	case '@':				/* insert blanks */
		n = P(t, 0, 1);
		if (n > t->cols - t->cx)
			n = t->cols - t->cx;
		l = tline(t, t->cy);
		memmove(l + t->cx + n, l + t->cx, sizeof(Cell) * (t->cols - t->cx - n));
		blank(l + t->cx, n);
		mark(t, t->cy);
		break;
	case 'P':				/* delete characters */
		n = P(t, 0, 1);
		if (n > t->cols - t->cx)
			n = t->cols - t->cx;
		l = tline(t, t->cy);
		memmove(l + t->cx, l + t->cx + n, sizeof(Cell) * (t->cols - t->cx - n));
		blank(l + t->cols - n, n);
		mark(t, t->cy);
		break;
	case 'X':				/* erase characters */
		erase(t, t->cy, t->cx, t->cx + P(t, 0, 1));
		break;
	case 'S':
		scroll_up(t, t->top, t->bot, P(t, 0, 1));
		break;
	case 'T':
		scroll_down(t, t->top, t->bot, P(t, 0, 1));
		break;
	case 'r':				/* the scroll region */
		i = P(t, 0, 1) - 1;
		n = P(t, 1, t->rows) - 1;
		if (i >= 0 && i < n && n < t->rows) {
			t->top = i;
			t->bot = n;
		}
		t->cx = t->cy = 0;
		break;
	case 'h':
	case 'l':
		for (i = 0; i < t->npar; i++)
			if (t->par[i] == 4)
				t->insert = f == 'h';
		break;
	case 'n':				/* status, where the cursor is */
		if (P(t, 0, 0) == 5)
			send_str(t, "\033[0n");
		else if (P(t, 0, 0) == 6) {
			sprintf(tmp, "\033[%d;%dR", t->cy + 1, t->cx + 1);
			send_str(t, tmp);
		}
		break;
	case 'c':				/* what it is: a VT102 */
		if (P(t, 0, 0) == 0)
			send_str(t, "\033[?6c");
		break;
	case 's':
		t->sx = t->cx;
		t->sy = t->cy;
		t->sat = t->at;
		t->srev = t->rev;
		break;
	case 'u':
		t->cx = t->sx;
		t->cy = t->sy;
		t->at = t->sat;
		t->rev = t->srev;
		break;
	case 'm':
		sgr(t);
		break;
	}
	clamp(t);
}

static void term_byte(Term *t, int c)
{
	if (c < 0x20 || c == 0x7F) {
		switch (c) {
		case 0x07:
			if (t->state == S_NORMAL)
				beep();
			break;
		case 0x08:
			t->wrapnext = 0;
			if (t->cx > 0)
				t->cx--;
			break;
		case 0x09:
			t->wrapnext = 0;
			t->cx = (t->cx + 8) & ~7;
			if (t->cx > t->cols - 1)
				t->cx = t->cols - 1;
			break;
		case 0x0A:
		case 0x0B:
		case 0x0C:
			t->wrapnext = 0;
			linefeed(t);
			break;
		case 0x0D:
			t->wrapnext = 0;
			t->cx = 0;
			break;
		case 0x18:
		case 0x1A:
			t->state = S_NORMAL;
			break;
		case 0x1B:
			t->state = S_ESC;
			break;
		}
		return;
	}
	switch (t->state) {
	case S_NORMAL:
		put_char(t, c);
		break;
	case S_ESC:
		t->state = S_NORMAL;
		switch (c) {
		case '[':
			t->state = S_CSI;
			t->npar = 0;
			memset(t->par, 0, sizeof t->par);
			t->priv = t->inter = 0;
			break;
		case '7':
			t->sx = t->cx;
			t->sy = t->cy;
			t->sat = t->at;
			t->srev = t->rev;
			break;
		case '8':
			t->cx = t->sx;
			t->cy = t->sy;
			t->at = t->sat;
			t->rev = t->srev;
			t->wrapnext = 0;
			clamp(t);
			break;
		case 'D':
			t->wrapnext = 0;
			linefeed(t);
			break;
		case 'M':
			t->wrapnext = 0;
			reverse_index(t);
			break;
		case 'E':
			t->wrapnext = 0;
			t->cx = 0;
			linefeed(t);
			break;
		case 'c':
			reset(t);
			break;
		case '(': case ')': case '*': case '+': case '#': case '%':
			t->state = S_SKIP1;
			break;
		}
		break;
	case S_CSI:
		if (c >= '0' && c <= '9') {
			if (!t->npar)
				t->npar = 1;
			if (t->par[t->npar - 1] < 1000)
				t->par[t->npar - 1] = t->par[t->npar - 1] * 10 + c - '0';
		} else if (c == ';') {
			if (!t->npar)
				t->npar = 1;
			if (t->npar < NPAR)
				t->npar++;
		} else if (c >= 0x3C && c <= 0x3F)
			t->priv = c;
		else if (c >= 0x20 && c <= 0x2F)
			t->inter = c;
		else {
			t->state = S_NORMAL;
			if (c >= 0x40 && c <= 0x7E)
				do_csi(t, c);
		}
		break;
	case S_SKIP1:
		t->state = S_NORMAL;
		break;
	}
}

/* ---------------- drawing ---------------- */

static int in_sel(Term *t, long l, int c)
{
	if (!t->has_sel)
		return 0;
	if (l < t->sl0 || l > t->sl1)
		return 0;
	if (l == t->sl0 && c < t->sc0)
		return 0;
	if (l == t->sl1 && c >= t->sc1)
		return 0;
	return 1;
}

static void paint_row(Term *t, int r, int W)
{
	char s[MAXC];
	Cell *l = tline(t, r - t->view);
	long seq = t->seq0 + r - t->view;
	int y = r * CH, c = 0, n, k, a, fg, bg, curs = -1;

	if (!t->view && r == t->cy && t->cursor_shown && t->focused)
		curs = t->cx;
	/* a run of cells drawn alike: the colours, 0x100 selected, 0x200
	 * the cursor */
	while (c < t->cols) {
		a = l[c].at | (in_sel(t, seq, c) ? 0x100 : 0) | (c == curs ? 0x200 : 0);
		n = 1;
		if (c != curs)
			while (c + n < t->cols && c + n != curs &&
			       (l[c + n].at | (in_sel(t, seq, c + n) ? 0x100 : 0)) == a)
				n++;
		for (k = 0; k < n; k++)
			s[k] = l[c + k].ch;
		if (a & 0x200) {
			k = SWAP(a & 0xFF);
			fg = fg_color[k & 15];
			bg = bg_color[(k >> 4) & 15];
		} else if (a & 0x100) {
			fg = C_WHITE;
			bg = C_SELECT;
		} else {
			fg = fg_color[a & 15];
			bg = bg_color[(a >> 4) & 15];
		}
		fill(LPAD + c * CW, y, LPAD + (c + n) * CW, y + CH, bg);
		textn(LPAD + c * CW, y, s, n, fg, F_FIXED);
		c += n;
	}
	/* the cursor of a window that isn't active: an outline */
	if (!t->view && r == t->cy && t->cursor_shown && !t->focused)
		frame(LPAD + t->cx * CW, y, LPAD + (t->cx + 1) * CW, y + CH, C_GRAY);
	fill(0, y, LPAD, y + CH, C_BLACK);
	fill(LPAD + t->cols * CW, y, W, y + CH, C_BLACK);
}

static void paint(Term *t)
{
	Rect c;
	int r, r0, r1;

	win_client(t->w, &c);
	r0 = clip.t - org_y;
	r1 = clip.b - org_y;
	r0 = r0 > 0 ? UDIV16(r0, CH) : 0;
	r1 = r1 > 0 ? UDIV16(r1 + CH - 1, CH) : 0;
	if (r1 > t->rows)
		r1 = t->rows;
	for (r = r0; r < r1; r++)
		paint_row(t, r, c.r);
	if (t->rows * CH < c.b)
		fill(0, t->rows * CH, c.r, c.b, C_BLACK);
}

static void update_bar(Term *t)
{
	set_scroll(t->w, 1, t->nsb - t->view, t->nsb, t->rows);
}

/* show what changed */
static void flush(Term *t)
{
	Rect c;
	int r, from;

	win_client(t->w, &c);
	/* where the cursor was and is */
	r = t->ocy - t->scrolled;
	mark(t, r);
	mark(t, t->cy);
	if (t->scrolled) {
		/* move what is there up (the top line of the client is a
		 * text line, so the copy lines up), then draw the rest */
		if (t->scrolled < t->rows) {
			scroll_client(t->w, 0, -t->scrolled * CH);
			from = (t->rows - t->scrolled) * CH;
		} else
			from = 0;
		invalidate_client(t->w, 0, from, c.r, c.b);
		t->scrolled = 0;
	}
	for (r = 0; r < t->rows; r++)
		if (t->dirty[r]) {
			int r2 = r;
			while (r2 + 1 < t->rows && t->dirty[r2 + 1])
				r2++;
			invalidate_client(t->w, 0, r * CH, c.r, (r2 + 1) * CH);
			memset(t->dirty + r, 0, r2 - r + 1);
			r = r2;
		}
	t->ocx = t->cx;
	t->ocy = t->cy;
	update_bar(t);
}

/* look back n lines (0: the screen) */
static void set_view(Term *t, int v)
{
	if (v > t->nsb)
		v = t->nsb;
	if (v < 0)
		v = 0;
	if (v == t->view)
		return;
	t->view = v;
	mark_all(t);
	t->scrolled = 0;
	flush(t);
}

/* ---------------- the size ---------------- */

static void tell_size(Term *t)
{
	struct winsize ws;

	if (t->fd < 0)
		return;
	memset(&ws, 0, sizeof ws);
	ws.ws_row = t->rows;
	ws.ws_col = t->cols;
	ws.ws_xpixel = t->cols * CW;
	ws.ws_ypixel = t->rows * CH;
	ioctl(t->fd, TIOCSWINSZ, &ws);
}

static void fit(Term *t)
{
	Rect c;
	int cols, rows, i, n;

	win_client(t->w, &c);
	cols = UDIV16(c.r > LPAD ? c.r - LPAD : 1, CW);
	rows = UDIV16(c.b > 0 ? c.b : 1, CH);
	if (cols > MAXC)
		cols = MAXC;
	if (rows > MAXR)
		rows = MAXR;
	if (cols < 8)
		cols = 8;
	if (rows < 2)
		rows = 2;
	if (cols == t->cols && rows == t->rows)
		return;
	if (rows < t->rows && t->cy >= rows) {
		/* fewer lines: what is above the cursor goes up into what is
		 * kept, so the cursor stays on the screen */
		n = t->cy - rows + 1;
		t->view = 0;
		i = t->rows;
		t->top = 0;
		t->bot = i - 1;
		scroll_up(t, 0, i - 1, n);
		t->cy -= n;
	} else if (rows > t->rows)
		for (i = t->rows; i < rows; i++)
			blank(tline(t, i), MAXC);
	t->cols = cols;
	t->rows = rows;
	t->top = 0;
	t->bot = rows - 1;
	t->scrolled = 0;
	t->wrapnext = 0;
	clamp(t);
	t->ocx = t->cx;
	t->ocy = t->cy;
	if (t->view > t->nsb)
		t->view = t->nsb;
	mark_all(t);
	tell_size(t);
	invalidate(t->w);
	update_bar(t);
}

/* ---------------- the shell ---------------- */

static int start_shell(Term *t)
{
	static char *argv[] = { "sh", 0 };
	char slave[32];
	int fd = -1, pid, s;
#ifdef HOST
	fd = posix_openpt(O_RDWR | O_NOCTTY);
	if (fd >= 0 && (grantpt(fd) < 0 || unlockpt(fd) < 0 || !ptsname(fd))) {
		close(fd);
		fd = -1;
	}
	if (fd >= 0)
		snprintf(slave, sizeof slave, "%s", ptsname(fd));
#else
	int i;
	for (i = 0; i < 8 && fd < 0; i++) {
		sprintf(slave, "/dev/ptyp%d", i);
		fd = open(slave, O_RDWR | O_NOCTTY);
		if (fd >= 0)
			sprintf(slave, "/dev/ttyp%d", i);
	}
#endif
	if (fd < 0)
		return -1;
	fcntl(fd, F_SETFD, FD_CLOEXEC);		/* (not for other programs) */
	fcntl(fd, F_SETFL, O_NONBLOCK);
	t->fd = fd;
	tell_size(t);
	setenv("TERM", "vt102", 1);
	unsetenv("COLUMNS");
	unsetenv("LINES");
	pid = vfork();
	if (pid == 0) {
		setsid();			/* (so the terminal becomes its own) */
		s = open(slave, O_RDWR);
		if (s < 0)
			_exit(127);
		dup2(s, 0);
		dup2(s, 1);
		dup2(s, 2);
		if (s > 2)
			close(s);
		execv("/bin/sh", argv);
		_exit(127);
	}
	if (pid < 0) {
		close(fd);
		t->fd = -1;
		return -1;
	}
	t->pid = pid;
	return 0;
}

/* read what the shell wrote; 0 = it has finished */
static int pump_shell(Term *t)
{
	unsigned char buf[256];
	int n, i, total = 0;

	if (t->fd < 0)
		return 0;
	t->ocx = t->cx;
	t->ocy = t->cy;
	for (;;) {
		n = read(t->fd, buf, sizeof buf);
		if (n < 0 && errno == EAGAIN)
			break;
		if (n <= 0) {
			flush(t);
			return 0;
		}
		if (!total && t->has_sel) {
			t->has_sel = 0;		/* (what it selected may change) */
			mark_all(t);
		}
		for (i = 0; i < n; i++)
			term_byte(t, buf[i]);
		total += n;
		if (total >= 2048)		/* (let the rest of the screen run) */
			break;
	}
	if (total) {
		t->idle = 0;
		flush(t);
	} else
		t->idle++;
	return 1;
}

/* ---------------- keys ---------------- */

static void key(Term *t, int k)
{
	char b[16];
	int base = k & 0xFFF, m = 1, n = 0;

	if (k & K_SHIFT) m += 1;
	if (k & K_ALT) m += 2;
	if (k & K_CTRL) m += 4;
	if (base < 0x100) {
		if (k & K_ALT)
			b[n++] = 27;
		if (base == K_BS)
			b[n++] = 127;
		else if (base == K_ENTER)
			b[n++] = '\r';
		else if (base == K_TAB && (k & K_SHIFT)) {
			strcpy(b + n, "\033[Z");
			n += 3;
		} else if ((k & K_CTRL) && base >= 'a' && base <= 'z')
			b[n++] = base & 0x1F;
		else
			b[n++] = base;
		send_bytes(t, b, n);
		return;
	}
	switch (base) {
	case K_UP: case K_DOWN: case K_RIGHT: case K_LEFT:
		{
			int c = base == K_UP ? 'A' : base == K_DOWN ? 'B' : base == K_RIGHT ? 'C' : 'D';
			if (m > 1)
				sprintf(b, "\033[1;%d%c", m, c);
			else
				sprintf(b, t->app_cursor ? "\033O%c" : "\033[%c", c);
		}
		break;
	case K_HOME: strcpy(b, "\033[1~"); break;
	case K_INS: strcpy(b, "\033[2~"); break;
	case K_DEL: strcpy(b, "\033[3~"); break;
	case K_END: strcpy(b, "\033[4~"); break;
	case K_PGUP: strcpy(b, "\033[5~"); break;
	case K_PGDN: strcpy(b, "\033[6~"); break;
	default:
		if (base >= K_F1 && base < K_F1 + 4)
			sprintf(b, "\033O%c", 'P' + base - K_F1);
		else if (base >= K_F1 + 4 && base < K_F1 + 12) {
			static const char code[8] = { 15, 17, 18, 19, 20, 21, 23, 24 };
			sprintf(b, "\033[%d~", code[base - K_F1 - 4]);
		} else
			return;
	}
	send_str(t, b);
}

/* ---------------- the selection and the clipboard ---------------- */

/* the line number and column at client (x, y) */
static void cell_at(Term *t, int x, int y, long *l, int *c)
{
	int r = y < 0 ? -1 : UDIV16(y, CH), col = x < LPAD ? 0 : UDIV16(x - LPAD + CW / 2, CW);

	if (y < 0)
		r = -1;
	if (r >= t->rows)
		r = t->rows;
	if (col > t->cols)
		col = t->cols;
	*l = t->seq0 + r - t->view;
	*c = col;
}

static void set_sel(Term *t, long l0, int c0, long l1, int c1)
{
	long top = t->seq0 - t->nsb, bottom = t->seq0 + t->rows - 1;

	if (l1 < l0 || (l1 == l0 && c1 < c0)) {
		long tl = l0; int tc = c0;
		l0 = l1; c0 = c1; l1 = tl; c1 = tc;
	}
	if (l0 < top) { l0 = top; c0 = 0; }
	if (l1 > bottom) { l1 = bottom; c1 = t->cols; }
	t->sl0 = l0;
	t->sc0 = c0;
	t->sl1 = l1;
	t->sc1 = c1;
	t->has_sel = l0 < l1 || c0 < c1;
	mark_all(t);
	flush(t);
}

static void clear_sel(Term *t)
{
	if (t->has_sel) {
		t->has_sel = 0;
		mark_all(t);
		flush(t);
	}
}

static void copy_sel(Term *t)
{
	long l;
	int c0, c1, n = 0, e;
	char *s;
	Cell *cl;

	if (!t->has_sel)
		return;
	s = malloc((t->sl1 - t->sl0 + 1) * (MAXC + 1) + 1);
	if (!s)
		return;
	for (l = t->sl0; l <= t->sl1; l++) {
		cl = tline(t, (int)(l - t->seq0));
		c0 = l == t->sl0 ? t->sc0 : 0;
		c1 = l == t->sl1 ? t->sc1 : t->cols;
		e = c1;
		while (e > c0 && cl[e - 1].ch == ' ')
			e--;			/* (not the spaces at the end) */
		for (; c0 < e; c0++)
			s[n++] = cl[c0].ch;
		if (l < t->sl1)
			s[n++] = '\n';
	}
	clip_set(s, n);
	free(s);
}

static void paste(Term *t)
{
	const char *s;
	char b[64];
	int n, i, k = 0;

	s = clip_get(&n);
	if (!s)
		return;
	set_view(t, 0);
	for (i = 0; i < n; i++) {
		b[k++] = s[i] == '\n' ? '\r' : s[i];
		if (k == sizeof b) {
			send_bytes(t, b, k);
			k = 0;
		}
	}
	send_bytes(t, b, k);
}

static int word_char(int c)
{
	return c > ' ' && !strchr("\"'`()[]{}<>|;&", c);
}

/* ---------------- the window ---------------- */

enum { TM_COPY = 1, TM_PASTE, TM_ALL, TM_CLEAR, TM_RESET, TM_NEW, TM_CLOSE };

static MenuItem term_items[] = {
	{ "&Copy\tCtrl+Shift+C", TM_COPY, 0 },
	{ "&Paste\tCtrl+Shift+V", TM_PASTE, 0 },
	{ "Select &All", TM_ALL, 0 },
	{ 0, 0, 0 },
	{ "Clear &Scrollback", TM_CLEAR, 0 },
	{ "&Reset", TM_RESET, 0 },
	{ 0, 0, 0 },
	{ "&New Window", TM_NEW, 0 },
	{ "C&lose", TM_CLOSE, 0 },
};
static Menu term_menu = { 0, term_items, COUNT(term_items) };

static void command(Term *t, int id)
{
	switch (id) {
	case TM_COPY:
		copy_sel(t);
		break;
	case TM_PASTE:
		paste(t);
		break;
	case TM_ALL:
		set_sel(t, t->seq0 - t->nsb, 0, t->seq0 + t->cy, t->cols);
		break;
	case TM_CLEAR:
		t->nsb = 0;
		t->view = 0;
		t->has_sel = 0;
		mark_all(t);
		flush(t);
		break;
	case TM_RESET:
		reset(t);
		t->view = 0;
		flush(t);
		send_str(t, "\r");		/* (a new prompt) */
		break;
	case TM_NEW:
		app_terminal();
		break;
	case TM_CLOSE:
		send(t->w, M_CLOSE, 0, 0);
		break;
	}
}

static int term_proc(Win *w, int msg, int a, int b)
{
	Term *t = w->data;
	long l;
	int c, i;

	if (!t->w)
		t->w = w;		/* (messages while it is being made) */
	switch (msg) {
	case M_PAINT:
		paint(t);
		return 1;
	case M_SIZE:
		fit(t);
		return 1;
	case M_ACTIVATE:
		t->focused = a != 0;
		mark(t, t->cy);
		flush(t);
		return def_proc(w, msg, a, b);
	case M_TIMER:
		if (!pump_shell(t)) {
			send(w, M_CLOSE, 0, 0);	/* (the shell has finished) */
			return 1;
		}
		/* quick while there is output; less often when quiet */
		set_timer(w, t->idle > 30 ? 4 : 1);
		return 1;
	case M_KEY:
		if (a == K_CTRL_SHIFT('c')) {
			copy_sel(t);
			return 1;
		}
		if (a == K_CTRL_SHIFT('v') || a == (K_SHIFT | K_INS)) {
			paste(t);
			return 1;
		}
		if (a == (K_SHIFT | K_PGUP) || a == (K_SHIFT | K_PGDN)) {
			i = t->rows > 2 ? t->rows - 1 : 1;
			set_view(t, t->view + (a == (K_SHIFT | K_PGUP) ? i : -i));
			return 1;
		}
		if (a == (K_SHIFT | K_HOME) || a == (K_SHIFT | K_END)) {
			set_view(t, a == (K_SHIFT | K_HOME) ? t->nsb : 0);
			return 1;
		}
		clear_sel(t);
		set_view(t, 0);
		key(t, a);
		t->idle = 0;
		set_timer(w, 1);
		return 1;
	case M_VSCROLL:
		switch (a) {
		case SB_LINEUP: set_view(t, t->view + 1); break;
		case SB_LINEDOWN: set_view(t, t->view - 1); break;
		case SB_PAGEUP: set_view(t, t->view + t->rows - 1); break;
		case SB_PAGEDOWN: set_view(t, t->view - t->rows + 1); break;
		case SB_THUMB: set_view(t, t->nsb - b); break;
		case SB_TOP: set_view(t, t->nsb); break;
		case SB_BOTTOM: set_view(t, 0); break;
		}
		return 1;
	case M_LDOWN:
		cell_at(t, a, b, &l, &c);
		t->anchor_l = l;
		t->anchor_c = c;
		t->selecting = 1;
		clear_sel(t);
		return 1;
	case M_MOVE:
		if (t->selecting) {
			cell_at(t, a, b, &l, &c);
			/* (beyond the top or bottom: look further back or on) */
			if (b < 0 && t->view < t->nsb)
				set_view(t, t->view + 1);
			else if (b >= t->rows * CH && t->view > 0)
				set_view(t, t->view - 1);
			set_sel(t, t->anchor_l, t->anchor_c, l, c);
		}
		return 1;
	case M_LUP:
		t->selecting = 0;
		return 1;
	case M_LDBL:
		/* a word */
		cell_at(t, a, b, &l, &c);
		if (l < t->seq0 - t->nsb || l >= t->seq0 + t->rows)
			return 1;
		{
			Cell *cl = tline(t, (int)(l - t->seq0));
			int c0, c1;
			c = UDIV16(a > LPAD ? a - LPAD : 0, CW);
			if (c >= t->cols)
				c = t->cols - 1;
			c0 = c1 = c;
			if (word_char(cl[c].ch)) {
				while (c0 > 0 && word_char(cl[c0 - 1].ch))
					c0--;
				while (c1 < t->cols && word_char(cl[c1].ch))
					c1++;
			} else
				c1 = c + 1;
			t->selecting = 0;
			set_sel(t, l, c0, l, c1);
		}
		return 1;
	case M_RDOWN:
		{
			Rect cs;
			int n;
			term_items[0].flags = t->has_sel ? 0 : MF_GRAY;
			term_items[1].flags = clip_get(&n) && n ? 0 : MF_GRAY;
			win_client_screen(w, &cs);
			command(t, popup_menu(w, &term_menu, cs.l + a, cs.t + b));
		}
		return 1;
	case M_CURSOR:
		return PTR_IBEAM;
	case M_DESTROY:
		if (t->fd >= 0)
			close(t->fd);		/* (the shell gets a hangup) */
		if (t->pid > 0)
			kill(t->pid, SIGHUP);
		free(t->ln);
		free(t);
		nterms--;
		return 1;
	}
	return def_proc(w, msg, a, b);
}

void app_terminal(void)
{
	Term *t;
	Win *w;
	Rect wa, c;
	int cols = 44, rows = 18, ww, wh, x, y;

	if (nterms >= 8) {
		msgbox(active, "Terminal", "There can be 8 terminals at most.", MB_OK | MB_EXCLAIM);
		return;
	}
	t = calloc(1, sizeof *t);
	if (!t)
		return;
	t->ln = malloc(sizeof(Cell) * MAXC * NL);
	if (!t->ln) {
		free(t);
		msgbox(active, "Terminal", "There isn't enough memory.", MB_OK | MB_STOP);
		return;
	}
	t->fd = -1;
	t->rows = rows;
	t->cols = cols;
	reset(t);
	work_area(&wa);
	x = wa.l + 20 + 12 * nterms;
	y = wa.t + 12 + 10 * nterms;
	w = win_create(root, x, y, 200, 120, S_OVERLAPPED | S_VSCROLL, "Terminal", term_proc, t);
	t->w = w;
	w->icon = icon_terminal;
	w->bg = -1;
	nterms++;
	/* as big as cols x rows, if that fits */
	win_client(w, &c);
	ww = 200 - c.r + LPAD + cols * CW;
	wh = 120 - c.b + rows * CH;
	if (ww > wa.r - wa.l)
		ww = wa.r - wa.l;
	if (wh > wa.b - wa.t)
		wh = wa.b - wa.t;
	if (x + ww > wa.r)
		x = wa.r - ww;
	if (y + wh > wa.b)
		y = wa.b - wh;
	t->rows = t->cols = 0;
	win_move(w, x, y, ww, wh);
	fit(t);
	t->focused = 1;
	if (start_shell(t) < 0) {
		msgbox(w, "Terminal", "Cannot start the shell.\n\n(There is no free pseudo-terminal.)",
		       MB_OK | MB_STOP);
		send(w, M_CLOSE, 0, 0);
		return;
	}
	set_timer(w, 1);
	update_bar(t);
}
