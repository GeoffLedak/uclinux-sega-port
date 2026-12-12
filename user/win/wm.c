/*
 * wm.c -- windows, frames, menus, scroll bars and the event loop
 *
 * Every window is a Win in a tree: the desktop (root) holds the
 * top-level windows, and windows hold controls. Children are listed
 * bottom to top; windows with S_TOPMOST (the panel) stay above the rest.
 *
 * Drawing is by damage: invalidate() records screen rectangles and
 * repaint_now() redraws them, desktop first, then every window bottom
 * to top, each clipped to the damage, and with no window drawn where
 * one in front of it hides it.
 *
 * Moving a window and scrolling copy the pixels already on the screen
 * and draw only what comes into view, so a window can be dragged about
 * with its contents showing (if move_outline is off). Otherwise moving,
 * like sizing, shows an outline, and the window is drawn once at the end.
 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "win.h"

#define CAP_H		13		/* title bar */
#define MENU_H		12		/* menu bar */
#define SB_W		8		/* scroll bar */
#define GRAB		3		/* sizing: this far outside the window too */
#define CORNER		12		/* size of the corner sizing areas */
#define BTN		11		/* title bar buttons: circles this wide */

/* hit test codes */
enum {
	HT_NONE, HT_CLIENT, HT_CAPTION, HT_SYSMENU, HT_MIN, HT_MAX, HT_CLOSE,
	HT_MENU, HT_VSCROLL, HT_HSCROLL, HT_BORDER,
	HT_LEFT, HT_RIGHT, HT_TOP, HT_BOTTOM,
	HT_TOPLEFT, HT_TOPRIGHT, HT_BOTTOMLEFT, HT_BOTTOMRIGHT
};

Win *root, *active;
int quit;
int panel_h;				/* the panel's height (desktop.c) */
void (*wm_changed)(void);		/* the panel's task manager */
int dbl_time = 30;			/* frames between the clicks of a double click */
int pointer_speed = 3;			/* the middle one: one pixel per mouse step */
int accent;
int move_outline = 1;			/* moving a window shows just its outline */

/* quarter pixels for each step of the mouse (and a quarter of the d-pad's
 * top speed, in quarter pixels a frame) */
static const unsigned char speed_q[POINTER_SPEEDS] = { 1, 2, 3, 4, 6, 8, 12 };

void set_pointer_speed(int s)
{
	if (s < 0)
		s = 0;
	if (s > POINTER_SPEEDS - 1)
		s = POINTER_SPEEDS - 1;
	pointer_speed = s;
	hw_pointer_speed(speed_q[s]);
}

/* the accent colour: just two palette entries, so nothing is redrawn */
void set_accent(int i)
{
	if (i < 0 || i >= ACCENTS)
		i = 0;
	accent = i;
	hw_palette(C_ACCENT, 2, accent_colours[i]);
}

int swap_buttons;			/* A = right, B = left */
static Win *modal;			/* the dialog that has to be answered */
static Win *capture;			/* gets the mouse until the button is up */
static int capture_button;
static Win *dead_list[128];
static int depth;			/* nested dialogs */
static int ndead;

static int ptr_x = FB_W / 2, ptr_y = FB_H / 2, buttons;
int mouse_mods;				/* K_CTRL, K_SHIFT held: Ctrl+click */
static int pointer_shape = -1, busy_count;

static Win *last_click_win;
static int last_click_ht, last_click_x, last_click_y;
static unsigned long last_click_time;

/* menu being tracked, for drawing the bar */
static Win *menu_owner;
static int menu_cur = -1;

/* the pointer is over this window; over this title bar button */
static Win *hover_win;
static Win *cap_hover_win;
static int cap_hover_ht;

static void changed(Win *w)
{
	if (wm_changed && w && w->parent == root && !(w->style & S_NOTASK))
		wm_changed();
}

/* ---------------------------------------------------------------- */
/* Geometry                                                          */
/* ---------------------------------------------------------------- */

static int bsize(Win *w)
{
	return (w->style & (S_CAPTION | S_BORDER | S_THICK | S_DLGFRAME)) ? 1 : 0;
}

/* the parts of a window, relative to its top left corner */
typedef struct { Rect cap, menu, client, vsb, hsb; } Layout;

static void layout(Win *w, Layout *l)
{
	int b = bsize(w), W = w->r.r - w->r.l, H = w->r.b - w->r.t, y = b;

	memset(l, 0, sizeof *l);
	if (w->style & S_CAPTION) {
		set_rect(&l->cap, b, b, W - b, b + CAP_H);
		y += CAP_H;
	}
	if (w->menu) {
		set_rect(&l->menu, b, y, W - b, y + MENU_H);
		y += MENU_H;
	}
	set_rect(&l->client, b, y, W - b, H - b);
	if (w->style & S_VSCROLL) {
		l->client.r -= SB_W;
		set_rect(&l->vsb, l->client.r, l->client.t, l->client.r + SB_W, l->client.b);
	}
	if (w->style & S_HSCROLL) {
		l->client.b -= SB_W;
		set_rect(&l->hsb, l->client.l, l->client.b, l->client.r, l->client.b + SB_W);
		if (w->style & S_VSCROLL)
			l->vsb.b -= SB_W;
	}
	if (l->client.r < l->client.l)
		l->client.r = l->client.l;
	if (l->client.b < l->client.t)
		l->client.b = l->client.t;
}

void win_client(Win *w, Rect *c)
{
	Layout l;

	if (!w->parent) {
		set_rect(c, 0, 0, SCR_W, SCR_H);
		return;
	}
	layout(w, &l);
	set_rect(c, 0, 0, l.client.r - l.client.l, l.client.b - l.client.t);
}

/* screen position of w's client (0, 0) */
static void client_origin(Win *w, int *x, int *y)
{
	Layout l;

	if (!w->parent) {
		*x = *y = 0;
		return;
	}
	client_origin(w->parent, x, y);
	layout(w, &l);
	*x += w->r.l + l.client.l;
	*y += w->r.t + l.client.t;
}

void win_screen(Win *w, Rect *r)
{
	int x, y;

	if (!w->parent) {
		set_rect(r, 0, 0, SCR_W, SCR_H);
		return;
	}
	client_origin(w->parent, &x, &y);
	set_rect(r, x + w->r.l, y + w->r.t, x + w->r.r, y + w->r.b);
}

void win_client_screen(Win *w, Rect *r)
{
	int x, y;
	Rect c;

	client_origin(w, &x, &y);
	win_client(w, &c);
	set_rect(r, x, y, x + c.r, y + c.b);
}

void work_area(Rect *r)
{
	set_rect(r, 0, 0, SCR_W, SCR_H - panel_h);
}

Win *win_top(Win *w)
{
	while (w && w->parent && w->parent != root)
		w = w->parent;
	return w;
}

Win *win_frame(Win *w)
{
	while (w && w->parent && (w->style & S_CHILD))
		w = w->parent;
	return w;
}

int is_child_of(Win *w, Win *p)
{
	for (; w; w = w->parent)
		if (w == p)
			return 1;
	return 0;
}

int win_shown(Win *w)
{
	return !(w->style & S_HIDDEN) && w->state != W_MIN;
}

static int visible(Win *w)
{
	for (; w; w = w->parent)
		if (!win_shown(w))
			return 0;
	return 1;
}

static int sizable(Win *w)
{
	return (w->style & S_THICK) && w->state == W_NORMAL;
}

/* ---------------------------------------------------------------- */
/* Damage and painting                                               */
/* ---------------------------------------------------------------- */

#define NDAMAGE 16
static Rect damage[NDAMAGE];
static int ndamage;

#define AREA(a)	MUL16((a).r - (a).l, (a).b - (a).t)

/*
 * The damage is kept as rectangles that don't overlap. Two that overlap
 * are joined if the rectangle around both is hardly bigger; otherwise
 * only the part of the new one outside the old is added (joining a
 * window's thin border with something beside it would have the whole
 * window redrawn).
 */
void invalidate_screen(const Rect *r0)
{
	Rect r = *r0, s, b, p[4];
	int i, n;

	set_rect(&s, 0, 0, SCR_W, SCR_H);
	if (!rect_and(&r, &s))
		return;
	for (i = 0; i < ndamage; i++) {
		Rect *d = &damage[i];
		if (r.l >= d->l && r.t >= d->t && r.r <= d->r && r.b <= d->b)
			return;
		if (r.l < d->r && r.r > d->l && r.t < d->b && r.b > d->t) {
			b = r;
			if (b.l > d->l) b.l = d->l;
			if (b.t > d->t) b.t = d->t;
			if (b.r < d->r) b.r = d->r;
			if (b.b < d->b) b.b = d->b;
			if ((long)AREA(b) <= (long)AREA(r) + AREA(*d)) {
				/* join them */
				r = b;
				damage[i] = damage[--ndamage];
				i = -1;		/* the bigger one may overlap others */
				continue;
			}
			/* the parts of r above, below, left and right of d */
			n = 0;
			if (r.t < d->t)
				set_rect(&p[n++], r.l, r.t, r.r, d->t);
			if (r.b > d->b)
				set_rect(&p[n++], r.l, d->b, r.r, r.b);
			if (r.l < d->l)
				set_rect(&p[n++], r.l, r.t > d->t ? r.t : d->t, d->l, r.b < d->b ? r.b : d->b);
			if (r.r > d->r)
				set_rect(&p[n++], d->r, r.t > d->t ? r.t : d->t, r.r, r.b < d->b ? r.b : d->b);
			for (i = 0; i < n; i++)
				invalidate_screen(&p[i]);
			return;
		}
	}
	if (ndamage == NDAMAGE) {
		for (i = 1; i < ndamage; i++) {
			if (damage[0].l > damage[i].l) damage[0].l = damage[i].l;
			if (damage[0].t > damage[i].t) damage[0].t = damage[i].t;
			if (damage[0].r < damage[i].r) damage[0].r = damage[i].r;
			if (damage[0].b < damage[i].b) damage[0].b = damage[i].b;
		}
		ndamage = 1;
		invalidate_screen(&r);
		return;
	}
	damage[ndamage++] = r;
}

void invalidate(Win *w)
{
	Rect r;

	if (w->state == W_MIN)
		return;			/* (not on the screen) */
	win_screen(w, &r);
	invalidate_screen(&r);
}

void invalidate_client(Win *w, int l, int t, int r, int b)
{
	Rect c, d;

	win_client_screen(w, &c);
	set_rect(&d, c.l + l, c.t + t, c.l + r, c.t + b);
	if (rect_and(&d, &c))
		invalidate_screen(&d);
}

static void draw_nc(Win *w);

static void wrap_label(const char *s, int maxw, char out[2][40])
{
	int n = strlen(s), cut, i;

	out[0][0] = out[1][0] = 0;
	if (text_w(s, F_UI) <= maxw || n >= 40) {
		strncpy(out[0], s, 39);
		out[0][39] = 0;
		return;
	}
	/* break at the last space that fits */
	cut = -1;
	for (i = 0; i < n; i++)
		if (s[i] == ' ' && textn_w(s, i, F_UI) <= maxw)
			cut = i;
	if (cut < 0) {
		strcpy(out[0], s);
		return;
	}
	memcpy(out[0], s, cut);
	out[0][cut] = 0;
	strcpy(out[1], s + cut + 1);
}

/* an icon with its title under it, centred in a cell w wide; shadow:
 * the text has a dark shadow (on the wallpaper) */
