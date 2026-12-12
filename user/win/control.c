/*
 * control.c -- System Settings: the accent colour and wallpaper, the
 * mouse, the screen's margin, the date and time; and the Read Me
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <sys/time.h>
#include "win.h"

/* ---------------------------------------------------------------- */
/* Appearance: the accent colour, the wallpaper, moving windows      */
/* ---------------------------------------------------------------- */

/*
 * Choosing shows it straight away, so it can be tried (the accent is
 * just two palette entries: nothing is redrawn); Cancel puts it back.
 */
#define ID_ACCENT	100		/* + 0 - 7 */
#define ID_WALL		110		/* + 0 - 2 */
#define ID_OUTLINE	120		/* moving windows: an outline */
#define ID_CONTENTS	121		/* moving windows: the whole window */
#define SW		14		/* a colour swatch */

typedef struct {
	int old_accent, old_wall, old_outline;
} LookDlg;

/* the others, in the nearest fixed colours */
static const unsigned char swatch[ACCENTS] = {
	C_BLUE, C_PURPLE, C_RED, C_RED, C_ORANGE, C_YELLOW, C_GREEN, C_TEAL,
};

static int look_proc(Win *w, int msg, int a, int b)
{
	LookDlg *d = w->data;
	int i, x;

	switch (msg) {
	case M_PAINT:
		text(8, 4, "Accent Color:", C_WHITE, F_BOLD);
		for (i = 0; i < ACCENTS; i++) {
			x = 8 + i * (SW + 6);
			/* each swatch in its own colours: drawn with the
			 * accent entries only when it is the one chosen */
			if (i == accent) {
				disc(x + SW / 2, 22, SW / 2, C_WHITE);
				disc(x + SW / 2, 22, SW / 2 - 2, C_ACCENT);
			} else {
				disc(x + SW / 2, 22, SW / 2 - 1, swatch[i]);
				if (i == 2) {
					/* pink: red and white mixed */
					int px, py;
					for (py = -4; py <= 4; py++)
						for (px = -4; px <= 4; px++)
							if (((px + py) & 1) && px * px + py * py < 26)
								pixel(x + SW / 2 + px, 22 + py, C_WHITE);
				}
			}
		}
		text(8, 34, accent_names[accent], C_SILVER, F_UI);
		text(8, 50, "Wallpaper:", C_WHITE, F_BOLD);
		text(8, 102, "Moving Windows:", C_WHITE, F_BOLD);
		return 1;
	case M_LDOWN:
	case M_LDBL:
		if (b >= 14 && b < 30 && a >= 8) {
			i = (a - 8) / (SW + 6);
			if (i < ACCENTS && (a - 8) % (SW + 6) < SW) {
				set_accent(i);
				invalidate_client(w, 0, 12, 200, 46);
			}
		}
		return 1;
	case M_KEY:
		if (a == K_LEFT || a == K_RIGHT) {
			set_accent((accent + (a == K_RIGHT ? 1 : ACCENTS - 1)) % ACCENTS);
			invalidate_client(w, 0, 12, 200, 46);
			return 1;
		}
		break;
	case M_COMMAND:
		if (a >= ID_WALL && a < ID_WALL + WALLPAPERS) {
			set_wallpaper(a - ID_WALL);
			return 1;
		}
		if (a == ID_OUTLINE || a == ID_CONTENTS) {
			move_outline = (a == ID_OUTLINE);
			return 1;
		}
		if (a == ID_CANCEL) {
			set_accent(d->old_accent);
			move_outline = d->old_outline;
			if (wallpaper != d->old_wall)
				set_wallpaper(d->old_wall);
		}
		break;
	}
	return def_proc(w, msg, a, b);
}

