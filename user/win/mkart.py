#!/usr/bin/env python3
"""Generate art.c / art.h for win: fonts, icons and mouse pointers.

    python3 mkart.py

The fonts come from the console's 6x8 font (font_cp437_6x8.c in the
kernel): a proportional version for the user interface (each glyph
trimmed to its own width) and the fixed 6x8 one for Notepad. The icons
and pointers are drawn below as text, one character per pixel.
"""
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
FONT_C = os.path.join(HERE, "../../linux-2.0.x/arch/m68knommu/platform/"
                      "68000/68Katy/font_cp437_6x8.c")

# ---------------------------------------------------------------------------
# The palette (Genesis 3-bit levels r, g, b), the same order as in win.h.
# Two of them, the accent and its selection shade, are set from ACCENTS.
PALETTE = [
    (0, 0, 0),   # C_BLACK   views
    (0, 0, 1),   # C_BG      windows, menus, the panel: near-black navy
                 #           (1,1,1 is the darkest true grey; this reads
                 #           darker on a TV, but isn't black)
    (1, 1, 2),   # C_LINE    title bars, separators, button faces: slate
    (3, 3, 3),   # C_GRAY    disabled text, outlines, sliders
    (5, 5, 5),   # C_SILVER  secondary text
    (7, 7, 7),   # C_WHITE   text
    (1, 5, 7),   # C_ACCENT  (ACCENTS[0])
    (1, 2, 3),   # C_SELECT
    (1, 1, 3),   # C_INDIGO  the wallpaper, dark blue in icons
    (6, 1, 1),   # C_RED
    (1, 5, 2),   # C_GREEN
    (7, 6, 1),   # C_YELLOW
    (7, 3, 0),   # C_ORANGE
    (0, 3, 6),   # C_BLUE
    (4, 2, 6),   # C_PURPLE
    (0, 5, 4),   # C_TEAL
]

# accent colours: name, accent, selection
ACCENTS = [
    ('Blue',   (1, 5, 7), (1, 2, 3)),
    ('Purple', (5, 3, 7), (2, 1, 3)),
    ('Pink',   (7, 3, 5), (3, 1, 2)),
    ('Red',    (7, 2, 2), (3, 1, 1)),
    ('Orange', (7, 4, 1), (3, 2, 0)),
    ('Yellow', (6, 6, 1), (2, 2, 0)),
    ('Green',  (2, 6, 2), (1, 2, 1)),
    ('Teal',   (0, 6, 5), (0, 2, 2)),
]

def genesis(c):
    r, g, b = c
    return (b << 9) | (g << 5) | (r << 1)

# icon colours: palette letters, '.' = transparent. (The accent and the
# selection shade change with the settings: icons don't use them.)
ICON_COLOURS = {
    'k': 0, 'd': 1, 'l': 2, 'g': 3, 's': 4, 'w': 5,
    'i': 8, 'r': 9, 'G': 10, 'y': 11, 'o': 12, 'b': 13, 'p': 14, 't': 15,
}

# ---------------------------------------------------------------------------
# Drawing icons with a few shapes (and patterns laid over them)

def canvas(n=16):
    return [['.'] * n for _ in range(n)]

def put(g, x, y, c):
    if 0 <= y < len(g) and 0 <= x < len(g[0]):
        g[y][x] = c

def rect(g, l, t, r, b, c):
    for y in range(t, b):
        for x in range(l, r):
            put(g, x, y, c)

def rrect(g, l, t, r, b, c, cut=1):
    """a rectangle with its corners cut off (cut pixels along each edge)"""
    for y in range(t, b):
        for x in range(l, r):
            dx = min(x - l, r - 1 - x)
            dy = min(y - t, b - 1 - y)
            if dx + dy >= cut:
                put(g, x, y, c)

def frame(g, l, t, r, b, c):
    for x in range(l, r):
        put(g, x, t, c)
        put(g, x, b - 1, c)
    for y in range(t, b):
        put(g, l, y, c)
        put(g, r - 1, y, c)

def disc(g, cx, cy, rad, c):
    for y in range(len(g)):
        for x in range(len(g[0])):
            if (x + 0.5 - cx) ** 2 + (y + 0.5 - cy) ** 2 <= rad * rad:
                put(g, x, y, c)

