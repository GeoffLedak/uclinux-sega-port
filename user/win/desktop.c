/*
 * desktop.c -- the desktop: the wallpaper and its icons, the panel along
 * the bottom (the application launcher, quick launch icons and the task
 * manager, a button with icon and title for each window) and the
 * application launcher itself
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "win.h"

/* ---------------------------------------------------------------- */
/* The applications                                                  */
/* ---------------------------------------------------------------- */

enum { CAT_FAV, CAT_ALL, CAT_GAMES, CAT_GRAPHICS, CAT_SYSTEM, CAT_UTIL, CAT_HELP, NCATS };

static const char *const cat_names[NCATS] = {
	"Favorites", "All Applications", "Games", "Graphics", "System", "Utilities", "Help",
};

typedef struct {
	const char *name;
	const char *about;		/* (searched too) */
	const unsigned char *icon;
	void (*start)(void);
	char cat, fav;
} App;

static void start_editor(void) { app_notepad(0); }

static const App apps[] = {
	{ "File Manager", "files folders home", icon_filemgr, app_home, CAT_SYSTEM, 1 },
	{ "System Settings", "colors mouse display date time wallpaper", icon_control, app_control, CAT_SYSTEM, 1 },
	{ "Text Editor", "notepad write text", icon_notepad, start_editor, CAT_UTIL, 1 },
	{ "Calculator", "sums", icon_calc, app_calc, CAT_UTIL, 1 },
	{ "Clock", "time", icon_clock, app_clock, CAT_UTIL, 0 },
	{ "Paint", "draw pictures", icon_paint, app_paint, CAT_GRAPHICS, 0 },
	{ "Mines", "game", icon_mines, app_mines, CAT_GAMES, 0 },
	{ "Puzzle", "game fifteen", icon_puzzle, app_puzzle, CAT_GAMES, 0 },
	{ "Read Me", "help", icon_readme, app_readme, CAT_HELP, 1 },
	/* (found only by searching) */
	{ "Run Command...", "run program shell", icon_terminal, run_dialog, NCATS, 0 },
	{ "Leave...", "log out logout quit exit shut down", icon_leave, leave_dialog, NCATS, 0 },
};
#define NAPPS	COUNT(apps)

static void start_app(const App *a)
{
	if (a->cat == NCATS) {
		a->start();		/* (a dialog: no hourglass while it's open) */
		return;
	}
	busy(1);
	repaint_now();
	hw_flush();
	a->start();
	busy(0);
}

void app_home(void)
{
	app_filemgr("/");
}

/* ---------------------------------------------------------------- */
/* The wallpaper                                                     */
/* ---------------------------------------------------------------- */

/*
 * The wallpaper is worked out once (and again if the screen changes
 * size) as runs on each row: each a span of x and a long of 8 pixels
 * to repeat across it, which is how the frame buffer is laid out. Two
 * colours mixed in a fixed pattern give the shades between them, so a
 * row of a shade is still one long repeated. The runs of a row don't
 * overlap, so drawing it writes each long once, and the tiles are
 * marked changed once for the whole area.
 */
#define RUNS	10

typedef struct {
	short x0, x1;
	u32 cv;
} Run;

static Run *wp_runs;			/* RUNS a row */
static unsigned char *wp_nruns;
static int wp_h, wp_w;
int wallpaper;
const char *const wallpaper_names[WALLPAPERS] = { "Ribbons", "Dusk", "Plain" };

/* colour a mixed with b: level 0 (all b) - 4 (all a), for row y */
static u32 mix(int a, int b, int level, int y)
{
	static const unsigned char bayer[2][2] = { { 0, 2 }, { 3, 1 } };
	u32 v = 0;
	int x;

	for (x = 0; x < 8; x++)
		v = (v << 4) | (bayer[y & 1][x & 1] < level ? a : b);
	return v;
}