static void look_dialog(Win *owner)
{
	LookDlg d;
	Win *dlg;
	int i;

	d.old_accent = accent;
	d.old_wall = wallpaper;
	d.old_outline = move_outline;
	dlg = dialog_create(owner, 168, 162, "Appearance", look_proc, &d);
	for (i = 0; i < WALLPAPERS; i++)
		ctl_check(dlg, 12, 62 + i * 12, 120, 11, wallpaper_names[i], ID_WALL + i, 1);
	check_set(ctl_find(dlg, ID_WALL + wallpaper), 1);
	/* (group 2: apart from the wallpaper's) */
	ctl_check(dlg, 12, 114, 150, 11, "Show an &outline", ID_OUTLINE, 2);
	ctl_check(dlg, 12, 126, 150, 11, "Show the &whole window", ID_CONTENTS, 2);
	check_set(ctl_find(dlg, move_outline ? ID_OUTLINE : ID_CONTENTS), 1);
	ctl_button(dlg, 64, 144, 46, 14, "OK", ID_OK, 1);
	ctl_button(dlg, 116, 144, 46, 14, "Cancel", ID_CANCEL, 0);
	win_set_focus(ctl_find(dlg, ID_WALL + wallpaper));
	dialog_run(dlg);
}

/* ---------------------------------------------------------------- */
/* Mouse                                                             */
/* ---------------------------------------------------------------- */

#define ID_SLOW		100
#define ID_MEDIUM	101
#define ID_FAST		102
#define ID_SWAP		103
#define ID_PSPEED	104

static const int speeds[3] = { 45, 30, 18 };	/* frames */

typedef struct {
	int lit;			/* the test box */
	int old_dbl, old_speed;
} MouseDlg;

/*
 * The pointer speed: a scroll bar on its own, Slow to Fast. It takes
 * effect straight away, so it can be tried; Cancel puts it back.
 */
static int pspeed_proc(Win *w, int msg, int a, int b)
{
	int pos = w->hpos;

	switch (msg) {
	case M_HSCROLL:
		switch (a) {
		case SB_LINEUP: pos--; break;
		case SB_LINEDOWN: pos++; break;
		case SB_PAGEUP: pos -= 2; break;
		case SB_PAGEDOWN: pos += 2; break;
		case SB_THUMB: pos = b; break;
		}
		set_pointer_speed(pos);
		set_scroll(w, 0, pointer_speed, POINTER_SPEEDS - 1, 1);
		return 1;
	}
	return def_proc(w, msg, a, b);
}

static int mouse_proc(Win *w, int msg, int a, int b)
{
	MouseDlg *d = w->data;
	int i;

	switch (msg) {
	case M_PAINT:
		text(8, 4, "Pointer Speed:", C_WHITE, F_BOLD);
		text(8, 18, "Slow", C_SILVER, F_UI);
		text(166, 18, "Fast", C_SILVER, F_UI);
		text(8, 36, "Double Click Speed:", C_WHITE, F_BOLD);
		round_fill(130, 48, 176, 78, d->lit ? C_ACCENT : C_BLACK);
		round_frame(130, 48, 176, 78, d->lit ? C_ACCENT : C_GRAY);
		text(140, 58, "TEST", d->lit ? C_BLACK : C_WHITE, F_BOLD);
		text(8, 106, "(C, or the middle button of a", C_SILVER, F_UI);
		text(8, 115, "mouse, double clicks too.)", C_SILVER, F_UI);
		return 1;
	case M_LDBL:
		/* double clicking the test box, at the speed being chosen */
		if (a >= 130 && a < 176 && b >= 48 && b < 78) {
			d->lit = !d->lit;
			invalidate_client(w, 130, 48, 176, 78);
		}
		return 1;
	case M_COMMAND:
		if (a >= ID_SLOW && a <= ID_FAST) {
			dbl_time = speeds[a - ID_SLOW];
			return 1;
		}
		if (a == ID_CANCEL) {
			dbl_time = d->old_dbl;
			set_pointer_speed(d->old_speed);
		}
		if (a == ID_OK) {
			swap_buttons = check_get(ctl_find(w, ID_SWAP));
			for (i = 0; i < 3; i++)
				if (check_get(ctl_find(w, ID_SLOW + i)))
					dbl_time = speeds[i];
		}
		break;
	}
	return def_proc(w, msg, a, b);
}