def ring(g, cx, cy, r0, r1, c):
    for y in range(len(g)):
        for x in range(len(g[0])):
            d = (x + 0.5 - cx) ** 2 + (y + 0.5 - cy) ** 2
            if r0 * r0 < d <= r1 * r1:
                put(g, x, y, c)

def line(g, x0, y0, x1, y1, c):
    dx, dy = abs(x1 - x0), -abs(y1 - y0)
    sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
    err = dx + dy
    while True:
        put(g, x0, y0, c)
        if x0 == x1 and y0 == y1:
            break
        e2 = 2 * err
        if e2 >= dy:
            err += dy
            x0 += sx
        if e2 <= dx:
            err += dx
            y0 += sy

def over(g, x, y, pattern):
    """lay a pattern (rows of letters, '.' = leave) over the picture"""
    for j, row in enumerate(pattern.strip('\n').split('\n')):
        for i, ch in enumerate(row):
            if ch != '.':
                put(g, x + i, y + j, ch)

def art(g):
    return '\n'.join(''.join(r) for r in g)

ICONS = {}       # 16x16
SMALL = {}       # 8x8, for lists and tool buttons

# ---- the application launcher: a grid of four tiles in a blue disc
g = canvas()
disc(g, 8, 8, 7.2, 'b')
for x0 in (4, 9):
    for y0 in (4, 9):
        rect(g, x0, y0, x0 + 3, y0 + 3, 'w')
ICONS['launcher'] = art(g)

# ---- System Settings: sliders on a slate tile (darker than the grey,
# which was too bright beside the other panel icons)
g = canvas()
rrect(g, 1, 1, 15, 15, 'l', 2)
for y, kx in ((4, 10), (8, 4), (12, 7)):
    rect(g, 3, y, 13, y + 1, 's')
    rect(g, kx, y - 1, kx + 2, y + 2, 'w')
ICONS['control'] = art(g)

# ---- folders: a dark back with a tab, a lighter front
def folder(g, x=0, y=0):
    rrect(g, x + 1, y + 2, x + 7, y + 5, 'i')
    rrect(g, x + 1, y + 3, x + 15, y + 14, 'i')
    rrect(g, x + 1, y + 5, x + 15, y + 14, 'b')
    rect(g, x + 2, y + 5, x + 14, y + 6, 's')

g = canvas()
folder(g)
ICONS['filemgr'] = art(g)

g = canvas()
folder(g)
over(g, 5, 7, """
...ww...
..wwww..
.wwwwww.
..wbbw..
..wbbw..
""")
ICONS['home'] = art(g)

# ---- the text editor: a page and a pencil
g = canvas()
rect(g, 2, 1, 12, 15, 'w')
for y, r in ((4, 10), (6, 9), (8, 10), (10, 7), (12, 8)):
    rect(g, 4, y, r, y + 1, 'g')
over(g, 6, 3, """
.......r.
......ryr
.....oyy.
....oyy..
...oyy...
..oyy....
.ooy.....
.sy......
ss.......
k........
""")
ICONS['notepad'] = art(g)

# ---- calculator
g = canvas()
rrect(g, 2, 0, 14, 16, 'l')
rect(g, 4, 2, 12, 5, 'G')
for j in range(3):
    for i in range(3):
        rect(g, 4 + i * 3, 7 + j * 3, 6 + i * 3, 9 + j * 3, 'o' if (i, j) == (2, 2) else 'w')
ICONS['calc'] = art(g)

# ---- clock
g = canvas()
disc(g, 8, 8, 7.4, 'l')
disc(g, 8, 8, 6.4, 'w')
for x, y in ((8, 2), (13, 8), (8, 13), (2, 8)):
    put(g, x if x != 8 else 7, y if y != 8 else 7, 'g')
    put(g, x, y, 'g')
line(g, 8, 8, 8, 4, 'k')
line(g, 8, 8, 11, 9, 'k')
put(g, 7, 7, 'k'); put(g, 8, 7, 'k'); put(g, 7, 8, 'k')
line(g, 7, 9, 5, 11, 'r')
ICONS['clock'] = art(g)