void draw_icon_label(int x, int y, int w, const unsigned char *icon,
		     const char *label, int selected, int shadow)
{
	char lines[2][40];
	int i, tw, n;

	wrap_label(label, w + 6, lines);
	n = lines[1][0] ? 2 : 1;
	if (selected) {
		int mw = 20;
		for (i = 0; i < n; i++) {
			tw = text_w(lines[i], F_UI) + 4;
			if (tw > mw)
				mw = tw;
		}
		round_fill(x + (w - mw) / 2, y - 1, x + (w + mw) / 2, y + 19 + n * 9, C_SELECT);
	}
	if (icon)
		draw_icon(x + (w - 16) / 2, y, icon, 16);
	for (i = 0; i < n; i++) {
		tw = text_w(lines[i], F_UI);
		if (shadow && !selected)
			text(x + (w - tw) / 2 + 1, y + 19 + i * 9, lines[i], C_BLACK, F_UI);
		text(x + (w - tw) / 2, y + 18 + i * 9, lines[i], C_WHITE, F_UI);
	}
}

/*
 * Painting without overdraw. A window with a background colour covers
 * its whole rectangle: its frame and background are drawn edge to edge.
 * So going through a window's children from the top down, each such
 * child takes its part of the area away from the windows below it, and
 * what is left at the end is all the parent itself has to paint.
 * Children without a background (controls) are see-through: they get
 * the area left when it's their turn, and are painted after what is
 * under them.
 *
 * The pieces are rectangles; if there are too many, the window falls
 * back to plain painting from the bottom up.
 */
#define MAXKIDS		48
#define MAXPIECES	160
#define MAXREGION	32

static Rect pieces[MAXPIECES];		/* shared by all the levels */
static int npieces;

typedef struct {
	Rect r[MAXREGION];
	int n;
} Region;

static int opaque(Win *w)
{
	return w->bg >= 0;
}

/* take s away from g; 0 if g gets too big */
static int region_sub(Region *g, const Rect *s)
{
	Rect out[MAXREGION], *r;
	int i, n = 0;

	for (i = 0; i < g->n; i++) {
		r = &g->r[i];
		if (r->l >= s->r || r->r <= s->l || r->t >= s->b || r->b <= s->t) {
			if (n == MAXREGION)
				return 0;
			out[n++] = *r;
			continue;
		}
		if (n + 4 > MAXREGION)
			return 0;
		if (r->t < s->t)		/* above */
			set_rect(&out[n++], r->l, r->t, r->r, s->t);
		if (r->b > s->b)		/* below */
			set_rect(&out[n++], r->l, s->b, r->r, r->b);
		if (r->l < s->l)		/* left */
			set_rect(&out[n++], r->l, r->t > s->t ? r->t : s->t,
				 s->l, r->b < s->b ? r->b : s->b);
		if (r->r > s->r)		/* right */
			set_rect(&out[n++], s->r, r->t > s->t ? r->t : s->t,
				 r->r, r->b < s->b ? r->b : s->b);
	}
	memcpy(g->r, out, n * sizeof(Rect));
	g->n = n;
	return 1;
}

static void paint_win(Win *w, const Rect *area);

/* the window's own background and drawing, in screen area c */
static void paint_self(Win *w, const Rect *c, int ox, int oy)
{
	gfx_set(ox, oy, c);
	if (w->bg >= 0)
		fill(0, 0, SCR_W, SCR_H, w->bg);
	w->proc(w, M_PAINT, 0, 0);
}

/* the client area of w (c: in screen coordinates, already clipped) */
static void paint_client(Win *w, const Rect *c, int ox, int oy)
{
	Win *kids[MAXKIDS], *ch;
	short first[MAXKIDS];
	Region left;
	Rect kr, piece;
	int n = 0, i, j, base = npieces;

	for (ch = w->child; ch; ch = ch->next)
		if (win_shown(ch)) {
			if (n == MAXKIDS)
				goto fallback;
			kids[n++] = ch;
		}
	/* from the top down: each child's visible pieces */
	left.r[0] = *c;
	left.n = 1;
	for (i = n - 1; i >= 0; i--) {
		first[i] = npieces;
		win_screen(kids[i], &kr);
		if (!rect_and(&kr, c))
			continue;
		for (j = 0; j < left.n; j++) {
			piece = left.r[j];
			if (!rect_and(&piece, &kr))
				continue;
			if (npieces == MAXPIECES)
				goto fallback;
			pieces[npieces++] = piece;
		}
		if (opaque(kids[i]) && !region_sub(&left, &kr))
			goto fallback;
	}
	/* then paint from the bottom up: the window, then its children */
	for (j = 0; j < left.n; j++)
		paint_self(w, &left.r[j], ox, oy);
	for (i = 0; i < n; i++) {
		/* (the pieces were listed from the top down) */
		int end = (i == 0) ? npieces : first[i - 1];
		for (j = first[i]; j < end; j++) {
			piece = pieces[j];
			paint_win(kids[i], &piece);
		}
	}
	npieces = base;
	return;

fallback:
	npieces = base;
	paint_self(w, c, ox, oy);
	for (ch = w->child; ch; ch = ch->next)
		paint_win(ch, c);
}

static void paint_win(Win *w, const Rect *area)
{
	Rect a, c;
	int ox, oy;

	if (!win_shown(w))
		return;
	win_screen(w, &a);
	if (!rect_and(&a, area))
		return;
	win_client_screen(w, &c);
	if (w->parent && (a.l < c.l || a.t < c.t || a.r > c.r || a.b > c.b)) {
		/* the frame (unless it's all inside the client area) */
		Rect r;
		win_screen(w, &r);
		gfx_set(r.l, r.t, &a);
		draw_nc(w);
	}
	client_origin(w, &ox, &oy);
	if (!rect_and(&c, &a))
		return;
	paint_client(w, &c, ox, oy);
}

void repaint_now(void)
{
	Rect d;

	while (ndamage) {
		d = damage[--ndamage];
		paint_win(root, &d);
	}
	gfx_screen();
}

/* ---------------------------------------------------------------- */
/* Drawing the frame                                                 */
/* ---------------------------------------------------------------- */

static int caption_pressed = HT_NONE;	/* button held down */
static Win *caption_pressed_win;

/* the title bar buttons, from the right: close, maximize, minimize */
static int cap_button_x(Win *w, const Layout *l, int what)
{
	int x = l->cap.r - 3 - BTN;

	if (what == HT_CLOSE)
		return x;
	if (w->style & S_MAXBOX) {
		x -= BTN + 2;
		if (what == HT_MAX)
			return x;
	}
	return x - (BTN + 2);
}

static int has_cap_button(Win *w, int what)
{
	switch (what) {
	case HT_CLOSE: return (w->style & S_SYSMENU) != 0;
	case HT_MAX: return (w->style & S_MAXBOX) != 0;
	case HT_MIN: return (w->style & S_MINBOX) != 0;
	}
	return 0;
}

/* redraw just a title bar button: a third of a second less than the
 * whole window */
static void inval_cap_button(Win *w, int ht)
{
	Layout l;
	Rect s, r;

	if (w->state == W_MIN)
		return;
	layout(w, &l);
	win_screen(w, &s);
	set_rect(&r, s.l + cap_button_x(w, &l, ht), s.t + l.cap.t,
		 s.l + cap_button_x(w, &l, ht) + BTN, s.t + l.cap.b);
	invalidate_screen(&r);
}

static void caption_button(Win *w, const Layout *l, int what)
{
	int x = cap_button_x(w, l, what), y = l->cap.t + 1, cx = x + BTN / 2, cy = y + BTN / 2;
	int hot = (cap_hover_win == w && cap_hover_ht == what);
	int down = (caption_pressed_win == w && caption_pressed == what);
	int c = (w == active) ? C_WHITE : C_GRAY, i;

	if (down || hot) {
		/* a circle behind it: red for close */
		disc(cx, cy, BTN / 2, what == HT_CLOSE ? C_RED : down ? C_GRAY : C_LINE);
		c = C_WHITE;
	}
	switch (what) {
	case HT_CLOSE:
		for (i = -3; i <= 3; i++) {
			pixel(cx + i, cy + i, c);
			pixel(cx + i, cy - i, c);
		}
		break;
	case HT_MAX:
		if (w->state == W_MAX) {
			/* restore: a small diamond */
			for (i = 0; i < 4; i++) {
				pixel(cx - 3 + i, cy - i, c);
				pixel(cx + 3 - i, cy - i, c);
				pixel(cx - 3 + i, cy + i, c);
				pixel(cx + 3 - i, cy + i, c);
			}
		} else
			chevron(cx, cy - 2, 1, c);
		break;
	case HT_MIN:
		chevron(cx, cy - 1, 0, c);
		break;
	}
}

/* a slider's place: t (from the start of the track) and length */
static void thumb(int len, int pos, int max, int page, int *t, int *tl)
{
	if (page < 1)
		page = 1;
	*tl = (int)((long)len * page / (max + page));
	if (*tl < 8)
		*tl = 8;
	if (*tl > len)
		*tl = len;
	*t = max > 0 ? (int)((long)(len - *tl) * pos / max) : 0;
}

static Win *sb_drag_win;		/* (its slider is drawn lit) */
static int sb_drag_vert;

static void draw_scrollbar(Win *w, const Rect *r, int vert)
{
	int pos = vert ? w->vpos : w->hpos, max = vert ? w->vmax : w->hmax;
	int page = vert ? w->vpage : w->hpage, t, tl;
	int c = (sb_drag_win == w && sb_drag_vert == vert) ? C_ACCENT : C_GRAY;

	fill(r->l, r->t, r->r, r->b, C_BLACK);
	if (vert) {
		vline(r->l, r->t, r->b, C_LINE);
		if (max > 0) {
			thumb(r->b - r->t - 2, pos, max, page, &t, &tl);
			round_fill(r->l + 2, r->t + 1 + t, r->r - 1, r->t + 1 + t + tl, c);
		}
	} else {
		hline(r->l, r->r, r->t, C_LINE);
		if (max > 0) {
			thumb(r->r - r->l - 2, pos, max, page, &t, &tl);
			round_fill(r->l + 1 + t, r->t + 2, r->l + 1 + t + tl, r->b - 1, c);
		}
	}
}

static void menu_item_rect(Win *w, int i, Rect *r)	/* window coordinates */
{
	Layout l;
	int k, x;

	layout(w, &l);
	x = l.menu.l + 2;
	for (k = 0; k < i; k++)
		x += text_mn_w(w->menu->menus[k].title, F_UI) + 8;
	set_rect(r, x, l.menu.t, x + text_mn_w(w->menu->menus[i].title, F_UI) + 8, l.menu.b);
}

/* does r (in drawing coordinates) touch what is being drawn? */
static int in_clip(const Rect *r)
{
	return org_x + r->l < clip.r && org_x + r->r > clip.l &&
	       org_y + r->t < clip.b && org_y + r->b > clip.t;
}