static void mouse_dialog(Win *owner)
{
	MouseDlg d;
	Win *dlg;
	int i, best = 1;

	Win *sb;

	d.lit = 0;
	d.old_dbl = dbl_time;
	d.old_speed = pointer_speed;
	for (i = 0; i < 3; i++)
		if (abs(speeds[i] - dbl_time) < abs(speeds[best] - dbl_time))
			best = i;
	dlg = dialog_create(owner, 196, 146, "Mouse", mouse_proc, &d);
	sb = win_create(dlg, 34, 17, 126, 10, S_CHILD | S_BORDER | S_HSCROLL, 0, pspeed_proc, 0);
	sb->id = ID_PSPEED;
	set_scroll(sb, 0, pointer_speed, POINTER_SPEEDS - 1, 1);
	ctl_check(dlg, 12, 48, 100, 11, "&Slow", ID_SLOW, 1);
	ctl_check(dlg, 12, 60, 100, 11, "&Medium", ID_MEDIUM, 1);
	ctl_check(dlg, 12, 72, 100, 11, "&Fast", ID_FAST, 1);
	check_set(ctl_find(dlg, ID_SLOW + best), 1);
	ctl_check(dlg, 8, 88, 180, 11, "S&wap left and right buttons", ID_SWAP, 0);
	check_set(ctl_find(dlg, ID_SWAP), swap_buttons);
	ctl_button(dlg, 92, 128, 46, 14, "OK", ID_OK, 1);
	ctl_button(dlg, 144, 128, 46, 14, "Cancel", ID_CANCEL, 0);
	win_set_focus(ctl_find(dlg, ID_SLOW + best));
	dialog_run(dlg);
}

/* ---------------------------------------------------------------- */
/* Display                                                           */
/* ---------------------------------------------------------------- */

/*
 * The margin: a black border round the screen, for TVs that hide the
 * edges of the picture. Choosing one shows it straight away, so it can
 * be tried; Cancel puts it back.
 */
#define ID_MARGIN	100		/* + 0 - 4: 0, 8, 16, 24, 32 pixels */

static const char *const margin_names[5] = {
	"&0 pixels (320 x 224)",
	"&8 pixels (304 x 208)",
	"&16 pixels (288 x 192)",
	"&24 pixels (272 x 176)",
	"&32 pixels (256 x 160)",
};

static int display_proc(Win *w, int msg, int a, int b)
{
	int *old = w->data;

	switch (msg) {
	case M_PAINT:
		text(8, 4, "Screen Margin:", C_WHITE, F_BOLD);
		text(8, 80, "A black border for TVs", C_SILVER, F_UI);
		text(8, 89, "that hide the picture's", C_SILVER, F_UI);
		text(8, 98, "edges. 16 suits most TVs.", C_SILVER, F_UI);
		return 1;
	case M_COMMAND:
		if (a >= ID_MARGIN && a < ID_MARGIN + 5) {
			set_screen_margin((a - ID_MARGIN) * 8);
			return 1;
		}
		if (a == ID_CANCEL)
			set_screen_margin(*old);
		break;
	}
	return def_proc(w, msg, a, b);
}

static void display_dialog(Win *owner)
{
	int old = screen_margin, i;
	Win *dlg;

	dlg = dialog_create(owner, 176, 130, "Display", display_proc, &old);
	for (i = 0; i < 5; i++)
		ctl_check(dlg, 12, 16 + i * 12, 150, 11, margin_names[i], ID_MARGIN + i, 1);
	i = ID_MARGIN + (old >> 3);
	check_set(ctl_find(dlg, i), 1);
	ctl_button(dlg, 72, 112, 46, 14, "OK", ID_OK, 1);
	ctl_button(dlg, 124, 112, 46, 14, "Cancel", ID_CANCEL, 0);
	win_set_focus(ctl_find(dlg, i));
	dialog_run(dlg);
}