# ---- paint: an artist's palette
g = canvas()
disc(g, 8, 8.5, 7, 's')
disc(g, 11.5, 11.5, 2.2, '.')
for (x, y), c in (((5, 4), 'r'), ((9, 3), 'y'), ((12, 6), 'b'), ((4, 8), 'G')):
    rect(g, x, y, x + 2, y + 2, c)
    put(g, x - 1 if c != 'b' else x + 2, y, c)
ICONS['paint'] = art(g)

# ---- puzzle: four tiles
g = canvas()
for (x, y), c in (((1, 1), 'r'), ((9, 1), 'b'), ((1, 9), 'G'), ((9, 9), 'y')):
    rrect(g, x, y, x + 6, y + 6, c)
over(g, 3, 3, "ww\nw.")
over(g, 11, 3, "ww\nw.")
over(g, 3, 11, "ww\nw.")
over(g, 11, 11, "ww\nw.")
ICONS['puzzle'] = art(g)

# ---- mines: a mine and a flag
g = canvas()
for x0, y0, x1, y1 in ((7, 2, 7, 14), (1, 8, 13, 8), (3, 4, 11, 12), (11, 4, 3, 12)):
    line(g, x0, y0, x1, y1, 'g')
disc(g, 7.5, 8.5, 4.2, 'k')
rect(g, 5, 6, 7, 8, 'w')
over(g, 11, 0, """
.rrk
rrrk
.rrk
...k
""")
ICONS['mines'] = art(g)

# ---- Read Me: a life buoy (help)
g = canvas()
disc(g, 8, 8, 7.4, 'w')
for x in range(16):
    for y in range(16):
        dx, dy = x + 0.5 - 8, y + 0.5 - 8
        if abs(abs(dx) - abs(dy)) < 2.2 and g[y][x] == 'w':
            g[y][x] = 'r'
disc(g, 8, 8, 3.4, '.')
ring(g, 8, 8, 6.6, 7.4, 'l')
ICONS['readme'] = art(g)

# ---- System Settings pages
g = canvas()                                     # colours: a colour wheel
cols = ['r', 'o', 'y', 'G', 'b', 'p']
import math
for x in range(16):
    for y in range(16):
        dx, dy = x + 0.5 - 8, y + 0.5 - 8
        if dx * dx + dy * dy <= 7.4 ** 2:
            a = (math.atan2(dy, dx) + math.pi) / (2 * math.pi)
            g[y][x] = cols[int(a * 6) % 6]
disc(g, 8, 8, 2.5, 'w')
ICONS['cp_color'] = art(g)

g = canvas()                                     # the mouse
rrect(g, 4, 3, 12, 15, 'w', 3)
rect(g, 8, 3, 9, 8, 'g')
rect(g, 4, 7, 12, 8, 'g')
line(g, 8, 2, 8, 0, 'g')
ICONS['cp_mouse'] = art(g)

g = canvas()                                     # the date: a calendar page
rrect(g, 1, 2, 15, 15, 'w')
rect(g, 1, 2, 15, 6, 'r')
rect(g, 4, 1, 5, 4, 'l'); rect(g, 11, 1, 12, 4, 'l')
for j in range(3):
    for i in range(4):
        rect(g, 3 + i * 3, 7 + j * 2 + j, 5 + i * 3, 8 + j * 3, 'b' if (i, j) == (1, 1) else 'g')
ICONS['cp_date'] = art(g)

g = canvas()                                     # the display: a monitor
rrect(g, 0, 1, 16, 12, 'l')
rect(g, 1, 2, 15, 11, 'b')
rect(g, 1, 2, 15, 3, 's')
rect(g, 7, 12, 9, 14, 'g')
rect(g, 4, 14, 12, 15, 'g')
ICONS['cp_display'] = art(g)

g = canvas()                                     # the wallpaper: a picture
rrect(g, 0, 2, 16, 14, 'w')
rect(g, 1, 3, 15, 13, 'i')
disc(g, 11, 6, 1.6, 'y')
over(g, 1, 7, """
.....G........
....GGG....G..
...GGGGG..GGG.
.GGGGGGGGGGGGG
GGGGGGGGGGGGGG
GGGGGGGGGGGGGG
""")
ICONS['cp_wallpaper'] = art(g)