static void draw_nc(Win *w)
{
	int W = w->r.r - w->r.l, H = w->r.b - w->r.t, b = bsize(w);
	int act = (w == active), i, x0, x1, tw;
	Layout l;

	layout(w, &l);
	if (b) {
		int c = act ? C_GRAY : C_LINE;
		if (w->style & S_CHILD) {
			/* a field: lit up while it has the keyboard */
			Win *f = win_frame(w->parent);
			c = (f && f->focus == w && win_top(f) == active) ? C_ACCENT : C_GRAY;
		}
		frame(0, 0, W, H, c);
	}
	if ((w->style & S_CAPTION) && in_clip(&l.cap)) {
		const unsigned char *mini = w->icon ? mini_icon(w->icon) : 0;
		x0 = l.cap.l + 4;
		x1 = l.cap.r - 3;
		fill(l.cap.l, l.cap.t, l.cap.r, l.cap.b, C_BG);
		if (mini) {
			draw_icon(x0, l.cap.t + 3, mini, 8);
			x0 += 11;
		}
		for (i = HT_MIN; i <= HT_CLOSE; i++)
			if (has_cap_button(w, i)) {
				caption_button(w, &l, i);
				if (cap_button_x(w, &l, i) - 3 < x1)
					x1 = cap_button_x(w, &l, i) - 3;
			}
		tw = text_w(w->text, F_UI);
		{
			/* centred in the title bar if it fits there */
			int cx = (l.cap.l + l.cap.r - tw) / 2;
			if (cx < x0 || cx + tw > x1)
				cx = x0;
			text_fit(cx, l.cap.t + 3, w->text, x1 - cx, act ? C_WHITE : C_GRAY, F_UI);
		}
	}
	if (w->menu && in_clip(&l.menu)) {
		fill(l.menu.l, l.menu.t, l.menu.r, l.menu.b, C_BG);
		for (i = 0; i < w->menu->n; i++) {
			Rect r;
			menu_item_rect(w, i, &r);
			if (menu_owner == w && menu_cur == i)
				round_fill(r.l, r.t, r.r, r.b - 1, C_SELECT);
			text_mn(r.l + 4, r.t + 2, w->menu->menus[i].title, C_WHITE, F_UI);
		}
	}
	if ((w->style & S_VSCROLL) && in_clip(&l.vsb))
		draw_scrollbar(w, &l.vsb, 1);
	if ((w->style & S_HSCROLL) && in_clip(&l.hsb))
		draw_scrollbar(w, &l.hsb, 0);
	if ((w->style & S_VSCROLL) && (w->style & S_HSCROLL))
		fill(l.vsb.l, l.vsb.b, l.vsb.r, l.hsb.b, C_BLACK);
}

/* window coordinates; sizable windows answer a little outside too */
static int nc_hit(Win *w, int x, int y)
{
	int W = w->r.r - w->r.l, H = w->r.b - w->r.t, b = bsize(w), i;
	int out = x < 0 || y < 0 || x >= W || y >= H;
	Layout l;

	if (sizable(w) && (out || x < b || y < b || x >= W - b || y >= H - b)) {
		int left = x < CORNER, right = x >= W - CORNER;
		int top = y < CORNER, bottom = y >= H - CORNER;
		if (x < -GRAB || y < -GRAB || x >= W + GRAB || y >= H + GRAB)
			return HT_NONE;
		if (top && left) return HT_TOPLEFT;
		if (top && right) return HT_TOPRIGHT;
		if (bottom && left) return HT_BOTTOMLEFT;
		if (bottom && right) return HT_BOTTOMRIGHT;
		if (x < b) return HT_LEFT;
		if (x >= W - b) return HT_RIGHT;
		if (y < b) return HT_TOP;
		return HT_BOTTOM;
	}
	if (out)
		return HT_NONE;
	layout(w, &l);
	if (in_rect(&l.client, x, y))
		return HT_CLIENT;
	if (in_rect(&l.cap, x, y)) {
		for (i = HT_MIN; i <= HT_CLOSE; i++)
			if (has_cap_button(w, i) && x >= cap_button_x(w, &l, i) - 1 &&
			    x < cap_button_x(w, &l, i) + BTN + 1)
				return i;
		if ((w->style & S_SYSMENU) && w->icon && mini_icon(w->icon) && x < l.cap.l + 14)
			return HT_SYSMENU;
		return HT_CAPTION;
	}
	if (w->menu && in_rect(&l.menu, x, y))
		return HT_MENU;
	if ((w->style & S_VSCROLL) && in_rect(&l.vsb, x, y))
		return HT_VSCROLL;
	if ((w->style & S_HSCROLL) && in_rect(&l.hsb, x, y))
		return HT_HSCROLL;
	return HT_BORDER;
}

/* the window under (x, y) on the screen, and what part of it */
static Win *find_hit(Win *w, int x, int y, int *ht)
{
	Win *c, *found = 0;
	Rect r;

	for (c = w->child; c; c = c->next) {
		if (!win_shown(c))
			continue;
		win_screen(c, &r);
		if (in_rect(&r, x, y))
			found = c;
		else if (sizable(c) && x >= r.l - GRAB && x < r.r + GRAB &&
			 y >= r.t - GRAB && y < r.b + GRAB)
			found = c;		/* (just outside its edge) */
	}
	if (!found) {
		*ht = HT_CLIENT;
		return w;
	}
	win_screen(found, &r);
	*ht = nc_hit(found, x - r.l, y - r.t);
	if (*ht != HT_CLIENT)
		return found;
	return find_hit(found, x, y, ht);
}

/* the window whose client area is at (x, y) on the screen, or 0 (for
 * dropping things dragged from another window) */
Win *win_at(int x, int y)
{
	int ht;
	Win *w = find_hit(root, x, y, &ht);

	if (ht != HT_CLIENT || (modal && !is_child_of(w, modal)))
		return 0;
	return w;
}

/* ---------------------------------------------------------------- */
/* Creating and managing windows                                     */
/* ---------------------------------------------------------------- */

int send(Win *w, int msg, int a, int b)
{
	if (!w || w->dead)
		return 0;
	return w->proc(w, msg, a, b);
}

static void unlink_win(Win *w)
{
	Win **pp;

	for (pp = &w->parent->child; *pp; pp = &(*pp)->next)
		if (*pp == w) {
			*pp = w->next;
			break;
		}
	w->next = 0;
}

/* on top of its siblings (but below the S_TOPMOST ones, unless it is one) */
static void link_top(Win *w)
{
	Win **pp;

	for (pp = &w->parent->child; *pp; pp = &(*pp)->next)
		if (((*pp)->style & S_TOPMOST) && !(w->style & S_TOPMOST))
			break;
	w->next = *pp;
	*pp = w;
}

/* move r into the work area, and if it is too big and can be sized,
 * make it smaller */
static void fit_screen(Rect *r, int sizable)
{
	int wd = r->r - r->l, ht = r->b - r->t, x = r->l, y = r->t;
	Rect wa;

	work_area(&wa);
	if (sizable && wd > wa.r) wd = wa.r;
	if (sizable && ht > wa.b) ht = wa.b;
	if (x + wd > wa.r) x = wa.r - wd;
	if (y + ht > wa.b) y = wa.b - ht;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	set_rect(r, x, y, x + wd, y + ht);
}

Win *win_create(Win *parent, int x, int y, int wd, int ht, int style,
		const char *title, Proc proc, void *data)
{
	Win *w = calloc(1, sizeof *w);

	if (!w)
		return 0;
	w->parent = parent;
	set_rect(&w->r, x, y, x + wd, y + ht);
	if (parent == root && !(style & S_TOPMOST))
		fit_screen(&w->r, style & S_THICK);	/* (a small screen) */
	w->nr = w->r;
	w->style = style;
	w->bg = (style & S_CHILD) ? -1 : C_BG;
	if (title) {
		strncpy(w->text, title, sizeof w->text - 1);
	}
	w->proc = proc ? proc : def_proc;
	w->data = data;
	if (parent)
		link_top(w);
	send(w, M_CREATE, 0, 0);
	if (parent && !(style & S_HIDDEN)) {
		if (parent == root && !(style & S_NOACTIVATE))
			win_activate(w);
		invalidate(w);
	}
	changed(w);
	return w;
}

static Win *next_to_activate(Win *except)
{
	Win *c, *best = 0;

	for (c = root->child; c; c = c->next)
		if (c != except && !c->dead && win_shown(c) && !(c->style & S_NOACTIVATE))
			best = c;		/* the top-most */
	return best;
}

void win_destroy(Win *w)
{
	Win *p = w->parent, *c;

	if (w->dead)
		return;
	while ((c = w->child) != 0) {
		win_destroy(c);
		if (w->child == c)		/* (already unlinked) */
			w->child = c->next;
	}
	send(w, M_DESTROY, 0, 0);
	if (!(w->style & S_HIDDEN))
		invalidate(w);
	w->dead = 1;
	if (p)
		unlink_win(w);
	if (capture && is_child_of(capture, w))
		capture = 0;
	if (hover_win == w)
		hover_win = 0;
	if (cap_hover_win == w)
		cap_hover_win = 0;
	if (last_click_win == w)
		last_click_win = 0;
	for (c = p; c; c = c->parent)
		if (c->focus && is_child_of(c->focus, w))
			c->focus = 0;
	if (active == w) {
		active = 0;
		c = next_to_activate(w);
		if (c)
			win_activate(c);
	}
	changed(w);
	if (ndead < COUNT(dead_list))
		dead_list[ndead++] = w;
}

static void free_dead(void)
{
	while (ndead)
		free(dead_list[--ndead]);
}

void win_show(Win *w, int show)
{
	if (show)
		w->style &= ~S_HIDDEN;
	invalidate(w);
	if (!show)
		w->style |= S_HIDDEN;
	changed(w);
}

void win_set_text(Win *w, const char *s)
{
	if (!strncmp(w->text, s, sizeof w->text - 1))
		return;
	strncpy(w->text, s, sizeof w->text - 1);
	w->text[sizeof w->text - 1] = 0;
	if ((w->style & S_CAPTION) && w->state != W_MIN) {
		/* just the title bar */
		Layout l;
		Rect r, cap;
		layout(w, &l);
		win_screen(w, &r);
		set_rect(&cap, r.l + l.cap.l, r.t + l.cap.t, r.l + l.cap.r, r.t + l.cap.b);
		invalidate_screen(&cap);
	} else
		invalidate(w);
	changed(w);
}

/* a maximized window fills the work area, its outline just off it */
static void fit_max(Win *w)
{
	Rect c;
	int b = bsize(w);

	if (w->parent == root)
		work_area(&c);
	else
		win_client(w->parent, &c);
	set_rect(&w->r, -b, -b, c.r + b, c.b + b);
}

/*
 * Moving and scrolling by copying pixels: what is already on the screen
 * is copied to its new place, and only what comes into view is drawn.
 * Where other windows are in front, what they hid is drawn afresh, and
 * they are drawn again on top. Nothing may be waiting to be redrawn
 * under what is copied.
 */

int wm_copy = 1;		/* 0: always redraw (to time the difference) */

/* the part of w that can be on the screen: inside its parents' client areas */
static int visible_part(Win *w, Rect *r)
{
	Rect c;
	Win *p;

	win_screen(w, r);
	for (p = w->parent; p; p = p->parent) {
		win_client_screen(p, &c);
		if (!rect_and(r, &c))
			return 0;
	}
	set_rect(&c, 0, 0, SCR_W, SCR_H);
	return rect_and(r, &c);
}

static int damage_overlaps(const Rect *r)
{
	int i;
	Rect d;

	for (i = 0; i < ndamage; i++) {
		d = damage[i];
		if (rect_and(&d, r))
			return 1;
	}
	return 0;
}

/* invalidate a minus b */
static void invalidate_minus(const Rect *a, const Rect *b)
{
	Region g;
	int i;

	g.r[0] = *a;
	g.n = 1;
	if (!region_sub(&g, b)) {
		invalidate_screen(a);
		return;
	}
	for (i = 0; i < g.n; i++)
		invalidate_screen(&g.r[i]);
}