/* row y gets cv from x0 to x1, over what it had there */
static void add_run(int y, int x0, int x1, u32 cv)
{
	Run *row = &wp_runs[y * RUNS], out[RUNS + 2], t;
	int n = 0, i, k;

	if (x0 < 0) x0 = 0;
	if (x1 > wp_w) x1 = wp_w;
	if (x0 >= x1)
		return;
	for (i = 0; i < wp_nruns[y]; i++) {
		Run r = row[i];
		if (r.x1 <= x0 || r.x0 >= x1) {
			out[n++] = r;
			continue;
		}
		if (r.x0 < x0) {
			out[n] = r;
			out[n++].x1 = x0;
		}
		if (r.x1 > x1) {
			out[n] = r;
			out[n++].x0 = x1;
		}
	}
	out[n].x0 = x0;
	out[n].x1 = x1;
	out[n++].cv = cv;
	/* in order, joining neighbours of the same colour */
	for (i = 1; i < n; i++)
		for (k = i; k > 0 && out[k - 1].x0 > out[k].x0; k--) {
			t = out[k];
			out[k] = out[k - 1];
			out[k - 1] = t;
		}
	for (i = k = 0; i < n; i++)
		if (k && out[k - 1].cv == out[i].cv && out[k - 1].x1 == out[i].x0)
			out[k - 1].x1 = out[i].x1;
		else
			out[k++] = out[i];
	if (k > RUNS)
		k = RUNS;
	memcpy(row, out, k * sizeof *row);
	wp_nruns[y] = k;
}

static void make_wallpaper(void)
{
	int y, h = SCR_H, w = SCR_W, lv, x;

	free(wp_runs);
	free(wp_nruns);
	wp_runs = malloc(h * RUNS * sizeof(Run));
	wp_nruns = calloc(h, 1);
	wp_h = h;
	wp_w = w;
	if (!wp_runs || !wp_nruns) {
		wp_h = 0;
		return;
	}
	for (y = 0; y < h; y++) {
		/* the sky: indigo, darker towards the top */
		lv = 4 * y / h + 1;
		if (wallpaper == 2)
			add_run(y, 0, w, C_INDIGO * 0x11111111u);
		else
			add_run(y, 0, w, mix(C_INDIGO, C_BLACK, lv > 4 ? 4 : lv, y));
		if (wallpaper == 1) {
			/* dusk: a glow along the bottom */
			if (y > h * 3 / 5)
				add_run(y, 0, w, mix(C_PURPLE, C_INDIGO, (y - h * 3 / 5) * 6 / h, y));
			continue;
		}
		if (wallpaper != 0)
			continue;
		/* ribbons: two bands rising to the right, each with a light edge */
		x = (h - y) * 3 / 2 - 40;
		add_run(y, x - 70, x, mix(C_PURPLE, C_INDIGO, 1, y));
		add_run(y, x, x + 3, C_PURPLE * 0x11111111u);
		x = (h - y) * 3 / 2 + 60;
		add_run(y, x - 26, x, mix(C_BLUE, C_INDIGO, 1, y));
		add_run(y, x, x + 2, C_BLUE * 0x11111111u);
	}
}

void set_wallpaper(int i)
{
	wallpaper = i;
	make_wallpaper();
	invalidate(root);
}

/* draw the wallpaper inside the clip (the desktop is drawn in screen
 * coordinates) */
static void paint_wallpaper(void)
{
	int y, i, x0, x1, l = clip.l, r = clip.r;
	Run *run;

	if (wp_h != SCR_H || wp_w != SCR_W)
		make_wallpaper();
	if (!wp_h) {
		fill(0, 0, SCR_W, SCR_H, C_INDIGO);
		return;
	}
	for (y = clip.t; y < clip.b; y++) {
		run = &wp_runs[y * RUNS];
		for (i = wp_nruns[y]; i > 0; i--, run++) {
			x0 = run->x0 > l ? run->x0 : l;
			x1 = run->x1 < r ? run->x1 : r;
			if (x0 < x1)
				fill_span(x0, x1, y, run->cv);
		}
	}
	mark_dirty(clip.l, clip.t, clip.r, clip.b);
}