# ---- music (the player, and .vgm files)
g = canvas()
disc(g, 8, 8, 7.4, 'p')
over(g, 5, 3, """
...wwww
...wwww
...w..w
...w..w
...w..w
.www.ww
wwww.ww
.ww....
""")
ICONS['music'] = art(g)

# ---- a terminal
g = canvas()
rrect(g, 0, 1, 16, 15, 'l')
rect(g, 1, 2, 15, 14, 'k')
over(g, 3, 5, """
w....
.w...
..w..
.w...
w..www
""")
ICONS['terminal'] = art(g)

# ---- leaving: a power symbol
g = canvas()
disc(g, 8, 8, 7.4, 'r')
ring(g, 8, 8.5, 3.0, 4.6, 'w')
rect(g, 6, 2, 10, 6, 'r')
rect(g, 7, 2, 9, 8, 'w')
ICONS['leave'] = art(g)

# ---- message box symbols
g = canvas()
disc(g, 8, 8, 7.4, 'r')
over(g, 4, 4, """
ww....ww
www..www
.wwwwww.
..wwww..
..wwww..
.wwwwww.
www..www
ww....ww
""")
ICONS['mb_stop'] = art(g)

g = canvas()
disc(g, 8, 8, 7.4, 'b')
rect(g, 7, 3, 9, 5, 'w')
rect(g, 7, 6, 9, 13, 'w')
ICONS['mb_info'] = art(g)

g = canvas()
disc(g, 8, 8, 7.4, 'b')
over(g, 5, 3, """
.wwww.
ww..ww
....ww
...ww.
..ww..
..ww..
......
..ww..
""")
ICONS['mb_question'] = art(g)

g = canvas()
for y in range(1, 15):
    half = (y - 1) * 7.5 / 13
    for x in range(16):
        if abs(x + 0.5 - 8) <= half + 0.3:
            put(g, x, y, 'y')
rect(g, 7, 5, 9, 11, 'k')
rect(g, 7, 12, 9, 14, 'k')
ICONS['mb_excl'] = art(g)

# ---- kinds of file, for File Manager's large icons: a page with its
# corner turned down, and what is on it
def page(g):
    rect(g, 3, 1, 13, 15, 'w')
    # the turned-down corner
    for i in range(4):
        for x in range(10 + i, 13):
            put(g, x, 1 + i, '.')
    for i in range(3):
        put(g, 10, 1 + i, 'g')
        put(g, 10 + i, 4, 'g')
    put(g, 11, 2, 'g'); put(g, 11, 3, 's'); put(g, 12, 3, 'g')

g = canvas()
page(g)
for y, r in ((6, 11), (8, 10), (10, 11), (12, 8)):
    rect(g, 5, y, r, y + 1, 'g')
ICONS['doc'] = art(g)

g = canvas()
page(g)
over(g, 5, 6, """
k.kk.k
......
kk.k.k
......
k.k.kk
""")
ICONS['blank'] = art(g)

g = canvas()
page(g)
rect(g, 4, 9, 12, 14, 'G')
rect(g, 4, 6, 12, 9, 'b')
put(g, 9, 6, 'y'); put(g, 10, 6, 'y'); put(g, 9, 7, 'y'); put(g, 10, 7, 'y')
over(g, 4, 8, """
.G....
GGG..G
GGGGGG
""")
ICONS['picture'] = art(g)

# ---- a program: a window with a title bar
g = canvas()
rrect(g, 1, 2, 15, 14, 'g')
rect(g, 2, 3, 14, 5, 'b')
rect(g, 2, 5, 14, 13, 'k')
put(g, 12, 3, 'w')
over(g, 4, 7, """
w...
.w..
w..ww
""")
ICONS['program'] = art(g)

# ---------------------------------------------------------------------------
# 8x8 versions of the icons, for title bars, where shrinking them won't do
MINI = {}