/* copy what is in src (screen) by dx, dy, inside limit; invalidate the
 * rest of limit */
static void copy_within(const Rect *src0, const Rect *limit, int dx, int dy)
{
	Rect dst = *src0;

	dst.l += dx; dst.r += dx; dst.t += dy; dst.b += dy;
	if (rect_and(&dst, limit))
		copy_rect(dst.l - dx, dst.t - dy, dst.r - dx, dst.b - dy, dx, dy);
	else
		set_rect(&dst, 0, 0, 0, 0);
	invalidate_minus(limit, &dst);
}

/*
 * After copying w's pixels from src by dx, dy (to the inside of dst):
 * the windows in front of w overlapping either place. What they hid at
 * src came along, so it's redrawn at its new place; and they are
 * redrawn over the copy.
 */
static void fix_covered(Win *w, const Rect *src, const Rect *dst, int dx, int dy)
{
	Win *x, *s;
	Rect sr, a;

	for (x = w; x->parent; x = x->parent)
		for (s = x->next; s; s = s->next) {
			if (!win_shown(s))
				continue;
			win_screen(s, &sr);
			a = sr;
			if (rect_and(&a, src)) {
				a.l += dx; a.r += dx; a.t += dy; a.b += dy;
				if (rect_and(&a, dst))
					invalidate_screen(&a);
			}
			a = sr;
			if (rect_and(&a, dst))
				invalidate_screen(&a);
		}
}

void scroll_client(Win *w, int dx, int dy)
{
	Rect c, s;
	Win *ch;

	win_client_screen(w, &c);
	for (ch = w->child; ch; ch = ch->next)
		if (win_shown(ch))
			break;
	if (!wm_copy || ch || !visible(w) || !visible_part(w, &s) ||
	    !rect_and(&c, &s) || damage_overlaps(&c)) {
		win_client_screen(w, &c);
		invalidate_screen(&c);
		return;
	}
	copy_within(&c, &c, dx, dy);
	fix_covered(w, &c, &c, dx, dy);
}

void win_move(Win *w, int x, int y, int wd, int ht)
{
	int resized = (w->r.r - w->r.l != wd) || (w->r.b - w->r.t != ht);
	int dx = x - w->r.l, dy = y - w->r.t;
	Rect c, old, oldvis, newr, newvis;
	Win *ch;

	win_screen(w, &old);
	if (wm_copy && !resized && (dx || dy) && visible(w) &&
	    visible_part(w, &oldvis) && !damage_overlaps(&old)) {
		/* copy the window to its new place */
		set_rect(&w->r, x, y, x + wd, y + ht);
		win_screen(w, &newr);
		if (visible_part(w, &newvis)) {
			copy_within(&oldvis, &newvis, dx, dy);
			invalidate_minus(&old, &newr);	/* what it uncovers */
			fix_covered(w, &oldvis, &newvis, dx, dy);
			return;
		}
		set_rect(&w->r, x - dx, y - dy, x - dx + wd, y - dy + ht);
	}
	invalidate(w);
	set_rect(&w->r, x, y, x + wd, y + ht);
	invalidate(w);
	if (resized) {
		for (ch = w->child; ch; ch = ch->next)
			if (ch->state == W_MAX)
				fit_max(ch);
		win_client(w, &c);
		send(w, M_SIZE, c.r, c.b);
	}
}

void win_set_state(Win *w, int st)
{
	Rect c;
	int old = w->state;

	if (old == st)
		return;
	invalidate(w);
	if (old == W_NORMAL)
		w->nr = w->r;
	if (st == W_MIN)
		w->was_max = (old == W_MAX);
	w->state = st;
	if (st == W_MAX)
		fit_max(w);
	else if (st == W_NORMAL)
		w->r = w->nr;
	invalidate(w);
	if (st != W_MIN) {
		win_client(w, &c);
		send(w, M_SIZE, c.r, c.b);
	}
	if (st == W_MIN && w == active) {
		Win *n = next_to_activate(w);
		if (n)
			win_activate(n);
		else {
			active = 0;
			send(w, M_ACTIVATE, 0, 0);
		}
	}
	changed(w);
}

/* the frame: the border, title bar, menu bar and scroll bars */
static void inval_frame(Win *w)
{
	Rect s, c;

	if (w->state == W_MIN || !win_shown(w))
		return;
	win_screen(w, &s);
	win_client_screen(w, &c);
	invalidate_minus(&s, &c);
}

/*
 * A window became active or stopped being: its frame changes colour,
 * and so does what has the keyboard in it (its outline, the selection,
 * the caret). Only that is redrawn, not the whole window (a third of a
 * second for a big one). The control with the keyboard gets M_ACTIVATE
 * too: it can redraw just what shows the keyboard (and return 1), or
 * it is redrawn whole.
 */
static void active_changed(Win *w, int on)
{
	Win *f = w->focus;

	inval_frame(w);
	if (f && !f->dead && win_shown(f) && w->state != W_MIN) {
		inval_frame(f);
		if (!send(f, M_ACTIVATE, on, 0))
			invalidate(f);
	}
}

/* raise w to the top: what was in front of it comes into view */
static void raise_win(Win *w)
{
	Win *s;
	Rect r, a;

	if (w->state != W_MIN && win_shown(w)) {
		win_screen(w, &r);
		for (s = w->next; s; s = s->next) {
			if (!win_shown(s))
				continue;
			win_screen(s, &a);
			if (rect_and(&a, &r))
				invalidate_screen(&a);
		}
	}
	unlink_win(w);
	link_top(w);
}

void win_activate(Win *w)
{
	Win *old;

	if (!w || w == root)
		return;
	w = win_top(w);
	if (w->style & S_NOACTIVATE)
		return;
	if (w == active) {
		/* make sure it is on top anyway */
		Win *n = w->next;
		if (n && (!(n->style & S_TOPMOST) || (w->style & S_TOPMOST)))
			raise_win(w);
		return;
	}
	old = active;
	active = w;
	raise_win(w);
	if (old) {
		active_changed(old, 0);
		send(old, M_ACTIVATE, 0, 0);
	}
	if (!active || active != w)
		return;			/* (the old one did something about it) */
	active_changed(w, 1);
	send(w, M_ACTIVATE, 1, 0);
	changed(w);
}

void win_set_focus(Win *w)
{
	Win *f = win_frame(w), *old;

	if (!f)
		return;
	if (w == f)
		w = 0;
	old = f->focus;
	if (old == w)
		return;
	f->focus = w;
	if (old)
		send(old, M_FOCUS, 0, 0);
	if (w)
		send(w, M_FOCUS, 1, 0);
}

Win *win_focus(void)
{
	Win *f = active;

	if (!f)
		return root;
	return f->focus ? f->focus : f;
}

void set_timer(Win *w, int frames)
{
	w->timer = w->timer_left = frames;
}

static void inval_scrollbar(Win *w, int vert)
{
	Layout l;
	Rect s, r;

	layout(w, &l);
	win_screen(w, &s);
	r = vert ? l.vsb : l.hsb;
	r.l += s.l; r.r += s.l; r.t += s.t; r.b += s.t;
	invalidate_screen(&r);
}

void set_scroll(Win *w, int vert, int pos, int max, int page)
{
	short *p = vert ? &w->vpos : &w->hpos;

	if (max < 0)
		max = 0;
	if (pos > max)
		pos = max;
	if (pos < 0)
		pos = 0;
	if (p[0] == pos && p[1] == max && p[2] == page)
		return;
	p[0] = pos;
	p[1] = max;
	p[2] = page;
	inval_scrollbar(w, vert);
}

void set_pointer(int shape)
{
	if (busy_count)
		shape = PTR_WAIT;
	if (shape != pointer_shape) {
		pointer_shape = shape;
		hw_pointer(shape);
	}
}

void busy(int on)
{
	busy_count += on ? 1 : -1;
	if (busy_count < 0)
		busy_count = 0;
	pointer_shape = -2;
	set_pointer(PTR_ARROW);
}

void beep(void)
{
	hw_beep();
}

void center_window(Win *w, Win *over)
{
	Rect o;
	int wd = w->r.r - w->r.l, ht = w->r.b - w->r.t, x, y;

	if (over && over != root && over->state != W_MIN)
		win_screen(over, &o);
	else
		work_area(&o);
	x = (o.l + o.r - wd) / 2;
	y = (o.t + o.b - ht) / 2;
	work_area(&o);
	if (x + wd > o.r) x = o.r - wd;
	if (y + ht > o.b) y = o.b - ht;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	win_move(w, x, y, wd, ht);
}

/* ---------------------------------------------------------------- */
/* Input                                                             */
/* ---------------------------------------------------------------- */

enum { E_NONE, E_DOWN, E_UP, E_MOVE, E_KEY };
typedef struct { int type, x, y, button, key; unsigned long time; } Event;

#define KEYQ 64
static int keyq[KEYQ], kq_head, kq_tail;
static struct hw_input pend;
static int have_pend;

static void push_key(int k)
{
	int n = (kq_head + 1) & (KEYQ - 1);

	if (n != kq_tail) {
		keyq[kq_head] = k;
		kq_head = n;
	}
}

/* the modifiers of an xterm style sequence: 2 Shift, 3 Alt, 5 Ctrl ... */
static int modifiers(int m)
{
	int k = 0;

	if (m < 2)
		return 0;
	m--;
	if (m & 1) k |= K_SHIFT;
	if (m & 2) k |= K_ALT;
	if (m & 4) k |= K_CTRL;
	return k;
}

static void parse_keys(const unsigned char *b, int n)
{
	int i = 0, c, alt, p[3], np, k;

	while (i < n) {
		c = b[i++];
		if (c != 27) {
			if (c == 127)
				c = K_BS;
			else if (c == '\n')
				c = K_ENTER;
			push_key(c);
			continue;
		}
		alt = 0;
		if (i >= n) {
			push_key(K_ESC);
			continue;
		}
		if (b[i] == 27) {
			alt = K_ALT;
			i++;
			if (i >= n) {
				push_key(K_ALT | K_ESC);
				continue;
			}
		}
		if (b[i] == '[') {
			i++;
			p[0] = p[1] = p[2] = 0;
			np = 0;
			for (;;) {
				while (i < n && b[i] >= '0' && b[i] <= '9')
					p[np] = p[np] * 10 + b[i++] - '0';
				if (i < n && b[i] == ';' && np < 2) {
					np++;
					i++;
					continue;
				}
				break;
			}
			if (i >= n)
				break;
			c = b[i++];
			k = 0;
			switch (c) {
			case 'A': k = K_UP; break;
			case 'B': k = K_DOWN; break;
			case 'C': k = K_RIGHT; break;
			case 'D': k = K_LEFT; break;
			case 'H': k = K_HOME; break;
			case 'F': k = K_END; break;
			case 'P': case 'Q': case 'R': case 'S':	/* F1 - F4 with modifiers */
				k = K_F1 + c - 'P';
				break;
			case 'Z': k = K_SHIFT | K_TAB; break;
			case '~':
				switch (p[0]) {
				case 1: k = K_HOME; break;
				case 2: k = K_INS; break;
				case 3: k = K_DEL; break;
				case 4: k = K_END; break;
				case 5: k = K_PGUP; break;
				case 6: k = K_PGDN; break;
				case 15: k = K_F1 + 4; break;
				case 17: k = K_F1 + 5; break;
				case 18: k = K_F1 + 6; break;
				case 19: k = K_F1 + 7; break;
				case 20: k = K_F1 + 8; break;
				case 21: k = K_F1 + 9; break;
				case 23: k = K_F1 + 10; break;
				case 24: k = K_F1 + 11; break;
				case 27:
					/* a key with modifiers it can't otherwise
					 * show (Ctrl+Shift+S): 27;modifiers;code */
					k = p[2];
					if (k >= 'A' && k <= 'Z')
						k += 32;
					if (k)
						k |= modifiers(p[1]);
					p[1] = 0;
					break;
				}
				break;
			}
			if (k) {
				k |= modifiers(p[1]);
				push_key(k | alt);
			}
			continue;
		}
		if (b[i] == 'O' && i + 1 < n) {
			c = b[i + 1];
			if (c >= 'P' && c <= 'S') {
				i += 2;
				push_key((K_F1 + c - 'P') | alt);
				continue;
			}
		}
		/* Alt+key */
		c = b[i++];
		if (c >= 'A' && c <= 'Z')
			c += 32;
		if (c == 127)
			c = K_BS;
		push_key(K_ALT | c);
	}
}