/* ---------------------------------------------------------------- */
/* Desktop icons                                                     */
/* ---------------------------------------------------------------- */

#define DI_W	52
#define DI_H	40

typedef struct {
	const char *name;
	const unsigned char *icon;
	void (*open)(void);
} DeskIcon;

static const DeskIcon desk_icons[] = {
	{ "Home", icon_home, app_home },
	{ "Text Editor", icon_notepad, start_editor },
	{ "Read Me", icon_readme, app_readme },
};
static int desk_sel = -1;

static int desk_icon_at(int x, int y)
{
	int i = y / DI_H;

	if (x < 2 || x >= 2 + DI_W || y < 4 || i >= COUNT(desk_icons))
		return -1;
	return i;
}

static void inval_desk_icon(int i)
{
	Rect r;

	if (i < 0)
		return;
	set_rect(&r, 0, i * DI_H, DI_W + 6, (i + 1) * DI_H + 4);
	invalidate_screen(&r);
}

enum { DM_SETTINGS = 1, DM_RUN, DM_LEAVE };

static MenuItem desk_items[] = {
	{ "Configure Desktop and &Wallpaper...", DM_SETTINGS, 0 },
	{ "&Run Command...\tAlt+F2", DM_RUN, 0 },
	{ 0, 0, 0 },
	{ "&Leave...", DM_LEAVE, 0 },
};
static Menu desk_menu = { 0, desk_items, COUNT(desk_items) };

static int desktop_proc(Win *w, int msg, int a, int b)
{
	int i;

	switch (msg) {
	case M_PAINT:
		paint_wallpaper();
		if (clip.l >= DI_W + 6)
			return 1;		/* (the icons are on the left) */
		for (i = 0; i < COUNT(desk_icons); i++)
			if (i * DI_H + DI_H + 4 > clip.t && i * DI_H < clip.b)
				draw_icon_label(4, i * DI_H + 6, DI_W - 4, desk_icons[i].icon,
						desk_icons[i].name, i == desk_sel, 1);
		return 1;
	case M_LDOWN:
	case M_LDBL:
		i = desk_icon_at(a, b);
		if (i != desk_sel) {
			inval_desk_icon(desk_sel);
			inval_desk_icon(i);
			desk_sel = i;
		}
		if (msg == M_LDBL && i >= 0) {
			busy(1);
			repaint_now();
			hw_flush();
			desk_icons[i].open();
			busy(0);
		}
		return 1;
	case M_RDOWN:
		switch (popup_menu(w, &desk_menu, a, b)) {
		case DM_SETTINGS: app_control(); break;
		case DM_RUN: run_dialog(); break;
		case DM_LEAVE: leave_dialog(); break;
		}
		return 1;
	case M_KEY:
		/* (when no window is open) */
		if (a == K_UP || a == K_DOWN) {
			i = desk_sel + (a == K_DOWN ? 1 : -1);
			if (i < 0) i = 0;
			if (i >= COUNT(desk_icons)) i = COUNT(desk_icons) - 1;
			inval_desk_icon(desk_sel);
			inval_desk_icon(i);
			desk_sel = i;
			return 1;
		}
		if (a == K_ENTER && desk_sel >= 0) {
			desk_icons[desk_sel].open();
			return 1;
		}
		return 0;
	}
	return 0;
}

/* ---------------------------------------------------------------- */
/* The panel                                                         */
/* ---------------------------------------------------------------- */

#define SLOT		18		/* the launcher and quick launch icons */
#define TASK_X		(1 + (1 + NQUICK) * SLOT + 5)
#define TASK_MAX	100		/* the widest a task button gets */
#define MAXTASKS	24