MINI['notepad'] = """
.wwwww..
.wggw.r.
.wwwwoy.
.wggoyw.
.wwoyww.
.wgsgww.
.wkwwww.
........
"""

MINI['control'] = """
.llllll.
lllllwll
lsssswsl
llwlllll
lswsssll
lllllwll
lsssswsl
.llllll.
"""

MINI['filemgr'] = """
iii.....
iiiiiiii
bsssssss
bbbbbbbb
bbbbbbbb
bbbbbbbb
.bbbbbb.
........
"""

MINI['calc'] = """
.llllll.
.lGGGGl.
.llllll.
.lwlwll.
.llllll.
.lwlwlo.
.llllll.
........
"""

MINI['clock'] = """
..llll..
.lwwwwl.
lwwkwwwl
lwwkwwwl
lwwkkkwl
lwwwwwwl
.lwwwwl.
..llll..
"""

MINI['mines'] = """
...g..rk
.gkkkgrk
.kwkkk.k
gkkkkkg.
.kkkkk..
.gkkkg..
...g....
........
"""

MINI['music'] = """
..pppp..
.ppwwwp.
pppwppwp
pppwppwp
ppwwpwwp
pwwwpwwp
.pwppppp
..pppp..
"""

MINI['readme'] = """
..wrrw..
.wrwwrw.
wrw..wrw
rw....wr
rw....wr
wrw..wrw
.wrwwrw.
..wrrw..
"""

MINI['terminal'] = """
llllllll
lkkkkkkl
lkwkkkkl
lkkwkkkl
lkwkkkkl
lkkkwwkl
lkkkkkkl
llllllll
"""

MINI['launcher'] = """
..bbbb..
.bbbbbb.
bbwbbwbb
bbbbbbbb
bbbbbbbb
bbwbbwbb
.bbbbbb.
..bbbb..
"""

# ---------------------------------------------------------------------------
# 8x8 icons

SMALL['folder'] = """
.iii....
iiiiiiii
bbbbbbbb
bbbbbbbb
bbbbbbbb
bbbbbbbb
.bbbbbb.
........
"""

SMALL['file'] = """
.wwww...
.wwwww..
.wggwww.
.wwwwww.
.wgggww.
.wwwwww.
.wwwwww.
........
"""

SMALL['program'] = """
gggggggg
gbbbbbbg
gkkkkkkg
gkwkkkkg
gkkwkkkg
gkwkwwkg
gggggggg
........
"""

SMALL['music'] = """
...wwww.
...w..w.
...w..w.
...w..w.
.www.ww.
wwww.ww.
.ww.....
........
"""

SMALL['up'] = """
...w....
..www...
.wwwww..
www.www.
...w....
...w....
...w....
........
"""

SMALL['mine'] = """
...g....
.gkkkg..
.kwkkk..
gkkkkkg.
.kkkkk..
.gkkkg..
...g....
........
"""

SMALL['flag'] = """
...rs...
.rrrs...
rrrrs...
..rrs...
....s...
..ssss..
.ssssss.
........
"""

SMALL['pencil'] = """
......rr
.....yyr
....yyy.
...yyy..
..yyy...
.syy....
.ss.....
k.......
"""

SMALL['brush'] = """
.....ooo
....ooo.
...ooo..
....s...
...ws...
..www...
.wwww...
www.....
"""

SMALL['line'] = """
w.......
.w......
..w.....
...w....
....w...
.....w..
......w.
.......w
"""

SMALL['rect'] = """
wwwwwwww
w......w
w......w
w......w
w......w
w......w
wwwwwwww
........
"""

SMALL['frect'] = """
wwwwwwww
wssssssw
wssssssw
wssssssw
wssssssw
wssssssw
wwwwwwww
........
"""

SMALL['fill'] = """
...s....
..sws...
.swwws..
swwwwws.
.swwwsbb
..sws.bb
...s...b
........
"""

SMALL['eraser'] = """
...rrrrr
..rrrrrr
.rrrrrr.
wwwwrr..
wwwwr...
wwww....
........
........
"""

SMALL['picker'] = """
......ww
.....www
....www.
...wsw..
..wsw...
.wsw....
.ww.....
w.......
"""