static int last_pad;

static int poll_event(Event *e)
{
	struct hw_input in;
	unsigned char kb[32];
	int n, changed, bit;

	if (kq_tail != kq_head) {
		e->type = E_KEY;
		e->key = keyq[kq_tail];
		kq_tail = (kq_tail + 1) & (KEYQ - 1);
		return 1;
	}
	if (have_pend || hw_input(&in) == 1) {
		if (have_pend)
			in = pend;
		else if (swap_buttons)
			in.buttons = ((in.buttons & B_LEFT) ? B_RIGHT : 0) |
				     ((in.buttons & B_RIGHT) ? B_LEFT : 0);
		have_pend = 0;
		mouse_mods = ((in.pad & 0x4000) ? K_CTRL : 0) | ((in.pad & 0x2000) ? K_SHIFT : 0);
		/* Start on the pad: the application launcher */
		if ((in.pad & 0x80) && !(last_pad & 0x80))
			push_key(K_START);
		last_pad = in.pad;
		ptr_x = in.x;
		ptr_y = in.y;
		changed = in.buttons ^ buttons;
		if (changed) {
			bit = (changed & B_LEFT) ? B_LEFT : B_RIGHT;
			e->type = (in.buttons & bit) ? E_DOWN : E_UP;
			e->button = bit;
			e->x = in.x;
			e->y = in.y;
			e->time = in.time;
			buttons ^= bit;
			if (buttons != in.buttons) {
				pend = in;
				have_pend = 1;
			}
			return 1;
		}
		return poll_event(e);
	}
	/* The kernel makes an event when Start is pressed but not when it's
	 * let go: take that from the state here, or the next press would
	 * look like Start still held, until the pointer moved. */
	last_pad = in.pad;
	mouse_mods = ((in.pad & 0x4000) ? K_CTRL : 0) | ((in.pad & 0x2000) ? K_SHIFT : 0);
	if (in.x != ptr_x || in.y != ptr_y) {
		ptr_x = in.x;
		ptr_y = in.y;
		e->type = E_MOVE;
		e->x = ptr_x;
		e->y = ptr_y;
		return 1;
	}
	/* (every byte makes at most one key: read what fits in the queue) */
	n = KEYQ - 1 - ((kq_head - kq_tail) & (KEYQ - 1));
	n = hw_keys((char *)kb, n < (int)sizeof kb ? n : (int)sizeof kb);
	if (n > 0) {
		parse_keys(kb, n);
		if (kq_tail != kq_head)
			return poll_event(e);
	}
	return 0;
}

static unsigned long last_tick;

static void walk_timers(Win *w, int el)
{
	Win *c, *next;

	if (w->timer > 0 && !w->dead) {
		w->timer_left -= el;
		if (w->timer_left <= 0) {
			w->timer_left = w->timer;
			send(w, M_TIMER, 0, 0);
		}
	}
	for (c = w->child; c; c = next) {
		next = c->next;
		walk_timers(c, el);
	}
}

static int next_timer(Win *w, int best)
{
	Win *c;

	if (w->timer > 0 && w->timer_left < best)
		best = w->timer_left;
	for (c = w->child; c; c = c->next)
		best = next_timer(c, best);
	return best;
}

static void idle(void)
{
	unsigned long now = hw_frames();
	int el = (int)(now - last_tick);

	if (el > 0) {
		last_tick = now;
		walk_timers(root, el);
	}
	repaint_now();
	if (!depth)
		free_dead();
	hw_flush();
}

/* wait for an event; with timeout >= 0, give up after that many frames */
static int get_event(Event *e, int do_idle, int timeout)
{
	unsigned long start = hw_frames();
	int t;

	for (;;) {
		if (poll_event(e))
			return 1;
		if (do_idle) {
			idle();
			if (poll_event(e))
				return 1;
		} else
			hw_flush();
		if (timeout >= 0 && (long)(hw_frames() - start) >= timeout)
			return 0;
		t = do_idle ? next_timer(root, 60) : 60;
		if (timeout >= 0 && t > timeout)
			t = timeout;
		if (t < 1)
			t = 1;
		hw_wait(t);
	}
}

/* ---------------------------------------------------------------- */
/* Moving and sizing                                                 */
/* ---------------------------------------------------------------- */

static int min_width(Win *w)
{
	int m = 2 * bsize(w) + 40, i;

	for (i = HT_MIN; i <= HT_CLOSE; i++)
		if (has_cap_button(w, i))
			m += BTN + 2;
	return m;
}

static int min_height(Win *w)
{
	return 2 * bsize(w) + ((w->style & S_CAPTION) ? CAP_H : 0) +
	       (w->menu ? MENU_H : 0) + 8;
}

static int size_pointer(int ht)
{
	switch (ht) {
	case HT_LEFT: case HT_RIGHT: return PTR_SIZE_WE;
	case HT_TOP: case HT_BOTTOM: return PTR_SIZE_NS;
	case HT_TOPLEFT: case HT_BOTTOMRIGHT: return PTR_SIZE_NWSE;
	case HT_TOPRIGHT: case HT_BOTTOMLEFT: return PTR_SIZE_NESW;
	}
	return PTR_ARROW;
}

/*
 * Where a window dragged against an edge of the screen goes: the top
 * edge maximizes it, the left and right edges give it that half of the
 * screen. 0 = nowhere.
 */
enum { SNAP_NONE, SNAP_MAX, SNAP_LEFT, SNAP_RIGHT };

static int snap_at(Win *w, int x, int y)
{
	if (w->parent != root || !(w->style & S_THICK))
		return SNAP_NONE;
	if (y <= 0)
		return SNAP_MAX;
	if (x <= 0)
		return SNAP_LEFT;
	if (x >= SCR_W - 1)
		return SNAP_RIGHT;
	return SNAP_NONE;
}

static void snap_rect(int snap, Rect *r)
{
	work_area(r);
	if (snap == SNAP_LEFT)
		r->r = r->r / 2;
	else if (snap == SNAP_RIGHT)
		r->l = r->r / 2;
}

/*
 * Moving: an outline follows the pointer, and the window is moved at the
 * end; or, with move_outline off, the window itself follows it (copying
 * its pixels). Sizing: an outline follows it, and the window is sized
 * at the end. keyboard: started from the window menu (arrows, Enter,
 * Esc). Returns 1 if the window was moved or sized.
 */
static int track(Win *w, int ht, int keyboard)
{
	Rect start, r, bounds, pr, sr;
	int sx = ptr_x, sy = ptr_y, drawn = 0, done = 0, ok = 1;
	int mw = min_width(w), mh = min_height(w), moved = 0, snap = SNAP_NONE;
	int moving = (ht == HT_CAPTION), started = keyboard;
	int outline = !moving || move_outline;
	Event e;

	repaint_now();
	win_screen(w, &start);
	r = start;
	if (w->parent)
		win_client_screen(w->parent, &pr);
	else
		set_rect(&pr, 0, 0, SCR_W, SCR_H);
	bounds = pr;
	if (keyboard) {
		/* put the pointer in the middle of the title bar / bottom right */
		if (moving)
			sx = (r.l + r.r) / 2, sy = r.t + 6;
		else
			sx = r.r - 2, sy = r.b - 2;
		hw_warp(sx, sy);
		ptr_x = sx;
		ptr_y = sy;
		set_pointer(moving ? PTR_ARROW : PTR_SIZE_NWSE);
	}
	if (outline && keyboard) {
		xor_frame(r.l, r.t, r.r, r.b, 2);
		drawn = 1;
	}
	hw_flush();
	while (!done) {
		int x, y;
		if (!get_event(&e, 0, -1))
			continue;
		x = ptr_x;
		y = ptr_y;
		if (e.type == E_UP && e.button == B_LEFT && !keyboard)
			done = 1;
		else if (e.type == E_DOWN && keyboard)
			done = 1;
		else if (e.type == E_KEY) {
			int k = e.key & ~(K_CTRL | K_SHIFT);
			if (k == K_ESC) {
				ok = 0;
				done = 1;
			} else if (k == K_ENTER)
				done = 1;
			else if (keyboard && (k == K_UP || k == K_DOWN || k == K_LEFT || k == K_RIGHT)) {
				x += (k == K_RIGHT) ? 4 : (k == K_LEFT) ? -4 : 0;
				y += (k == K_DOWN) ? 4 : (k == K_UP) ? -4 : 0;
				if (x < 0) x = 0;
				if (y < 0) y = 0;
				if (x >= SCR_W) x = SCR_W - 1;
				if (y >= SCR_H) y = SCR_H - 1;
				hw_warp(x, y);
				ptr_x = x;
				ptr_y = y;
			} else
				continue;
		} else if (e.type != E_MOVE)
			continue;
		if (done && e.type != E_UP)
			break;		/* (let go: but where it was let go counts) */
		if (!started && abs(x - sx) <= 1 && abs(y - sy) <= 1)
			continue;
		started = 1;
		{
			Rect n = start;
			int dx = x - sx, dy = y - sy;
			if (moving) {
				int ns;
				/* keep a bit of the title bar reachable */
				if (n.t + dy < bounds.t) dy = bounds.t - n.t;
				if (n.t + dy > bounds.b - 8) dy = bounds.b - 8 - n.t;
				if (n.l + dx > bounds.r - 16) dx = bounds.r - 16 - n.l;
				if (n.r + dx < bounds.l + 16) dx = bounds.l + 16 - n.r;
				n.l += dx; n.r += dx; n.t += dy; n.b += dy;
				/* against an edge: show where it would go */
				ns = keyboard ? SNAP_NONE : snap_at(w, x, y);
				if (ns != snap) {
					if (snap)
						xor_frame(sr.l, sr.t, sr.r, sr.b, 2);
					snap = ns;
					if (snap) {
						snap_rect(snap, &sr);
						xor_frame(sr.l, sr.t, sr.r, sr.b, 2);
					}
				}
				if (outline) {
					/* (xor: the two outlines can cross) */
					if (!drawn) {
						xor_frame(n.l, n.t, n.r, n.b, 2);
						drawn = 1;
						r = n;
					} else if (memcmp(&n, &r, sizeof n)) {
						xor_frame(r.l, r.t, r.r, r.b, 2);
						xor_frame(n.l, n.t, n.r, n.b, 2);
						r = n;
					}
				} else if (memcmp(&n, &r, sizeof n)) {
					if (snap)
						xor_frame(sr.l, sr.t, sr.r, sr.b, 2);
					win_move(w, n.l - pr.l, n.t - pr.t, n.r - n.l, n.b - n.t);
					repaint_now();
					if (snap)
						xor_frame(sr.l, sr.t, sr.r, sr.b, 2);
					r = n;
				}
			} else {
				if (keyboard)
					ht = HT_BOTTOMRIGHT;
				if (ht == HT_LEFT || ht == HT_TOPLEFT || ht == HT_BOTTOMLEFT) {
					n.l += dx;
					if (n.r - n.l < mw) n.l = n.r - mw;
				}
				if (ht == HT_RIGHT || ht == HT_TOPRIGHT || ht == HT_BOTTOMRIGHT) {
					n.r += dx;
					if (n.r - n.l < mw) n.r = n.l + mw;
				}
				if (ht == HT_TOP || ht == HT_TOPLEFT || ht == HT_TOPRIGHT) {
					n.t += dy;
					if (n.b - n.t < mh) n.t = n.b - mh;
				}
				if (ht == HT_BOTTOM || ht == HT_BOTTOMLEFT || ht == HT_BOTTOMRIGHT) {
					n.b += dy;
					if (n.b - n.t < mh) n.b = n.t + mh;
				}
				if (!drawn) {
					xor_frame(n.l, n.t, n.r, n.b, 2);
					drawn = 1;
					r = n;
				} else if (memcmp(&n, &r, sizeof n)) {
					xor_frame(r.l, r.t, r.r, r.b, 2);
					xor_frame(n.l, n.t, n.r, n.b, 2);
					r = n;
				}
			}
			hw_flush();
		}
	}
	if (drawn)
		xor_frame(r.l, r.t, r.r, r.b, 2);
	if (snap)
		xor_frame(sr.l, sr.t, sr.r, sr.b, 2);
	if (moving) {
		if (!ok && memcmp(&r, &start, sizeof r)) {
			if (!outline)
				win_move(w, start.l - pr.l, start.t - pr.t, start.r - start.l, start.b - start.t);
		} else if (ok && snap == SNAP_MAX) {
			w->nr = start;
			win_set_state(w, W_MAX);
		} else if (ok && snap) {
			/* half the screen; restoring brings back its size */
			snap_rect(snap, &sr);
			win_move(w, sr.l, sr.t, sr.r - sr.l, sr.b - sr.t);
		} else if (ok && outline && memcmp(&r, &start, sizeof r))
			win_move(w, r.l - pr.l, r.t - pr.t, r.r - r.l, r.b - r.t);
		moved = memcmp(&r, &start, sizeof r) != 0;
	} else if (ok && drawn && memcmp(&r, &start, sizeof r)) {
		win_move(w, r.l - pr.l, r.t - pr.t, r.r - r.l, r.b - r.t);
		moved = 1;
	}
	set_pointer(PTR_ARROW);
	return moved;
}