static const App *const quick[] = { &apps[1], &apps[2], &apps[0] };
#define NQUICK		COUNT(quick)

static Win *panel, *launcher;
static Win *tasks[MAXTASKS];
static int ntasks;
static int hot = -1, pressed = -1;	/* items: 0 launcher, 1.. quick, 100.. tasks */
#define ITEM_TASK	100

/* the windows with task buttons, in the order they were opened */
static void update_tasks(void)
{
	Win *list[MAXTASKS], *c;
	int n = 0, i, k;

	for (i = 0; i < ntasks; i++)
		for (c = root->child; c; c = c->next)
			if (c == tasks[i]) {
				list[n++] = c;
				break;
			}
	for (c = root->child; c && n < MAXTASKS; c = c->next) {
		if (c->dead || (c->style & (S_NOTASK | S_TOPMOST | S_DIALOG | S_HIDDEN)))
			continue;
		for (k = 0; k < n; k++)
			if (list[k] == c)
				break;
		if (k == n)
			list[n++] = c;
	}
	/* (and drop any that went hidden or became something else) */
	for (i = k = 0; i < n; i++)
		if (!(list[i]->style & (S_NOTASK | S_HIDDEN)))
			list[k++] = list[i];
	memcpy(tasks, list, k * sizeof *list);
	ntasks = k;
}

static int task_w(void)
{
	Rect c;
	int w;

	win_client(panel, &c);
	if (!ntasks)
		return TASK_MAX;
	w = (c.r - TASK_X - 1) / ntasks;
	return w > TASK_MAX ? TASK_MAX : w;
}

static void item_rect(int item, Rect *r)
{
	if (item >= ITEM_TASK) {
		int w = task_w(), x = TASK_X + (item - ITEM_TASK) * w;
		set_rect(r, x, 1, x + w - 2, PANEL_H);
	} else
		set_rect(r, 1 + item * SLOT, 1, 1 + (item + 1) * SLOT, PANEL_H);
}

static int item_at(int x, int y)
{
	int i, w;

	if (y < 1)
		return -1;
	if (x >= 1 && x < 1 + (1 + NQUICK) * SLOT)
		return (x - 1) / SLOT;
	w = task_w();
	if (x >= TASK_X && w > 0) {
		i = (x - TASK_X) / w;
		if (i < ntasks && (x - TASK_X) % w < w - 2)
			return ITEM_TASK + i;
	}
	return -1;
}

static void inval_item(int item)
{
	Rect r;

	if (item < 0 || !panel)
		return;
	item_rect(item, &r);
	invalidate_client(panel, r.l, r.t, r.r, r.b);
}

void panel_update(void)
{
	Rect c;

	if (!panel || panel->dead)
		return;
	update_tasks();
	win_client(panel, &c);
	invalidate_client(panel, TASK_X, 0, c.r, c.b);
	if (hot >= ITEM_TASK + ntasks)
		hot = -1;
	if (pressed >= ITEM_TASK + ntasks)
		pressed = -1;
	inval_item(0);			/* (the launcher's button: open or not) */
}

static void paint_task(int i, const Rect *r)
{
	Win *w = tasks[i];
	int mini = (w->state == W_MIN), act = (w == active);
	int lit = (hot == ITEM_TASK + i) || (pressed == ITEM_TASK + i);

	if (act) {
		round_fill(r->l, r->t + 1, r->r, r->b - 1, C_SELECT);
		hline(r->l + 1, r->r - 1, r->t + 1, C_ACCENT);
	} else if (lit)
		round_fill(r->l, r->t + 1, r->r, r->b - 1, C_GRAY);
	else if (!mini)
		round_fill(r->l, r->t + 1, r->r, r->b - 1, C_LINE);
	draw_icon(r->l + 2, r->t, w->icon ? w->icon : icon_terminal, 16);
	text_fit(r->l + 21, r->t + 5, w->text, r->r - r->l - 24, mini ? C_SILVER : C_WHITE, F_NORMAL);
}