SMALL['search'] = """
.www....
w...w...
w...w...
w...w...
.www....
....ww..
.....ww.
......w.
"""

SMALL['power'] = """
...w....
.w.w.w..
w..w..w.
w..w..w.
w.....w.
.w...w..
..www...
........
"""

SMALL['check'] = """
........
.......w
......ww
w....ww.
ww..ww..
.wwww...
..ww....
........
"""

SMALL['close'] = """
........
.w....w.
..w..w..
...ww...
...ww...
..w..w..
.w....w.
........
"""

SMALL['next'] = """
..w.....
...w....
....w...
.....w..
....w...
...w....
..w.....
........
"""

SMALL['prev'] = """
.....w..
....w...
...w....
..w.....
...w....
....w...
.....w..
........
"""

SMALL['blank'] = """
.wwww...
.wwwww..
.wkwkww.
.wwwwww.
.wkkwkw.
.wwwwww.
.wwwwww.
........
"""

SMALL['picture'] = """
.wwwww..
.bbbyw..
.bbbbw..
.bGbbw..
.GGGbw..
.GGGGw..
.wwwww..
........
"""

# pointers: '1' black, '2' white, '.' transparent; (hot x, hot y);
# halo = surround with white. The arrow and the busy pointer are black
# with a white edge.
POINTERS = []

POINTERS.append(('arrow', 0, 0, False, """
2...........
22..........
212.........
2112........
21112.......
211112......
2111112.....
21111112....
211111112...
2111111112..
21111122222.
2112112.....
212.2112....
22..2112....
2....2112...
.....222....
"""))

POINTERS.append(('wait', 5, 7, False, """
22222222222
21111111112
.211111112.
.212222212.
..2122212..
...21212...
....212....
....212....
...21112...
..2111112..
.211121112.
.212222212.
21222222212
22222222222
"""))

POINTERS.append(('ibeam', 4, 7, True, """
.........
.111.111.
....1....
....1....
....1....
....1....
....1....
....1....
....1....
....1....
....1....
....1....
....1....
.111.111.
"""))

POINTERS.append(('size_ns', 5, 7, True, """
...........
.....1.....
....111....
...11111...
..1111111..
.....1.....
.....1.....
.....1.....
.....1.....
.....1.....
..1111111..
...11111...
....111....
.....1.....
"""))

POINTERS.append(('size_we', 7, 5, True, """
...............
...1.......1...
..11.......11..
.111.......111.
1111111111111111
.111.......111.
..11.......11..
...1.......1...
"""))

POINTERS.append(('size_nwse', 6, 6, True, """
.............
.11111.......
.1111........
.111.........
.11.1........
.1...1.......
......1......
.......1...1.
........1.11.
.........111.
........1111.
.......11111.
"""))

POINTERS.append(('size_nesw', 6, 6, True, """
.............
.......11111.
........1111.
.........111.
........1.11.
.......1...1.
......1......
.1...1.......
.11.1........
.111.........
.1111........
.11111.......
"""))

POINTERS.append(('cross', 7, 7, True, """
...............
.......1.......
.......1.......
.......1.......
.......1.......
.......1.......
...............
.11111...11111.
...............
.......1.......
.......1.......
.......1.......
.......1.......
.......1.......
...............
"""))


# dragging files: the arrow with a page by it (a + on it: copying), and
# a ring with a bar across where they can't be dropped
def drag_pointer(plus):
    arrow = [list(r.ljust(16, '.')) for r in POINTERS[0][4].strip('\n').split('\n')]
    arrow = arrow[:11] + [list('2111222' + '.' * 9), list('2122' + '.' * 12),
                          list('22' + '.' * 14), list('.' * 16), list('.' * 16)]
    while len(arrow) < 16:
        arrow.append(list('.' * 16))
    pg = ["11111111",
          "12222221",
          "12211221" if plus else "12111121",
          "12111121" if plus else "12222221",
          "12111121" if plus else "12111121",
          "12211221" if plus else "12222221",
          "12222221",
          "11111111"]
    for y in range(8):
        for x in range(8):
            arrow[8 + y][8 + x] = pg[y][x]
    return '\n'.join(''.join(r) for r in arrow)