/*
 * Dragging a maximized window's title bar: once the pointer moves, the
 * window gets its size back, under the pointer, and is moved from there.
 * 0 if the button was let go first.
 */
static int unmaximize_drag(Win *w)
{
	int sx = ptr_x, sy = ptr_y, wd, ht, x, y;
	Event e;

	for (;;) {
		if (!get_event(&e, 0, -1))
			continue;
		if (e.type == E_UP || e.type == E_KEY)
			return 0;
		if (e.type == E_MOVE && (abs(ptr_x - sx) > 3 || abs(ptr_y - sy) > 3))
			break;
	}
	wd = w->nr.r - w->nr.l;
	ht = w->nr.b - w->nr.t;
	/* the same part of the title bar under the pointer */
	x = ptr_x - (int)((long)wd * sx / SCR_W);
	y = ptr_y - (bsize(w) + CAP_H / 2);
	if (y < 0)
		y = 0;
	set_rect(&w->nr, x, y, x + wd, y + ht);
	win_set_state(w, W_NORMAL);
	repaint_now();
	hw_flush();
	return 1;
}

/* a title bar button held down: returns 1 if released over it */
static int track_caption_button(Win *w, int ht)
{
	Rect s;
	Event e;
	int in = 1, now;

	win_screen(w, &s);
	caption_pressed_win = w;
	caption_pressed = ht;
	inval_cap_button(w, ht);
	repaint_now();
	for (;;) {
		if (!get_event(&e, 0, -1))
			continue;
		if (e.type == E_UP && e.button == B_LEFT)
			break;
		if (e.type == E_KEY && e.key == K_ESC) {
			in = 0;
			break;
		}
		now = nc_hit(w, ptr_x - s.l, ptr_y - s.t) == ht;
		if (now != in) {
			in = now;
			caption_pressed = in ? ht : HT_NONE;
			inval_cap_button(w, ht);
			repaint_now();
		}
	}
	caption_pressed_win = 0;
	caption_pressed = HT_NONE;
	inval_cap_button(w, ht);
	return in;
}

/* ---------------------------------------------------------------- */
/* Scroll bars                                                       */
/* ---------------------------------------------------------------- */

/* clicking the track pages (held: again and again, until the slider gets
 * to the pointer); dragging the slider scrolls */
static void track_scroll(Win *w, int vert)
{
	Layout l;
	Rect s, r;
	int msg = vert ? M_VSCROLL : M_HSCROLL, part, pos, len, t, tl, delay = 20;
	int grab = 0, max = vert ? w->vmax : w->hmax;
	Event e;

	if (max <= 0)
		return;
	win_screen(w, &s);
	layout(w, &l);
	r = vert ? l.vsb : l.hsb;
	r.l += s.l; r.r += s.l; r.t += s.t; r.b += s.t;
	len = (vert ? r.b - r.t : r.r - r.l) - 2;
	pos = (vert ? ptr_y - r.t : ptr_x - r.l) - 1;
	thumb(len, vert ? w->vpos : w->hpos, max, vert ? w->vpage : w->hpage, &t, &tl);
	if (pos < t)
		part = SB_PAGEUP;
	else if (pos >= t + tl)
		part = SB_PAGEDOWN;
	else {
		part = SB_THUMB;
		grab = pos - t;
		sb_drag_win = w;
		sb_drag_vert = vert;
		inval_scrollbar(w, vert);
	}
	if (part != SB_THUMB)
		send(w, msg, part, 0);
	repaint_now();
	hw_flush();
	for (;;) {
		if (get_event(&e, 0, part == SB_THUMB ? -1 : delay)) {
			if (e.type == E_UP && e.button == B_LEFT)
				break;
			if (part == SB_THUMB && e.type == E_MOVE) {
				int span = len - tl, np;
				int p = (vert ? ptr_y - r.t : ptr_x - r.l) - 1 - grab;
				if (span <= 0)
					continue;
				if (p < 0) p = 0;
				if (p > span) p = span;
				np = (int)(((long)p * max + span / 2) / span);
				send(w, msg, SB_THUMB, np);
				repaint_now();
				hw_flush();
			}
			continue;
		}
		/* held down: repeat */
		delay = 3;
		{
			int cur = vert ? w->vpos : w->hpos;
			int pp = (vert ? ptr_y - r.t : ptr_x - r.l) - 1;
			thumb(len, cur, max, vert ? w->vpage : w->hpage, &t, &tl);
			if ((part == SB_PAGEUP && pp >= t) || (part == SB_PAGEDOWN && pp < t + tl))
				continue;
		}
		send(w, msg, part, 0);
		repaint_now();
		hw_flush();
	}
	if (sb_drag_win) {
		sb_drag_win = 0;
		if (!w->dead)
			inval_scrollbar(w, vert);
	}
}

/* ---------------------------------------------------------------- */
/* Menus                                                             */
/* ---------------------------------------------------------------- */

static MenuItem sys_items[] = {
	{ "&Move", SC_MOVE, 0 },
	{ "&Resize", SC_SIZE, 0 },
	{ "Mi&nimize", SC_MINIMIZE, 0 },
	{ "Ma&ximize", SC_MAXIMIZE, 0 },
	{ 0, 0, 0 },
	{ "&Close\tAlt+F4", SC_CLOSE, 0 },
};
static MenuItem dlg_sys_items[] = {
	{ "&Move", SC_MOVE, 0 },
	{ 0, 0, 0 },
	{ "&Close", SC_CLOSE, 0 },
};
static Menu sys_menu;
static Rect sys_box;			/* clicking here again quickly: */
static int sys_dbl_cmd;			/* this command (close) */
static unsigned long sys_time;

static Menu *system_menu(Win *w)
{
	int i;

	if (w->style & S_DIALOG) {
		sys_menu.items = dlg_sys_items;
		sys_menu.n = COUNT(dlg_sys_items);
		return &sys_menu;
	}
	for (i = 0; i < COUNT(sys_items); i++) {
		sys_items[i].flags = 0;
		switch (sys_items[i].id) {
		case SC_MOVE: if (w->state == W_MAX) sys_items[i].flags = MF_GRAY; break;
		case SC_SIZE: if (w->state != W_NORMAL || !(w->style & S_THICK)) sys_items[i].flags = MF_GRAY; break;
		case SC_MINIMIZE: if (!(w->style & S_MINBOX)) sys_items[i].flags = MF_GRAY; break;
		case SC_MAXIMIZE:
			if (!(w->style & S_MAXBOX))
				sys_items[i].flags = MF_GRAY;
			else if (w->state == W_MAX)
				sys_items[i].flags = MF_CHECK;
			break;
		}
	}
	sys_menu.items = sys_items;
	sys_menu.n = COUNT(sys_items);
	return &sys_menu;
}

#define ITEM_H		11
#define SEP_H		5

typedef struct {
	Menu *m;
	Rect r;			/* screen */
	int sel;
} Popup;

static int popup_item_y(Popup *p, int i)
{
	int k, y = p->r.t + 3;

	for (k = 0; k < i; k++)
		y += p->m->items[k].text ? ITEM_H : SEP_H;
	return y;
}

static void popup_layout(Popup *p, int x, int y)
{
	int i, w = 60, h = 6, tw, sw;
	const char *tab;

	for (i = 0; i < p->m->n; i++) {
		MenuItem *it = &p->m->items[i];
		if (!it->text) {
			h += SEP_H;
			continue;
		}
		h += ITEM_H;
		tw = text_mn_w(it->text, F_UI);
		tab = strchr(it->text, '\t');
		sw = tab ? text_w(tab + 1, F_UI) + 14 : 0;
		if (tw + sw + 26 > w)
			w = tw + sw + 26;
	}
	if (x + w > SCR_W) x = SCR_W - w;
	if (y + h > SCR_H) y = SCR_H - h;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	set_rect(&p->r, x, y, x + w, y + h);
}

/* item i (or the whole menu, i < 0) */
static void popup_draw_item(Popup *p, int i)
{
	MenuItem *it = &p->m->items[i];
	int y = popup_item_y(p, i), c;
	const char *tab;

	if (!it->text) {
		hline(p->r.l + 5, p->r.r - 5, y + 2, C_LINE);
		return;
	}
	c = (it->flags & MF_GRAY) ? C_GRAY : C_WHITE;
	round_fill(p->r.l + 2, y, p->r.r - 2, y + ITEM_H, (i == p->sel) ? C_SELECT : C_BG);
	if (it->flags & MF_CHECK)
		draw_icon(p->r.l + 4, y + 1, small_check, 8);
	text_mn(p->r.l + 15, y + 2, it->text, c, F_UI);
	tab = strchr(it->text, '\t');
	if (tab)
		text(p->r.r - 7 - text_w(tab + 1, F_UI), y + 2, tab + 1,
		     (it->flags & MF_GRAY) ? C_GRAY : C_SILVER, F_UI);
}