static int panel_proc(Win *w, int msg, int a, int b)
{
	Rect r, c;
	int i;

	switch (msg) {
	case M_PAINT:
		win_client(w, &c);
		hline(0, c.r, 0, C_LINE);
		for (i = 0; i < 1 + NQUICK; i++) {
			item_rect(i, &r);
			if (org_x + r.r <= clip.l || org_x + r.l >= clip.r)
				continue;
			if (i == pressed || (i == 0 && launcher))
				round_fill(r.l, r.t + 1, r.r, r.b - 1, C_SELECT);
			else if (i == hot)
				round_fill(r.l, r.t + 1, r.r, r.b - 1, C_LINE);
			draw_icon(r.l + 1, r.t, i ? quick[i - 1]->icon : icon_launcher, 16);
		}
		for (i = 0; i < ntasks; i++) {
			item_rect(ITEM_TASK + i, &r);
			if (org_x + r.r > clip.l && org_x + r.l < clip.r)
				paint_task(i, &r);
		}
		return 1;
	case M_CURSOR:
		i = item_at(a, b);
		if (i != hot) {
			inval_item(hot);
			inval_item(i);
			hot = i;
		}
		return PTR_ARROW;
	case M_HOVER:
		if (!a && hot >= 0) {
			inval_item(hot);
			hot = -1;
		}
		return 1;
	case M_LDOWN:
	case M_LDBL:
		pressed = item_at(a, b);
		inval_item(pressed);
		if (pressed == 0) {
			/* (straight away, like a menu) */
			pressed = -1;
			launcher_toggle();
		}
		return 1;
	case M_MOVE:
		if (pressed >= 0 && item_at(a, b) != pressed) {
			inval_item(pressed);
			pressed = -1;
		}
		return 1;
	case M_LUP:
		i = pressed;
		pressed = -1;
		inval_item(i);
		if (i < 0 || item_at(a, b) != i)
			return 1;
		if (i >= ITEM_TASK) {
			Win *t = tasks[i - ITEM_TASK];
			if (t->state == W_MIN) {
				win_set_state(t, t->was_max ? W_MAX : W_NORMAL);
				win_activate(t);
			} else if (t == active)
				win_set_state(t, W_MIN);
			else
				win_activate(t);
		} else if (i > 0)
			start_app(quick[i - 1]);
		return 1;
	case M_RDOWN:
		i = item_at(a, b);
		if (i >= ITEM_TASK) {
			Win *t = tasks[i - ITEM_TASK];
			Rect s;
			win_client_screen(w, &s);
			if (t->state == W_MIN)
				win_set_state(t, t->was_max ? W_MAX : W_NORMAL);
			win_activate(t);
			repaint_now();
			window_menu(t, s.l + a, s.t);
		}
		return 1;
	}
	return def_proc(w, msg, a, b);
}

void desktop_resize(void)
{
	if (panel)
		set_rect(&panel->r, 0, SCR_H - PANEL_H, SCR_W, SCR_H);
	panel_h = panel ? PANEL_H : 0;
	if (launcher)
		send(launcher, M_CLOSE, 0, 0);
	desk_sel = -1;
	make_wallpaper();
}

/* ---------------------------------------------------------------- */
/* The application launcher                                          */
/* ---------------------------------------------------------------- */

#define L_W		218
#define L_H		152
#define HEAD_H		20		/* the search field */
#define FOOT_H		18		/* Run Command and Leave */
#define CAT_W		86
#define CAT_ROW		12
#define APP_ROW		18
#define APPS_Y		HEAD_H
#define APPS_H		(L_H - 2 - HEAD_H - FOOT_H)

typedef struct {
	int cat;
	char search[24];
	int list[NAPPS], n;		/* the applications shown */
	int sel;			/* (in list) */
	int hot_cat, hot_app, hot_foot;
	int caret;
} Launcher;