POINTERS.append(('drag_move', 0, 0, False, drag_pointer(False)))
POINTERS.append(('drag_copy', 0, 0, False, drag_pointer(True)))

def no_drop():
    g = [['.'] * 16 for _ in range(16)]
    for y in range(15):
        for x in range(15):
            dx, dy = x - 7, y - 7
            d = (dx * dx + dy * dy) ** 0.5
            if 5.0 <= d <= 7.0 or (d < 5.5 and abs(dx - dy) <= 1):
                g[y][x] = '1'
    return '\n'.join(''.join(r) for r in g)

POINTERS.append(('no_drop', 7, 7, True, no_drop()))

def rows(art, size):
    r = [line for line in art.strip('\n').split('\n')]
    for line in r:
        assert len(line) <= size, (line, len(line))
    r = [line.ljust(size, '.') for line in r]
    assert len(r) <= size, len(r)
    return r + ['.' * size] * (size - len(r))


def shrink(r16):
    """16x16 -> 8x8: each 2x2 block becomes its commonest colour, or
    transparent if half of it or more is"""
    out = []
    for y in range(0, 16, 2):
        line = ''
        for x in range(0, 16, 2):
            block = [r16[y][x], r16[y][x + 1], r16[y + 1][x], r16[y + 1][x + 1]]
            solid = [ch for ch in block if ch != '.']
            if len(solid) < 3:
                line += '.'
                continue
            line += max(solid, key=lambda ch: (solid.count(ch), -block.index(ch)))
        out.append(line)
    return out


def load_font():
    s = open(FONT_C).read()
    body = s[s.index('{'):]
    vals = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', body)]
    return [vals[i * 8:i * 8 + 8] for i in range(256)]


def c_bytes(vals, per_line=16, indent='\t'):
    out = []
    for i in range(0, len(vals), per_line):
        out.append(indent + ', '.join('0x%02X' % v for v in vals[i:i + per_line]) + ',')
    return '\n'.join(out)