/* ---------------------------------------------------------------- */
/* Date and time                                                     */
/* ---------------------------------------------------------------- */

#define ID_DATE		100
#define ID_TIME		101

static int date_proc(Win *w, int msg, int a, int b)
{
	struct tm tm;
	struct timeval tv;
	int mo, dd, yy, hh, mi, ss = 0;
	time_t t;

	switch (msg) {
	case M_PAINT:
		text(8, 6, "Date (month/day/year):", C_WHITE, F_BOLD);
		text(8, 34, "Time (24 hour):", C_WHITE, F_BOLD);
		return 1;
	case M_COMMAND:
		if (a != ID_OK)
			break;
		if (sscanf(edit_text(ctl_find(w, ID_DATE)), "%d/%d/%d", &mo, &dd, &yy) != 3 ||
		    mo < 1 || mo > 12 || dd < 1 || dd > 31) {
			msgbox(w, "Date & Time", "Type the date as month/day/year,\nfor example 6/24/1994.",
			       MB_OK | MB_EXCLAIM);
			return 1;
		}
		if (sscanf(edit_text(ctl_find(w, ID_TIME)), "%d:%d:%d", &hh, &mi, &ss) < 2 ||
		    hh < 0 || hh > 23 || mi < 0 || mi > 59 || ss < 0 || ss > 59) {
			msgbox(w, "Date & Time", "Type the time as hours:minutes,\nfor example 13:45.",
			       MB_OK | MB_EXCLAIM);
			return 1;
		}
		if (yy < 70)
			yy += 2000;
		else if (yy < 100)
			yy += 1900;
		memset(&tm, 0, sizeof tm);
		tm.tm_year = yy - 1900;
		tm.tm_mon = mo - 1;
		tm.tm_mday = dd;
		tm.tm_hour = hh;
		tm.tm_min = mi;
		tm.tm_sec = ss;
		tm.tm_isdst = -1;
		t = mktime(&tm);
		tv.tv_sec = t;
		tv.tv_usec = 0;
		if (t == (time_t)-1 || settimeofday(&tv, 0) < 0) {
			msgbox(w, "Date & Time", "Cannot set the clock.", MB_OK | MB_STOP);
			return 1;
		}
		invalidate(root);	/* clocks */
		dialog_end(w, ID_OK);
		return 1;
	}
	return def_proc(w, msg, a, b);
}