static void popup_draw(Popup *p)
{
	int i;

	gfx_screen();
	fill(p->r.l + 1, p->r.t + 1, p->r.r - 1, p->r.b - 1, C_BG);
	round_frame(p->r.l, p->r.t, p->r.r, p->r.b, C_GRAY);
	for (i = 0; i < p->m->n; i++)
		popup_draw_item(p, i);
}

/* the selection moves from item old to p->sel: just those two */
static void popup_select(Popup *p, int sel)
{
	int old = p->sel;

	if (sel == old)
		return;
	p->sel = sel;
	gfx_screen();
	if (old >= 0)
		popup_draw_item(p, old);
	if (sel >= 0)
		popup_draw_item(p, sel);
}

static int popup_hit(Popup *p, int x, int y)
{
	int i, iy;

	if (!in_rect(&p->r, x, y))
		return -2;
	for (i = 0; i < p->m->n; i++) {
		iy = popup_item_y(p, i);
		if (y >= iy && y < iy + (p->m->items[i].text ? ITEM_H : SEP_H))
			return p->m->items[i].text ? i : -1;
	}
	return -1;
}

static void popup_close(Popup *p)
{
	if (p->m) {
		invalidate_screen(&p->r);
		p->m = 0;
	}
}

static int bar_hit(Win *w, int x, int y)
{
	Rect s, r;
	int i;

	if (!w->menu)
		return -1;
	win_screen(w, &s);
	for (i = 0; i < w->menu->n; i++) {
		menu_item_rect(w, i, &r);
		if (in_rect(&r, x - s.l, y - s.t))
			return i;
	}
	return -1;
}

/* the menu bar's part of the screen */
static void inval_bar(Win *w)
{
	Layout l;
	Rect s, r;

	layout(w, &l);
	win_screen(w, &s);
	r = l.menu;
	r.l += s.l; r.r += s.l; r.t += s.t; r.b += s.t;
	invalidate_screen(&r);
}

/*
 * Track a menu. owner gets M_INITMENU and the command.
 * With a menu bar: start = the menu to open. Without (single != 0):
 * single pops up at (x, y). by_key: opened from the keyboard.
 * Returns the chosen id, or 0.
 */
static int track_menu(Win *owner, int start, Menu *single, int x, int y,
		      int by_key, int held)
{
	Popup p;
	Event e;
	int cur = start, result = 0, done = 0, i, h, dragged = 0, k;
	/* a menu that opens under the pointer while the button is held (a
	 * right click near the bottom of the screen): letting go without
	 * moving leaves it open, rather than choosing what is under it */
	int fresh = held && single;
	Rect s;

	memset(&p, 0, sizeof p);
	win_screen(owner, &s);
	menu_owner = single ? 0 : owner;
	for (;;) {
		/* open menu number cur */
		if (!p.m) {
			Menu *m;
			int px = x, py = y;
			if (single)
				m = single;
			else {
				Rect r;
				m = &owner->menu->menus[cur];
				menu_cur = cur;
				menu_item_rect(owner, cur, &r);
				px = s.l + r.l;
				py = s.t + r.b;
				inval_bar(owner);
				send(owner, M_INITMENU, cur, 0);
			}
			repaint_now();
			p.m = m;
			p.sel = by_key ? 0 : -1;
			while (by_key && p.sel < m->n && !m->items[p.sel].text)
				p.sel++;
			popup_layout(&p, px, py);
			popup_draw(&p);
			hw_flush();
		}
		if (done)
			break;
		if (!get_event(&e, 0, -1))
			continue;
		switch (e.type) {
		case E_MOVE:
			i = single ? -1 : bar_hit(owner, ptr_x, ptr_y);
			if (i >= 0 && i != cur) {
				popup_close(&p);
				cur = i;
				break;
			}
			h = popup_hit(&p, ptr_x, ptr_y);
			if (h == -2 && !held)
				break;
			if (h < -1)
				h = -1;
			popup_select(&p, h);
			if (held)
				dragged = 1;
			break;
		case E_DOWN:
			held = 1;
			dragged = 0;
			fresh = 0;
			i = single ? -1 : bar_hit(owner, ptr_x, ptr_y);
			if (i >= 0) {
				if (i != cur) {
					popup_close(&p);
					cur = i;
				} else
					done = 1;	/* its title again: close */
				break;
			}
			h = popup_hit(&p, ptr_x, ptr_y);
			if (h == -2) {
				if (single && sys_dbl_cmd && in_rect(&sys_box, ptr_x, ptr_y) &&
				    e.time - sys_time < dbl_time)
					result = sys_dbl_cmd;
				done = 1;	/* clicked outside: close */
				break;
			}
			popup_select(&p, h);
			break;
		case E_UP:
			held = 0;
			if (fresh && !dragged) {
				fresh = 0;
				break;
			}
			fresh = 0;
			h = popup_hit(&p, ptr_x, ptr_y);
			if (h >= 0) {
				if (!(p.m->items[h].flags & MF_GRAY)) {
					result = p.m->items[h].id;
					done = 1;
				}
			} else if (h == -2 && dragged) {
				i = single ? -1 : bar_hit(owner, ptr_x, ptr_y);
				if (i < 0)
					done = 1;
			}
			break;
		case E_KEY:
			k = e.key;
			if (k == K_ESC || k == (K_ALT | K_ESC) || k == (K_F1 + 9)) {
				done = 1;
			} else if ((k == K_LEFT || k == K_RIGHT) && !single) {
				popup_close(&p);
				cur = (cur + (k == K_RIGHT ? 1 : owner->menu->n - 1)) % owner->menu->n;
				by_key = 1;
			} else if (k == K_UP || k == K_DOWN) {
				int n = p.m->n, d = (k == K_DOWN) ? 1 : n - 1, j;
				i = p.sel < 0 ? (k == K_DOWN ? n - 1 : 0) : p.sel;
				for (j = 0; j < n; j++) {
					i = (i + d) % n;
					if (p.m->items[i].text)
						break;
				}
				popup_select(&p, i);
			} else if (k == K_ENTER || k == ' ') {
				if (p.sel >= 0 && !(p.m->items[p.sel].flags & MF_GRAY)) {
					result = p.m->items[p.sel].id;
					done = 1;
				}
			} else {
				int c = k & ~K_ALT;
				if (c >= 'A' && c <= 'Z')
					c += 32;
				for (i = 0; i < p.m->n; i++)
					if (p.m->items[i].text && mnemonic(p.m->items[i].text) == c &&
					    !(p.m->items[i].flags & MF_GRAY)) {
						result = p.m->items[i].id;
						done = 1;
						break;
					}
			}
			break;
		}
		hw_flush();
		if (done) {
			popup_close(&p);
			break;
		}
	}
	popup_close(&p);
	menu_owner = 0;
	menu_cur = -1;
	if (!single && !owner->dead)
		inval_bar(owner);
	repaint_now();
	hw_flush();
	return result;
}

int popup_menu(Win *owner, Menu *m, int x, int y)
{
	return track_menu(owner, 0, m, x, y, 0, buttons != 0);
}

static void open_system_menu(Win *w, int by_key, int x, int y)
{
	Rect s;
	int id;

	win_screen(w, &s);
	sys_dbl_cmd = 0;
	if (x < 0) {
		x = s.l + bsize(w);
		y = s.t + bsize(w) + CAP_H;
		if (!by_key) {
			/* double clicking the icon closes the window */
			sys_time = last_click_time;
			set_rect(&sys_box, s.l, s.t, s.l + bsize(w) + 14, s.t + bsize(w) + CAP_H);
			sys_dbl_cmd = SC_CLOSE;
		}
	}
	id = track_menu(w, 0, system_menu(w), x, y, by_key, buttons != 0);
	sys_dbl_cmd = 0;
	if (id && !w->dead) {
		if (id == SC_MAXIMIZE && w->state == W_MAX)
			id = SC_RESTORE;
		send(w, M_COMMAND, id, 0);
	}
}

void window_menu(Win *w, int x, int y)
{
	open_system_menu(w, 0, x, y);
}

static void open_menu(Win *w, int i, int by_key)
{
	int id = track_menu(w, i, 0, 0, 0, by_key, buttons != 0);

	if (id && !w->dead)
		send(w, M_COMMAND, id, 0);
}

/* ---------------------------------------------------------------- */
/* Dispatching                                                       */
/* ---------------------------------------------------------------- */

static void client_point(Win *w, int x, int y, int *cx, int *cy)
{
	int ox, oy;

	client_origin(w, &ox, &oy);
	*cx = x - ox;
	*cy = y - oy;
}

/* a click outside the open popup (the launcher) closes it: 1 = the
 * click is used up by that */
static int close_popups(Win *w)
{
	Win *c, *top = win_top(w);
	int closed = 0;

	if (top && (top->style & S_NOACTIVATE))
		return 0;		/* (the panel: it knows what to do) */
	for (c = root->child; c; c = c->next)
		if ((c->style & S_POPUP) && !c->dead && win_shown(c) && c != top) {
			send(c, M_CLOSE, 0, 0);
			closed = 1;
		}
	return closed && w == root;
}

static void mouse_move(void);

static void mouse_down(Event *e)
{
	int ht, cx, cy, dbl;
	Win *w = find_hit(root, e->x, e->y, &ht);

	if (modal && !is_child_of(w, modal)) {
		beep();
		win_activate(modal);
		return;
	}
	if (close_popups(w))
		return;
	if (w->style & S_DISABLED)
		return;
	if (e->button == B_RIGHT) {
		if (w != root && !(win_top(w)->style & S_NOACTIVATE))
			win_activate(w);
		if (ht == HT_CLIENT) {
			client_point(w, e->x, e->y, &cx, &cy);
			capture = w;
			capture_button = B_RIGHT;
			send(w, M_RDOWN, cx, cy);
			if (!(buttons & B_RIGHT))
				capture = 0;
		} else if (ht == HT_CAPTION || ht == HT_SYSMENU)
			open_system_menu(w, 0, e->x, e->y);
		return;
	}

	dbl = (w == last_click_win && ht == last_click_ht &&
	       e->time - last_click_time < dbl_time &&
	       abs(e->x - last_click_x) < 6 && abs(e->y - last_click_y) < 6);
	last_click_win = dbl ? 0 : w;
	last_click_ht = ht;
	last_click_time = e->time;
	last_click_x = e->x;
	last_click_y = e->y;

	if (w != root && !(win_top(w)->style & S_NOACTIVATE))
		win_activate(w);

	switch (ht) {
	case HT_CAPTION:
		if (dbl && (w->style & S_MAXBOX))
			win_set_state(w, w->state == W_MAX ? W_NORMAL : W_MAX);
		else if (w->state != W_MAX)
			track(w, HT_CAPTION, 0);
		else if (w->parent == root && unmaximize_drag(w))
			track(w, HT_CAPTION, 0);
		return;
	case HT_SYSMENU:
		if (dbl) {
			send(w, M_COMMAND, SC_CLOSE, 0);
			return;
		}
		open_system_menu(w, 0, -1, -1);
		return;
	case HT_MIN:
		if (track_caption_button(w, HT_MIN))
			send(w, M_COMMAND, SC_MINIMIZE, 0);
		mouse_move();		/* (what is under the pointer now) */
		return;
	case HT_MAX:
		if (track_caption_button(w, HT_MAX))
			send(w, M_COMMAND, w->state == W_MAX ? SC_RESTORE : SC_MAXIMIZE, 0);
		mouse_move();
		return;
	case HT_CLOSE:
		if (track_caption_button(w, HT_CLOSE))
			send(w, M_COMMAND, SC_CLOSE, 0);
		mouse_move();
		return;
	case HT_MENU:
		{
			int i = bar_hit(w, e->x, e->y);
			if (i >= 0)
				open_menu(w, i, 0);
		}
		return;
	case HT_VSCROLL:
	case HT_HSCROLL:
		track_scroll(w, ht == HT_VSCROLL);
		return;
	case HT_CLIENT:
		if ((w->style & S_TABSTOP) && w != root)
			win_set_focus(w);
		client_point(w, e->x, e->y, &cx, &cy);
		capture = w;
		capture_button = B_LEFT;
		send(w, dbl ? M_LDBL : M_LDOWN, cx, cy);
		if (!(buttons & B_LEFT))
			capture = 0;	/* (a menu or dialog had the button up) */
		return;
	case HT_BORDER:
		return;
	default:
		if (ht >= HT_LEFT && sizable(w))
			track(w, ht, 0);
		return;
	}
}