def main():
    font = load_font()
    c = ['/* GENERATED by mkart.py - do not edit. */', '#include "art.h"', '']

    # proportional font: each glyph trimmed, bit 7 = leftmost pixel
    widths, bits = [], []
    for ch in range(32, 127):
        g = font[ch]
        used = 0
        for v in g:
            used |= v
        if ch == 32 or not used:
            widths.append(3)
            bits.append([0] * 8)
            continue
        left = max(b for b in range(6) if used & (1 << b))     # highest bit
        right = min(b for b in range(6) if used & (1 << b))
        w = left - right + 1
        widths.append(w + 1)                                    # + 1 gap
        bits.append([((v >> right) << (8 - w)) & 0xFF for v in g])
    c.append('const unsigned char font_width[95] = {')
    c.append(c_bytes(widths))
    c.append('};')
    c.append('const unsigned char font_bits[95 * 8] = {')
    c.append(c_bytes(sum(bits, [])))
    c.append('};')

    # fixed 6x8 font, bit 7 = leftmost pixel
    fixed = []
    for ch in range(32, 127):
        fixed += [(v << 2) & 0xFF for v in font[ch]]
    c.append('const unsigned char font_fixed[95 * 8] = {')
    c.append(c_bytes(fixed))
    c.append('};')
    c.append('')

    h = ['/* GENERATED by mkart.py - do not edit. */',
         '#ifndef ART_H', '#define ART_H', '',
         'extern const unsigned char font_width[95];',
         'extern const unsigned char font_bits[95 * 8];',
         'extern const unsigned char font_fixed[95 * 8];', '',
         '/* the palette (Genesis 0BGR), and the accent colours: accent, selection */',
         'extern const unsigned short theme_palette[16];',
         '#define ACCENTS %d' % len(ACCENTS),
         'extern const unsigned short accent_colours[ACCENTS][2];',
         'extern const char *const accent_names[ACCENTS];', '',
         '/* icons: one byte per pixel, colour 0 - 15 or 0xFF transparent */']
    c.append('const unsigned short theme_palette[16] = {')
    c.append('\t' + ', '.join('0x%03X' % genesis(p) for p in PALETTE) + ',')
    c.append('};')
    c.append('const unsigned short accent_colours[ACCENTS][2] = {')
    for name, a, sel in ACCENTS:
        c.append('\t{ 0x%03X, 0x%03X },\t/* %s */' % (genesis(a), genesis(sel), name))
    c.append('};')
    c.append('const char *const accent_names[ACCENTS] = {')
    c.append('\t' + ', '.join('"%s"' % n for n, a, sel in ACCENTS) + ',')
    c.append('};')
    c.append('')

    for name, art in ICONS.items():
        px = [0xFF if ch == '.' else ICON_COLOURS[ch] for line in rows(art, 16) for ch in line]
        c.append('const unsigned char icon_%s[256] = {' % name)
        c.append(c_bytes(px))
        c.append('};')
        h.append('extern const unsigned char icon_%s[256];' % name)
    # 8x8 versions for title bars, made smaller here unless drawn in MINI
    for name, art in ICONS.items():
        small = rows(MINI[name], 8) if name in MINI else shrink(rows(art, 16))
        px = [0xFF if ch == '.' else ICON_COLOURS[ch] for line in small for ch in line]
        c.append('static const unsigned char mini_%s[64] = {' % name)
        c.append(c_bytes(px))
        c.append('};')
    c.append('const unsigned char *const mini_table[] = {')
    for name in ICONS:
        c.append('\ticon_%s, mini_%s,' % (name, name))
    c.append('\t0, 0')
    c.append('};')
    h.append('extern const unsigned char *const mini_table[];	/* icon, its 8x8 version, ..., 0 */')
    for name, art in SMALL.items():
        px = [0xFF if ch == '.' else ICON_COLOURS[ch] for line in rows(art, 8) for ch in line]
        c.append('const unsigned char small_%s[64] = {' % name)
        c.append(c_bytes(px))
        c.append('};')
        h.append('extern const unsigned char small_%s[64];' % name)

    # pointers: 16x16 sprites, tiles in sprite order (TL, BL, TR, BR)
    h.append('')
    h.append('/* mouse pointers: 4 sprite tiles each (palette 3: 1 black, 2 white) */')
    c.append('const unsigned int pointer_tiles[%d][32] = {' % len(POINTERS))
    hots = []
    for i, (name, hx, hy, halo, art) in enumerate(POINTERS):
        g = [list(line) for line in rows(art, 16)]
        if halo:
            for y in range(16):
                for x in range(16):
                    if g[y][x] == '.' and any(
                            0 <= y + dy < 16 and 0 <= x + dx < 16 and
                            g[y + dy][x + dx] == '1'
                            for dy in (-1, 0, 1) for dx in (-1, 0, 1)):
                        g[y][x] = 'h'
            g = [['2' if ch == 'h' else ch for ch in line] for line in g]
        longs = []
        for tx, ty in ((0, 0), (0, 1), (1, 0), (1, 1)):
            for r in range(8):
                v = 0
                for col in range(8):
                    ch = g[ty * 8 + r][tx * 8 + col]
                    v = (v << 4) | (0 if ch == '.' else int(ch))
                longs.append(v)
        c.append('\t{ /* %s */' % name)
        c.append('\n'.join('\t\t' + ', '.join('0x%08X' % v for v in longs[j:j + 8]) + ','
                           for j in range(0, 32, 8)))
        c.append('\t},')
        hots += [hx, hy]
        h.append('#define PTR_%s %d' % (name.upper(), i))
    c.append('};')
    c.append('const unsigned char pointer_hot[%d] = {' % (2 * len(POINTERS)))
    c.append(c_bytes(hots))
    c.append('};')
    h.append('#define PTR_COUNT %d' % len(POINTERS))
    h.append('extern const unsigned int pointer_tiles[PTR_COUNT][32];')
    h.append('extern const unsigned char pointer_hot[PTR_COUNT * 2];')
    h.append('')
    h.append('#endif')

    open(os.path.join(HERE, 'art.c'), 'w').write('\n'.join(c) + '\n')
    open(os.path.join(HERE, 'art.h'), 'w').write('\n'.join(h) + '\n')


if __name__ == '__main__':
    main()