static void date_dialog(Win *owner)
{
	char buf[40];
	time_t t = time(0);
	struct tm *tm = localtime(&t);
	Win *dlg, *e;

	dlg = dialog_create(owner, 150, 82, "Date & Time", date_proc, 0);
	sprintf(buf, "%d/%d/%d", tm->tm_mon + 1, tm->tm_mday, tm->tm_year + 1900);
	e = ctl_edit(dlg, 8, 16, 100, 13, buf, ID_DATE);
	sprintf(buf, "%d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec);
	ctl_edit(dlg, 8, 44, 100, 13, buf, ID_TIME);
	ctl_button(dlg, 46, 64, 46, 14, "OK", ID_OK, 1);
	ctl_button(dlg, 98, 64, 46, 14, "Cancel", ID_CANCEL, 0);
	win_set_focus(e);
	dialog_run(dlg);
}

/* ---------------------------------------------------------------- */
/* The System Settings window                                         */
/* ---------------------------------------------------------------- */

#define CELL_W	66
#define CELL_H	36

typedef struct {
	const char *title;
	const unsigned char *icon;
	void (*open)(Win *owner);
	const char *help;
} Applet;

static const Applet applets[] = {
	{ "Appearance", icon_cp_color, look_dialog, "Accent color, wallpaper, moving windows" },
	{ "Mouse", icon_cp_mouse, mouse_dialog, "Pointer and double click speed" },
	{ "Display", icon_cp_display, display_dialog, "A border for TVs that hide the edges" },
	{ "Date/Time", icon_cp_date, date_dialog, "Sets the date and time" },
};

typedef struct {
	int sel;
} Panel;

enum { CM_EXIT = 1, CM_ABOUT, CM_APPLET = 10 };

static MenuItem settings_items[] = {
	{ "&Appearance...", CM_APPLET + 0, 0 },
	{ "&Mouse...", CM_APPLET + 1, 0 },
	{ "D&isplay...", CM_APPLET + 2, 0 },
	{ "&Date/Time...", CM_APPLET + 3, 0 },
	{ 0, 0, 0 },
	{ "&Quit\tCtrl+Q", CM_EXIT, 0 },
};
static MenuItem help_items[] = {
	{ "&About System Settings...", CM_ABOUT, 0 },
};
static Menu cp_menus[] = {
	{ "&Settings", settings_items, COUNT(settings_items) },
	{ "&Help", help_items, COUNT(help_items) },
};
static MenuBar cp_bar = { cp_menus, COUNT(cp_menus) };

static int panel_proc(Win *w, int msg, int a, int b)
{
	Panel *p = w->data;
	Rect c;
	int i;

	switch (msg) {
	case M_PAINT:
		win_client(w, &c);
		for (i = 0; i < COUNT(applets); i++)
			draw_icon_label(5 + i * CELL_W, 4, CELL_W, applets[i].icon, applets[i].title,
					i == p->sel, 0);
		hline(0, c.r, c.b - 11, C_LINE);
		text(3, c.b - 9, applets[p->sel].help, C_SILVER, F_UI);
		return 1;
	case M_LDOWN:
	case M_LDBL:
		i = (a - 5) / CELL_W;
		if (a < 5 || b < 3 || b >= 3 + CELL_H || i >= COUNT(applets))
			return 1;
		p->sel = i;
		invalidate(w);
		if (msg == M_LDBL) {
			repaint_now();
			applets[i].open(w);
		}
		return 1;
	case M_KEY:
		if (a == K_LEFT && p->sel > 0) p->sel--;
		else if (a == K_RIGHT && p->sel < COUNT(applets) - 1) p->sel++;
		else if (a == K_ENTER) applets[p->sel].open(w);
		else if (a == CTRL('q')) send(w, M_CLOSE, 0, 0);
		else return 0;
		invalidate(w);
		return 1;
	case M_ACTIVATE:
		invalidate(w);
		return 1;
	case M_COMMAND:
		if (a >= CM_APPLET && a < CM_APPLET + COUNT(applets)) {
			applets[a - CM_APPLET].open(w);
			return 1;
		}
		if (a == CM_EXIT) {
			send(w, M_CLOSE, 0, 0);
			return 1;
		}
		if (a == CM_ABOUT) {
			msgbox(w, "About System Settings", "System Settings\n\nSettings last until you\nleave the desktop.",
			       MB_OK | MB_INFO);
			return 1;
		}
		break;
	case M_DESTROY:
		free(p);
		return 1;
	}
	return def_proc(w, msg, a, b);
}

void app_control(void)
{
	Win *w;
	Panel *p;

	for (w = root->child; w; w = w->next)
		if (w->proc == panel_proc && !w->dead) {
			if (w->state == W_MIN)
				win_set_state(w, W_NORMAL);
			win_activate(w);
			return;
		}
	p = calloc(1, sizeof *p);
	if (!p)
		return;
	w = win_create(root, 40, 40, COUNT(applets) * CELL_W + 12, CELL_H + 44,
		       S_CAPTION | S_SYSMENU | S_MINBOX | S_BORDER, "System Settings", panel_proc, p);
	w->menu = &cp_bar;
	w->icon = icon_control;
}

/* ---------------------------------------------------------------- */
/* Read Me                                                           */
/* ---------------------------------------------------------------- */

static const char readme[] =
	"THE DESKTOP FOR SEGA LINUX\n"
	"==========================\n"
	"\n"
	"Type startx at the shell prompt to start\n"
	"it. Leave (in the launcher) goes back.\n"
	"\n"
	"THE PANEL (along the bottom)\n"
	"  The first button opens the Application\n"
	"  Launcher: pick a program, or type to\n"
	"  search for one. Then System Settings,\n"
	"  Text Editor and File Manager, and a\n"
	"  button for each open window: click it\n"
	"  to bring the window to the front, again\n"
	"  to minimize it. Right click: its menu.\n"
	"\n"
	"WINDOWS\n"
	"  Drag the title bar to move a window.\n"
	"  Drag it to the top of the screen to\n"
	"  maximize it, to the left or right edge\n"
	"  for half the screen. Drag an edge or a\n"
	"  corner to size it. The buttons on the\n"
	"  right: minimize, maximize and close.\n"
	"  The icon on the left (or a right click\n"
	"  on the title bar) opens the window menu.\n"
	"  System Settings, Appearance: move just\n"
	"  an outline (quicker) or the whole window.\n"
	"\n"
	"THE CONTROLLER (port 1)\n"
	"  D-pad   move the pointer (hold to speed up)\n"
	"  A       left click (hold it to drag)\n"
	"  B       right click\n"
	"  C       double click\n"
	"  Start   the Application Launcher\n"
	"A Mega Mouse works in port 1 too: its\n"
	"middle button double clicks. System\n"
	"Settings, Mouse sets the pointer speed.\n"
	"\n"
	"THE KEYBOARD (port 2)\n"
	"  Ctrl+Esc, Alt+F1  the launcher\n"
	"  Alt+Tab     switch windows\n"
	"  Alt+F4      close the window\n"
	"  Alt+F3      the window menu\n"
	"  Alt+letter  open a menu (F10: the first)\n"
	"  Tab, Enter and Esc work in dialogs.\n"
	"\n"
	"TEXT EDITOR\n"
	"  Ctrl+N new, Ctrl+O open, Ctrl+S save,\n"
	"  Ctrl+Shift+S save as, Ctrl+W close.\n"
	"  Ctrl+Z undo, Ctrl+Y redo, Ctrl+X/C/V\n"
	"  cut, copy and paste, Ctrl+A select all.\n"
	"  Ctrl+F find, F3 find again, Ctrl+R\n"
	"  replace, Ctrl+L go to a line.\n"
	"  Shift with the arrows selects; Ctrl\n"
	"  with them moves by words.\n"
	"\n"
	"PROGRAMS\n"
	"  File Manager  look through the files.\n"
	"                Double click music (.vgm,\n"
	"                .vgz) to play it.\n"
	"  Text Editor   write text files.\n"
	"  Terminal      the shell, for commands.\n"
	"                Ctrl+Shift+C / V copy\n"
	"                and paste; Shift+PgUp\n"
	"                looks back.\n"
	"  Paint         draw 16 color pictures.\n"
	"  Calculator, Clock, Puzzle and Mines.\n"
	"\n"
	"THE SCREEN\n"
	"  It has a black border, so a TV doesn't\n"
	"  hide its edges. System Settings,\n"
	"  Display makes it bigger or smaller.\n"
	"\n"
	"FILES\n"
	"  Most of the disk is in ROM and cannot be\n"
	"  changed: save your work in /tmp. It is a\n"
	"  RAM disk, so it is lost when the power is\n"
	"  switched off.\n"
	"\n"
	"THE CLOCK\n"
	"  The Genesis has no battery clock, so it\n"
	"  starts at 1970 each time. Set it in\n"
	"  System Settings, Date/Time.\n";

void app_readme(void)
{
	app_notepad_text("Read Me", readme);
}