static void mouse_up(Event *e)
{
	int cx, cy;
	Win *w = capture;

	if (!w || e->button != capture_button)
		return;
	capture = 0;
	client_point(w, e->x, e->y, &cx, &cy);
	send(w, e->button == B_LEFT ? M_LUP : M_RUP, cx, cy);
}

/* the title bar button under the pointer is drawn lit */
static void set_cap_hover(Win *w, int ht)
{
	if (w == cap_hover_win && ht == cap_hover_ht)
		return;
	if (cap_hover_win && !cap_hover_win->dead) {
		Win *o = cap_hover_win;
		cap_hover_win = 0;
		inval_cap_button(o, cap_hover_ht);
	}
	cap_hover_win = w;
	cap_hover_ht = ht;
	if (w)
		inval_cap_button(w, ht);
}

static void set_hover(Win *w)
{
	Win *old = hover_win;

	if (w == old)
		return;
	hover_win = w;
	if (old && !old->dead) {
		old->hover = 0;
		send(old, M_HOVER, 0, 0);
	}
	if (w) {
		w->hover = 1;
		send(w, M_HOVER, 1, 0);
	}
}

static void mouse_move(void)
{
	int ht, cx, cy, shape;
	Win *w;

	if (capture) {
		client_point(capture, ptr_x, ptr_y, &cx, &cy);
		send(capture, M_MOVE, cx, cy);
		return;
	}
	w = find_hit(root, ptr_x, ptr_y, &ht);
	shape = PTR_ARROW;
	if (modal && !is_child_of(w, modal)) {
		set_cap_hover(0, 0);
		set_hover(0);
	} else {
		set_cap_hover((ht >= HT_MIN && ht <= HT_CLOSE) ? w : 0, ht);
		set_hover(ht == HT_CLIENT ? w : 0);
		if (ht >= HT_LEFT && sizable(w))
			shape = size_pointer(ht);
		else if (ht == HT_CLIENT) {
			client_point(w, ptr_x, ptr_y, &cx, &cy);
			shape = send(w, M_CURSOR, cx, cy);
			if (shape <= 0)
				shape = PTR_ARROW;
		}
	}
	set_pointer(shape);
}

/* Alt+Tab: the window used before this one (the windows are kept in the
 * order they were last used); Alt+Shift+Tab: the one used longest ago */
static void switch_window(int back)
{
	Win *c, *pick = 0;

	if (modal)
		return;
	for (c = root->child; c; c = c->next) {
		if (c == active || (c->style & (S_HIDDEN | S_NOTASK | S_NOACTIVATE)) || c->dead)
			continue;
		if (!back || !pick)
			pick = c;
	}
	if (pick) {
		if (pick->state == W_MIN)
			win_set_state(pick, pick->was_max ? W_MAX : W_NORMAL);
		win_activate(pick);
	}
}

static void key(int k)
{
	Win *f, *top = active;

	if (k == (K_ALT | K_TAB) || k == (K_ALT | K_SHIFT | K_TAB)) {
		switch_window(k & K_SHIFT);
		return;
	}
	if (k == K_START || k == (K_ALT | K_F1) || k == (K_CTRL | K_ESC)) {
		if (!modal)
			launcher_toggle();
		return;
	}
	if (top && k == (K_ALT | (K_F1 + 3))) {
		send(top, M_COMMAND, SC_CLOSE, 0);
		return;
	}
	if (top && (k == (K_ALT | ' ') || k == (K_ALT | (K_F1 + 2)))) {
		open_system_menu(top, 1, -1, -1);
		return;
	}
	if (top && top->menu && !modal && (k == (K_F1 + 9) || ((k & K_ALT) && (k & 0xFF) > ' ' &&
						!(k & (K_CTRL | K_SHIFT)) && (k & 0xFF00) == K_ALT))) {
		int i, c = k & 0xFF;
		if (k == K_F1 + 9) {
			open_menu(top, 0, 1);
			return;
		}
		for (i = 0; i < top->menu->n; i++)
			if (mnemonic(top->menu->menus[i].title) == c) {
				open_menu(top, i, 1);
				return;
			}
	}
	for (f = win_focus(); f; f = f->parent)
		if (send(f, M_KEY, k, 0))
			return;
}

static void dispatch(Event *e)
{
	switch (e->type) {
	case E_MOVE: mouse_move(); break;
	case E_DOWN: mouse_down(e); break;
	case E_UP: mouse_up(e); break;
	case E_KEY: key(e->key); break;
	}
}

void pump(int do_idle)
{
	Event e;

	if (get_event(&e, do_idle, -1))
		dispatch(&e);
}

void run(void)
{
	while (!quit)
		pump(1);
}

int dialog_run(Win *dlg)
{
	Win *old_modal = modal, *owner = dlg->owner;
	int result;

	modal = dlg;
	depth++;
	win_activate(dlg);
	while (!dlg->done && !quit && !dlg->dead)
		pump(1);
	depth--;
	modal = old_modal;
	result = dlg->result;
	win_destroy(dlg);
	if (owner && !owner->dead && win_shown(win_top(owner)))
		win_activate(win_top(owner));
	return result;
}

void dialog_end(Win *dlg, int result)
{
	dlg->result = result;
	dlg->done = 1;
}

/* ---------------------------------------------------------------- */
/* Default behaviour                                                 */
/* ---------------------------------------------------------------- */

static Win *next_tab(Win *dlg, Win *from, int back)
{
	Win *c, *list[40];
	int n = 0, cur = -1;

	for (c = dlg->child; c && n < 40; c = c->next)
		if ((c->style & S_TABSTOP) && !(c->style & (S_HIDDEN | S_DISABLED))) {
			if (c == from)
				cur = n;
			list[n++] = c;
		}
	if (!n)
		return 0;
	if (cur < 0)
		return list[0];
	return list[(cur + (back ? n - 1 : 1)) % n];
}

static Win *default_button(Win *dlg)
{
	Win *c;

	for (c = dlg->child; c; c = c->next)
		if ((c->style & S_DEFAULT) && !(c->style & (S_HIDDEN | S_DISABLED)))
			return c;
	return 0;
}

int def_proc(Win *w, int msg, int a, int b)
{
	switch (msg) {
	case M_CLOSE:
		if (w->style & S_DIALOG)
			send(w, M_COMMAND, ID_CANCEL, 0);
		else
			win_destroy(w);
		return 1;
	case M_COMMAND:
		switch (a) {
		case SC_RESTORE:
			win_set_state(w, (w->state == W_MIN && w->was_max) ? W_MAX : W_NORMAL);
			win_activate(w);
			return 1;
		case SC_MINIMIZE: win_set_state(w, W_MIN); return 1;
		case SC_MAXIMIZE: win_set_state(w, W_MAX); win_activate(w); return 1;
		case SC_CLOSE: send(w, M_CLOSE, 0, 0); return 1;
		case SC_MOVE: track(w, HT_CAPTION, 1); return 1;
		case SC_SIZE: track(w, HT_BOTTOMRIGHT, 1); return 1;
		case SC_SWITCH: launcher_toggle(); return 1;
		}
		if ((w->style & S_DIALOG) && (a == ID_OK || a == ID_CANCEL)) {
			dialog_end(w, a);
			return 1;
		}
		return 0;
	case M_KEY:
		if (w->style & S_DIALOG) {
			Win *f = win_focus(), *d;
			if (a == K_TAB || a == (K_SHIFT | K_TAB)) {
				Win *n = next_tab(w, f, a & K_SHIFT);
				if (n)
					win_set_focus(n);
				return 1;
			}
			if (a == K_ENTER) {
				d = (f && f != w && f->proc != def_proc && (f->style & S_TABSTOP) &&
				     send(f, M_CLICK, 1, 0)) ? 0 : default_button(w);
				if (d)
					send(d, M_CLICK, 0, 0);
				else if (!f || f == w)
					send(w, M_COMMAND, ID_OK, 0);
				return 1;
			}
			if (a == K_ESC) {
				send(w, M_COMMAND, ID_CANCEL, 0);
				return 1;
			}
		}
		return 0;
	case M_CURSOR:
		return PTR_ARROW;
	}
	return 0;
}

static int root_proc(Win *w, int msg, int a, int b)
{
	if (msg == M_PAINT) {
		fill(0, 0, SCR_W, SCR_H, C_INDIGO);
		return 1;
	}
	return 0;
}

/*
 * The screen changes size (System Settings, Display): maximized windows
 * fill the new one, the others keep their place on the TV if they can,
 * or are moved onto the screen (and made smaller if they have to be and
 * can be).
 */
static void shift_rect(Rect *r, int d)
{
	set_rect(r, r->l + d, r->t + d, r->r + d, r->b + d);
}

int screen_margin;

void set_screen_margin(int m)
{
	int copy = wm_copy, d = screen_margin - m;
	Win *w;
	Rect r;

	if (m == screen_margin)
		return;
	screen_margin = m;
	hw_margin(m);
	set_rect(&root->r, 0, 0, SCR_W, SCR_H);
	wm_copy = 0;
	desktop_resize();
	for (w = root->child; w; w = w->next) {
		if (w->style & S_TOPMOST)
			continue;
		shift_rect(&w->nr, d);
		fit_screen(&w->nr, w->style & S_THICK);
		if (w->state == W_MAX) {
			fit_max(w);
			win_client(w, &r);
			send(w, M_SIZE, r.r, r.b);
		} else if (w->state == W_MIN)
			w->r = w->nr;
		else {
			r = w->r;
			shift_rect(&r, d);
			fit_screen(&r, w->style & S_THICK);
			win_move(w, r.l, r.t, r.r - r.l, r.b - r.t);
		}
	}
	wm_copy = copy;
	invalidate(root);
}

/* ---------------------------------------------------------------- */
/* Start up                                                          */
/* ---------------------------------------------------------------- */

void wm_init(void)
{
	root = calloc(1, sizeof *root);
	screen_margin = DEFAULT_MARGIN;
	hw_margin(screen_margin);
	set_rect(&root->r, 0, 0, SCR_W, SCR_H);
	root->bg = -1;
	root->proc = root_proc;
	strcpy(root->text, "Desktop");
	invalidate(root);
	last_tick = hw_frames();
	set_pointer(PTR_ARROW);
}