enum { FOOT_RUN = 1, FOOT_LEAVE };

static int lower(int c)
{
	return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int contains(const char *s, const char *what)
{
	int i, k;

	for (i = 0; s[i]; i++) {
		for (k = 0; what[k] && s[i + k] && lower(s[i + k]) == lower(what[k]); k++)
			;
		if (!what[k])
			return 1;
	}
	return 0;
}

static void l_fill(Launcher *l)
{
	int i;

	l->n = 0;
	for (i = 0; i < NAPPS; i++) {
		const App *a = &apps[i];
		if (l->search[0] ? (contains(a->name, l->search) || contains(a->about, l->search))
		    : l->cat == CAT_ALL || (l->cat == CAT_FAV ? a->fav : a->cat == l->cat))
			l->list[l->n++] = i;
	}
	if (l->cat == CAT_ALL && !l->search[0]) {
		/* by name */
		int j, t;
		for (i = 1; i < l->n; i++)
			for (j = i; j > 0 && strcmp(apps[l->list[j - 1]].name, apps[l->list[j]].name) > 0; j--) {
				t = l->list[j];
				l->list[j] = l->list[j - 1];
				l->list[j - 1] = t;
			}
	}
	if (l->sel >= l->n)
		l->sel = l->n - 1;
	if (l->sel < 0 && l->n)
		l->sel = 0;
}

static void foot_rect(int which, Rect *r)
{
	int y = L_H - 2 - FOOT_H + 2;

	if (which == FOOT_RUN)
		set_rect(r, 4, y, 4 + 86, y + FOOT_H - 4);
	else
		set_rect(r, L_W - 2 - 4 - 52, y, L_W - 2 - 4, y + FOOT_H - 4);
}

static void l_paint(Win *w, Launcher *l)
{
	Rect c, r;
	int i, y;

	win_client(w, &c);
	/* the search field */
	round_fill(4, 3, c.r - 4, HEAD_H - 3, C_BLACK);
	round_frame(4, 3, c.r - 4, HEAD_H - 3, C_ACCENT);
	draw_icon(8, 6, small_search, 8);
	if (l->search[0]) {
		int x = text(20, 6, l->search, C_WHITE, F_NORMAL);
		if (l->caret)
			vline(x, 5, 15, C_WHITE);
	} else {
		text(20, 6, "Search...", C_GRAY, F_NORMAL);
		if (l->caret)
			vline(19, 5, 15, C_WHITE);
	}
	/* the categories */
	for (i = 0; i < NCATS; i++) {
		y = APPS_Y + 2 + i * CAT_ROW;
		if (i == l->cat && !l->search[0])
			round_fill(3, y, CAT_W - 2, y + CAT_ROW - 1, C_SELECT);
		else if (i == l->hot_cat)
			round_fill(3, y, CAT_W - 2, y + CAT_ROW - 1, C_LINE);
		text_fit(7, y + 2, cat_names[i], CAT_W - 12, C_WHITE, F_NORMAL);
	}
	vline(CAT_W, APPS_Y + 2, APPS_Y + APPS_H - 2, C_LINE);
	/* the applications */
	for (i = 0; i < l->n; i++) {
		const App *a = &apps[l->list[i]];
		y = APPS_Y + 2 + i * APP_ROW;
		if (y + APP_ROW > APPS_Y + APPS_H)
			break;
		if (i == l->sel)
			round_fill(CAT_W + 3, y, c.r - 3, y + APP_ROW - 1, C_SELECT);
		else if (i == l->hot_app)
			round_fill(CAT_W + 3, y, c.r - 3, y + APP_ROW - 1, C_LINE);
		draw_icon(CAT_W + 5, y + 1, a->icon, 16);
		text_fit(CAT_W + 25, y + 5, a->name, c.r - CAT_W - 30, C_WHITE, F_NORMAL);
	}
	if (!l->n)
		text(CAT_W + 8, APPS_Y + 8, "Nothing found", C_SILVER, F_NORMAL);
	/* the foot: Run Command and Leave */
	hline(0, c.r, c.b - FOOT_H, C_LINE);
	foot_rect(FOOT_RUN, &r);
	if (l->hot_foot == FOOT_RUN)
		round_fill(r.l, r.t, r.r, r.b, C_LINE);
	draw_icon(r.l + 3, r.t + 3, small_program, 8);
	text(r.l + 15, r.t + 3, "Run Command...", C_WHITE, F_NORMAL);
	foot_rect(FOOT_LEAVE, &r);
	if (l->hot_foot == FOOT_LEAVE)
		round_fill(r.l, r.t, r.r, r.b, C_LINE);
	draw_icon(r.l + 3, r.t + 3, small_power, 8);
	text(r.l + 15, r.t + 3, "Leave...", C_WHITE, F_NORMAL);
}

/* what is at (x, y): 1 = category *n, 2 = application *n, 3 = foot *n */
static int l_hit(Win *w, Launcher *l, int x, int y, int *n)
{
	Rect r;

	if (y >= APPS_Y + 2 && y < APPS_Y + APPS_H) {
		if (x < CAT_W) {
			*n = (y - APPS_Y - 2) / CAT_ROW;
			return *n < NCATS ? 1 : 0;
		}
		*n = (y - APPS_Y - 2) / APP_ROW;
		return *n < l->n ? 2 : 0;
	}
	for (*n = FOOT_RUN; *n <= FOOT_LEAVE; (*n)++) {
		foot_rect(*n, &r);
		if (in_rect(&r, x, y))
			return 3;
	}
	(void)w;
	return 0;
}

static void l_set_cat(Win *w, Launcher *l, int cat)
{
	if (cat == l->cat && !l->search[0])
		return;
	l->cat = cat;
	l->search[0] = 0;
	l->sel = 0;
	l_fill(l);
	invalidate(w);
}

static void l_launch(Win *w, Launcher *l, int i)
{
	const App *a;

	if (i < 0 || i >= l->n)
		return;
	a = &apps[l->list[i]];
	send(w, M_CLOSE, 0, 0);
	start_app(a);
}

static void l_foot(Win *w, int which)
{
	send(w, M_CLOSE, 0, 0);
	repaint_now();
	if (which == FOOT_RUN)
		run_dialog();
	else
		leave_dialog();
}

static int launcher_proc(Win *w, int msg, int a, int b)
{
	Launcher *l = w->data;
	int kind, n, len;

	switch (msg) {
	case M_PAINT:
		l_paint(w, l);
		return 1;
	case M_CURSOR:
		kind = l_hit(w, l, a, b, &n);
		if (kind == 1 && n != l->cat && !l->search[0])
			l_set_cat(w, l, n);	/* (categories open as the pointer goes by) */
		if ((kind == 1 ? n : -1) != l->hot_cat || (kind == 2 ? n : -1) != l->hot_app ||
		    (kind == 3 ? n : 0) != l->hot_foot) {
			l->hot_cat = kind == 1 ? n : -1;
			l->hot_app = kind == 2 ? n : -1;
			l->hot_foot = kind == 3 ? n : 0;
			invalidate(w);
		}
		return PTR_ARROW;
	case M_HOVER:
		if (!a && (l->hot_cat >= 0 || l->hot_app >= 0 || l->hot_foot)) {
			l->hot_cat = l->hot_app = -1;
			l->hot_foot = 0;
			invalidate(w);
		}
		return 1;
	case M_LDOWN:
	case M_LDBL:
		kind = l_hit(w, l, a, b, &n);
		if (kind == 1)
			l_set_cat(w, l, n);
		else if (kind == 2)
			l_launch(w, l, n);
		else if (kind == 3)
			l_foot(w, n);
		return 1;
	case M_TIMER:
		l->caret = !l->caret;
		invalidate_client(w, 18, 4, w->r.r - w->r.l - 6, HEAD_H - 4);
		return 1;
	case M_KEY:
		len = strlen(l->search);
		switch (a) {
		case K_ESC:
			send(w, M_CLOSE, 0, 0);
			return 1;
		case K_ENTER:
			l_launch(w, l, l->sel);
			return 1;
		case K_UP:
		case K_DOWN:
			n = l->sel + (a == K_DOWN ? 1 : -1);
			if (n >= 0 && n < l->n) {
				l->sel = n;
				invalidate(w);
			}
			return 1;
		case K_LEFT:
		case K_RIGHT:
			if (!l->search[0])
				l_set_cat(w, l, (l->cat + (a == K_RIGHT ? 1 : NCATS - 1)) % NCATS);
			return 1;
		case K_BS:
			if (len) {
				l->search[len - 1] = 0;
				l->sel = 0;
				l_fill(l);
				invalidate(w);
			}
			return 1;
		}
		if (a >= ' ' && a < 127 && len < (int)sizeof l->search - 1) {
			l->search[len] = a;
			l->search[len + 1] = 0;
			l->sel = 0;
			l->caret = 1;
			l_fill(l);
			invalidate(w);
			return 1;
		}
		return 0;
	case M_ACTIVATE:
		if (!a)
			send(w, M_CLOSE, 0, 0);	/* something else was chosen */
		return 1;
	case M_CLOSE:
		win_destroy(w);
		return 1;
	case M_DESTROY:
		if (launcher == w)
			launcher = 0;
		inval_item(0);
		free(l);
		return 1;
	}
	return def_proc(w, msg, a, b);
}

void launcher_toggle(void)
{
	Launcher *l;
	int h = L_H;

	if (launcher) {
		send(launcher, M_CLOSE, 0, 0);
		return;
	}
	l = calloc(1, sizeof *l);
	if (!l)
		return;
	l->cat = CAT_FAV;
	l->hot_cat = l->hot_app = -1;
	l->caret = 1;
	l_fill(l);
	if (h > SCR_H - PANEL_H)
		h = SCR_H - PANEL_H;
	launcher = win_create(root, 0, SCR_H - PANEL_H - h, L_W, h,
			      S_BORDER | S_POPUP | S_TOPMOST | S_NOTASK, "Application Launcher",
			      launcher_proc, l);
	if (!launcher) {
		free(l);
		return;
	}
	set_timer(launcher, 30);
	inval_item(0);
}

/* ---------------------------------------------------------------- */
/* Run Command and Leave                                             */
/* ---------------------------------------------------------------- */

void run_dialog(void)
{
	char buf[128];

	buf[0] = 0;
	if (input_box(active, "Run Command", "Program to run (in /bin, or a path):", buf, sizeof buf) &&
	    buf[0] && run_program(buf) < 0)
		msgbox(active, "Run Command", "Cannot run the program.", MB_OK | MB_STOP);
}

void leave_dialog(void)
{
	if (msgbox(0, "Leave", "Log out now?\n\nThis ends the session and goes back\nto the shell prompt.",
		   MB_OKCANCEL | MB_QUESTION) == ID_OK)
		quit = 1;
}

/* ---------------------------------------------------------------- */
/* Start up                                                          */
/* ---------------------------------------------------------------- */

void desktop_start(void)
{
	root->proc = desktop_proc;
	panel = win_create(root, 0, SCR_H - PANEL_H, SCR_W, PANEL_H,
			   S_TOPMOST | S_NOACTIVATE | S_NOTASK, "Panel", panel_proc, 0);
	panel->bg = C_BG;
	panel_h = PANEL_H;
	wm_changed = panel_update;
	make_wallpaper();
	invalidate(root);
}
