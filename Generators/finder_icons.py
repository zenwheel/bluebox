"""The Finder's icon families for the compatibility System file: our own
designs, drawn in the shaded manner of Mac OS 8 (light from the top
left, a one-pixel black outline, colours from the standard 8-bit table)
rather than as flat outlines.

Each design is a function of the size (32 or 16) returning a Canvas of
RGB colours (None transparent).  sysres.py turns them into ICN#/ics#
(black where a colour is dark, the mask where anything is drawn) and
icl4/ics4/icl8/ics8 (the nearest colour of the standard 4-bit and 8-bit
tables).

    uv run --with pillow python Generators/finder_icons.py out.png
draws them all, four times their size, to look at.
"""

K = (0x00, 0x00, 0x00)
W = (0xFF, 0xFF, 0xFF)


def grey(v):
    return (v, v, v)


G1, G2, G3, G4, G5, G6, G7, G8, G9, GA, GB = (grey(v) for v in (
    0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x99, 0x88, 0x77, 0x66, 0x55, 0x44))
# Folder lavenders (the 8-bit cube's)
L0 = (0xCC, 0xCC, 0xFF)
L1 = (0x99, 0x99, 0xFF)
L2 = (0x66, 0x66, 0xCC)
L3 = (0x33, 0x33, 0x99)
BLUE = (0x33, 0x66, 0xCC)
SKY = (0x66, 0x99, 0xFF)
GREEN = (0x00, 0xCC, 0x00)
DKGREEN = (0x00, 0x66, 0x00)
RED = (0xCC, 0x00, 0x00)
YELLOW = (0xFF, 0xCC, 0x00)
TAN = (0xCC, 0x99, 0x66)
BROWN = (0x99, 0x66, 0x33)
DKBROWN = (0x66, 0x33, 0x00)


class Canvas:
    def __init__(self, n):
        self.n = n
        self.px = [[None] * n for _ in range(n)]

    def set(self, x, y, c):
        if 0 <= x < self.n and 0 <= y < self.n:
            self.px[y][x] = c

    def get(self, x, y):
        return self.px[y][x] if 0 <= x < self.n and 0 <= y < self.n else None

    def fill(self, l, t, r, b, c):
        for y in range(t, b):
            for x in range(l, r):
                self.set(x, y, c)

    def hline(self, l, r, y, c=K):
        for x in range(l, r):
            self.set(x, y, c)

    def vline(self, x, t, b, c=K):
        for y in range(t, b):
            self.set(x, y, c)

    def frame(self, l, t, r, b, c=K, inside=None):
        if inside:
            self.fill(l, t, r, b, inside)
        self.hline(l, r, t, c)
        self.hline(l, r, b - 1, c)
        self.vline(l, t, b, c)
        self.vline(r - 1, t, b, c)

    def bevel(self, l, t, r, b, face, light, dark, outline=K):
        """A raised box: outline, a light edge top and left inside it, a
        dark one bottom and right."""
        self.frame(l, t, r, b, outline, face)
        self.hline(l + 1, r - 1, t + 1, light)
        self.vline(l + 1, t + 1, b - 1, light)
        self.hline(l + 2, r - 1, b - 2, dark)
        self.vline(r - 2, t + 2, b - 1, dark)

    def dither(self, l, t, r, b, c):
        """Every other pixel of a box (a lighter or darker tint)."""
        for y in range(t, b):
            for x in range(l, r):
                if (x + y) % 2 == 0 and self.get(x, y) is not None:
                    self.set(x, y, c)

    def line(self, x0, y0, x1, y1, c=K):
        dx, dy = abs(x1 - x0), -abs(y1 - y0)
        sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
        err = dx + dy
        while True:
            self.set(x0, y0, c)
            if x0 == x1 and y0 == y1:
                break
            e2 = 2 * err
            if e2 >= dy:
                err += dy
                x0 += sx
            if e2 <= dx:
                err += dx
                y0 += sy

    def paste(self, other, ox, oy):
        for y in range(other.n):
            for x in range(other.n):
                if other.px[y][x] is not None:
                    self.set(ox + x, oy + y, other.px[y][x])

    def art(self, ox, oy, rows, colours):
        """Pixel art: a character per pixel, '.' left as it is."""
        for y, row in enumerate(rows):
            for x, ch in enumerate(row):
                if ch != ".":
                    self.set(ox + x, oy + y, colours[ch])


# ---------------------------------------------------------------------------
# Documents and applications

def document(n):
    c = Canvas(n)
    if n == 32:
        l, t, r, b, fold = 5, 1, 27, 31, 8
    else:
        l, t, r, b, fold = 2, 0, 14, 16, 4
    c.frame(l, t, r, b, K, W)
    # the page's shade along its right and bottom edges
    c.vline(r - 2, t + fold + 1, b - 1, G2)
    c.hline(l + 1, r - 1, b - 2, G2)
    if n == 32:
        c.vline(r - 3, t + fold + 2, b - 2, G1)
        c.hline(l + 2, r - 2, b - 3, G1)
    # the dog-ear: the corner cut and folded down
    for i in range(fold):
        c.hline(r - fold + i + 1, r, t + i, None)
        c.set(r - fold + i, t + i, K)
    for i in range(fold):
        for x in range(r - fold, r - fold + i + 1):
            c.set(x, t + i, G1 if x - (r - fold) < i // 2 + 1 else G3)
    c.vline(r - fold, t, t + fold + 1, K)
    c.hline(r - fold, r, t + fold, K)
    c.line(r - fold, t, r - 1, t + fold - 1)
    return c


def stationery(n):
    c = document(n)
    if n == 32:
        c.fill(5, 25, 27, 31, None)
        c.frame(5, 24, 27, 31, K, W)
        c.hline(6, 26, 29, G2)
        c.hline(7, 25, 27, G4)
        c.hline(6, 26, 24, K)
        c.hline(6, 26, 26, G3)
    else:
        c.hline(3, 13, 12, K)
        c.hline(3, 13, 14, G4)
    return c


def application(n):
    """A diamond, as every Mac's generic application was, here cut like
    a gem: light faces to the top left, shaded ones below."""
    c = Canvas(n)
    h = n // 2
    r = h - 1
    for y in range(n):
        d = abs(y - h + 0.5)
        half = int(r - d + 0.5)
        if half <= 0:
            continue
        for x in range(h - half, h + half):
            above = y < h
            left = x < h
            c.set(x, y, G1 if above and left else W if above else G3 if left else G5)
        c.set(h - half, y, K)
        c.set(h + half - 1, y, K)
    c.hline(h - 1, h + 1, 0 if n == 32 else 0, K)
    c.hline(h - 1, h + 1, n - 1, K)
    # a stylus on a sheet across the middle: making things
    if n == 32:
        c.art(8, 9, [
            "...........##",
            "..........#y#",
            ".........#yy#",
            "........#yy#.",
            ".......#yy#..",
            "......#yy#...",
            ".....#yy#....",
            "....#kk#.....",
            "...#kk#......",
            "...##........",
            "..#..........",
        ], {"#": K, "y": YELLOW, "k": GA})
        c.hline(9, 17, 21, BLUE)
        c.hline(10, 15, 22, SKY)
    else:
        c.line(5, 10, 10, 5, YELLOW)
        c.line(5, 11, 11, 5, K)
        c.set(4, 11, K)
    return c


def desk_accessory(n):
    """A small window with a title bar and keys: an accessory."""
    c = Canvas(n)
    if n == 32:
        c.frame(3, 3, 29, 29, K, W)
        c.fill(4, 4, 28, 10, G2)
        for y in (5, 7):
            c.hline(10, 27, y, G6)
        c.frame(5, 5, 9, 9, K, W)
        c.hline(3, 29, 10, K)
        c.vline(29, 4, 30, G6)
        c.hline(4, 30, 29, G6)
        for row in range(3):
            for col in range(3):
                x, y = 7 + col * 6, 13 + row * 5
                c.bevel(x, y, x + 5, y + 4, G3, W, G6)
    else:
        c.frame(1, 1, 15, 15, K, W)
        c.fill(2, 2, 14, 5, G2)
        c.hline(1, 15, 5, K)
        for x in (3, 7, 11):
            for y in (7, 10):
                c.fill(x, y, x + 2, y + 2, G6)
    return c


def suitcase(n):
    """A suitcase, for files of fonts or desk accessories."""
    c = Canvas(n)
    if n == 32:
        c.frame(11, 5, 21, 11, K)            # handle
        c.frame(12, 6, 20, 11, K)
        c.hline(13, 19, 7, G6)
        c.frame(1, 10, 31, 29, K, TAN)       # body
        c.hline(2, 30, 11, (0xFF, 0xCC, 0x99))
        c.vline(2, 11, 28, (0xFF, 0xCC, 0x99))
        c.hline(2, 30, 27, BROWN)
        c.vline(29, 11, 28, BROWN)
        for x in (7, 23):                    # straps
            c.vline(x, 10, 29, DKBROWN)
            c.vline(x + 1, 11, 28, BROWN)
        c.bevel(13, 12, 19, 16, YELLOW, W, BROWN)  # catch
    else:
        c.frame(5, 2, 11, 6, K)
        c.frame(0, 5, 16, 15, K, TAN)
        c.hline(1, 15, 6, (0xFF, 0xCC, 0x99))
        for x in (4, 11):
            c.vline(x, 5, 15, DKBROWN)
    return c


# ---------------------------------------------------------------------------
# Folders

def folder(n, open_=False):
    c = Canvas(n)
    if n == 32:
        # the tab, its top corners cut
        c.hline(3, 12, 6, K)
        c.set(2, 7, K)
        c.set(12, 7, K)
        c.hline(3, 12, 7, W)
        c.hline(2, 13, 8, L0)
        c.set(3, 8, W)
        c.vline(1, 8, 10, K)
        c.hline(13, 31, 8, K)
        c.set(13, 7, None)
        c.hline(13, 30, 9, L0)
        # the body
        c.frame(1, 9, 32, 28, K, L0)
        c.hline(2, 13, 9, L0)
        c.hline(13, 31, 9, W)
        c.vline(2, 8, 27, W)
        c.hline(3, 31, 10, L0)
        c.hline(3, 31, 26, L1)
        c.vline(30, 10, 27, L1)
        c.dither(3, 21, 30, 26, L1)
        c.set(13, 8, K)
        if open_:
            c.fill(3, 11, 30, 26, L2)
            c.dither(3, 11, 30, 26, L3)
    else:
        c.hline(1, 6, 2, K)
        c.set(0, 3, K)
        c.set(6, 3, K)
        c.hline(1, 6, 3, W)
        c.frame(0, 4, 16, 14, K, L0)
        c.hline(7, 15, 4, K)
        c.hline(1, 15, 5, W)
        c.vline(1, 5, 13, W)
        c.hline(2, 15, 12, L1)
        c.vline(14, 6, 13, L1)
        c.dither(2, 9, 14, 12, L1)
        if open_:
            c.fill(2, 6, 14, 12, L2)
    return c


def badge(n, art32, art16, colours, at32=(10, 12), at16=(5, 6)):
    """A folder with a picture on its face."""
    def draw(size):
        c = folder(size)
        if size == 32:
            c.art(at32[0], at32[1], art32, colours)
        else:
            c.art(at16[0], at16[1], art16, colours)
        return c
    return draw(n)


BADGE_COLOURS = {"#": K, "w": W, "g": G3, "d": G6, "b": BLUE, "s": SKY, "y": YELLOW, "r": RED,
                 "G": GREEN, "l": L2, "t": TAN}


def system_folder(n):
    """A folder with a small Macintosh on it."""
    return badge(n, [
        "..#########..",
        "..#wwwwwwg#..",
        "..#w#####d#..",
        "..#w#sss#d#..",
        "..#w#sss#d#..",
        "..#w#####d#..",
        "..#wwwwwwd#..",
        "..#wG.##wd#..",
        "..#ddddddd#..",
        ".###########.",
        ".#ddddddddd#.",
        ".###########.",
    ], [
        ".####.",
        ".#ss#.",
        ".#ss#.",
        ".####.",
        "######",
    ], BADGE_COLOURS, at16=(5, 6))


def apple_menu_folder(n):
    """A menu pulled down."""
    return badge(n, [
        "###########",
        "#wwwwwwwww#",
        "#w##w##w#w#",
        "#wwwwwwwww#",
        "#bbbbbbbbb#",
        "#bwwbwwwbb#",
        "#bbbbbbbbb#",
        "#wwwwwwwww#",
        "#w##w###ww#",
        "#wwwwwwwww#",
        "###########",
    ], [
        "#####",
        "#w#w#",
        "#bbb#",
        "#w#w#",
        "#####",
    ], BADGE_COLOURS, at32=(10, 13), at16=(6, 6))


def startup_folder(n):
    """The power key's symbol."""
    return badge(n, [
        "....###....",
        "..#.###.#..",
        ".##.###.##.",
        "##..###..##",
        "#...###...#",
        "#....#....#",
        "#.........#",
        "##.......##",
        ".##.....##.",
        "..#######..",
        "....###....",
    ], [
        "..#..",
        "#.#.#",
        "#.#.#",
        "#...#",
        ".###.",
    ], BADGE_COLOURS, at32=(10, 13), at16=(6, 6))


def shutdown_folder(n):
    """The power symbol, dimmed."""
    return badge(n, [
        "....ddd....",
        "..d.ddd.d..",
        ".dd.ddd.dd.",
        "dd..ddd..dd",
        "d...ddd...d",
        "d....d....d",
        "d.........d",
        "dd.......dd",
        ".dd.....dd.",
        "..ddddddd..",
        "....ddd....",
    ], [
        "..d..",
        "d.d.d",
        "d.d.d",
        "d...d",
        ".ddd.",
    ], BADGE_COLOURS, at32=(10, 13), at16=(6, 6))


def control_panels_folder(n):
    """Two sliders in their tracks."""
    return badge(n, [
        "...###.......",
        "...#w#.......",
        "####w########",
        "...#g#.......",
        "...###.......",
        ".............",
        "........###..",
        "........#w#..",
        "#########w###",
        "........#g#..",
        "........###..",
    ], [
        ".#....",
        "######",
        "....#.",
        "######",
    ], BADGE_COLOURS, at32=(9, 13), at16=(5, 6))


def extensions_folder(n):
    """A piece of a jigsaw puzzle."""
    return badge(n, [
        "....###......",
        "...#sss#.....",
        "####sss####..",
        "#sssssssss#..",
        "#ssssssssss##",
        "#sssssssssss#",
        "#ssssssssss##",
        "#sssssssss#..",
        "#sssssssss#..",
        "###########..",
    ], [
        "..#...",
        "#####.",
        "#sss##",
        "#sss#.",
        "#####.",
    ], BADGE_COLOURS, at32=(10, 13), at16=(5, 6))


def preferences_folder(n):
    """A switch: on and off."""
    return badge(n, [
        ".###..#####",
        "#www#.....",
        "#w#w#.....",
        "#www#.#####",
        ".###......",
        "...........",
        ".###..#####",
        "#www#......",
        "#www#......",
        "#www#.#####",
        ".###.......",
    ], [
        "##.###",
        "......",
        "###.##",
    ], BADGE_COLOURS, at32=(10, 12), at16=(5, 7))


def fonts_folder(n):
    """The letter A."""
    return badge(n, [
        "....##....",
        "....##....",
        "...####...",
        "...#..#...",
        "..##..##..",
        "..######..",
        ".##....##.",
        ".##....##.",
        "###....###",
    ], [
        "..#..",
        ".#.#.",
        ".###.",
        "#...#",
    ], BADGE_COLOURS, at32=(11, 13), at16=(6, 7))


def help_folder(n):
    """A question mark."""
    return badge(n, [
        "...#####...",
        "..##...##..",
        "..##...##..",
        ".......##..",
        "......##...",
        ".....##....",
        ".....##....",
        "...........",
        ".....##....",
        ".....##....",
    ], [
        ".###.",
        "#...#",
        "..##.",
        "..#..",
        ".....",
        "..#..",
    ], BADGE_COLOURS, at32=(10, 13), at16=(6, 6))


SCROLL32 = [
    ".#########.",
    "#ttttttttt#",
    ".#########.",
    ".#wwwwwww#.",
    ".#w#####w#.",
    ".#wwwwwww#.",
    ".#w####ww#.",
    ".#wwwwwww#.",
    ".#w#####w#.",
    ".#########.",
    "#ttttttttt#",
    ".#########.",
]
SCROLL16 = [
    ".####.",
    "#tttt#",
    ".#ww#.",
    ".#w##.",
    ".####.",
    "#tttt#",
]


def scripts_folder(n):
    """A scroll."""
    return badge(n, SCROLL32, SCROLL16, BADGE_COLOURS, at32=(10, 12), at16=(5, 5))


def scripting_additions_folder(n):
    """A scroll with something added: a green plus."""
    def plus(rows, at, size):
        rows = [list(r + "." * 4) for r in rows]
        x0, y0 = at
        arm = size // 2
        for k in range(size):
            for (x, y) in ((x0 + k, y0 + arm), (x0 + arm, y0 + k)):
                rows[y][x] = "G"
        # an outline round the plus
        for y in range(len(rows)):
            for x in range(len(rows[y])):
                if rows[y][x] != "G":
                    near = any(0 <= y + dy < len(rows) and 0 <= x + dx < len(rows[y]) and rows[y + dy][x + dx] == "G"
                               for dy in (-1, 0, 1) for dx in (-1, 0, 1))
                    if near and rows[y][x] in ".twd":
                        rows[y][x] = "#"
        return ["".join(r) for r in rows]
    return badge(n, plus(SCROLL32[:-1], (8, 5), 5), plus(SCROLL16, (5, 2), 3), BADGE_COLOURS,
                 at32=(9, 12), at16=(4, 5))


def contextual_menu_items_folder(n):
    """The pointer on a menu that came up where it clicked."""
    return badge(n, [
        "#...........",
        "##..........",
        "#w#.........",
        "#ww########.",
        "#www#wwwww#d",
        "#wwww#bbbb#d",
        "#ww###bbbb#d",
        "##.#wwwwww#d",
        "#..#w#w##w#d",
        "...#wwwwww#d",
        "...########d",
        "....ddddddddd",
    ], [
        "#.....",
        "##....",
        "#w####",
        "##bbb#",
        "..#ww#",
        "..####",
    ], BADGE_COLOURS, at32=(10, 12), at16=(5, 5))


def control_strip_modules_folder(n):
    """A strip of modules with its tab."""
    return badge(n, [
        "############.",
        "#GG#yy#ss#dd#",
        "#GG#yy#ss#dd##",
        "#GG#yy#ss#dd##",
        "#GG#yy#ss#dd#",
        "############.",
    ], [
        "######",
        "#G#y##",
        "######",
    ], BADGE_COLOURS, at32=(9, 15), at16=(5, 8))


def application_support_folder(n):
    """An application's diamond."""
    return badge(n, [
        ".....#.....",
        "....#w#....",
        "...#www#...",
        "..#wwbww#..",
        ".#wwbbbww#.",
        "#wwbbbbbww#",
        ".#wwbbbww#.",
        "..#wwbww#..",
        "...#www#...",
        "....#w#....",
        ".....#.....",
    ], [
        "..#..",
        ".#w#.",
        "#wbw#",
        ".#w#.",
        "..#..",
    ], BADGE_COLOURS, at32=(10, 12), at16=(6, 6))


def printer_descriptions_folder(n):
    """A printer with its page."""
    return badge(n, [
        "...######...",
        "...#wwww#...",
        "...#w##w#...",
        ".##########.",
        "#gggggggggg#",
        "#ggggggggGg#",
        "#dddddddddd#",
        "############",
        "...#wwww#...",
        "...#w##w#...",
        "...######...",
    ], [
        ".####.",
        "######",
        "#gggG#",
        "######",
        ".#ww#.",
    ], BADGE_COLOURS, at32=(10, 12), at16=(5, 6))


def launcher_items_folder(n):
    """A window of big buttons."""
    return badge(n, [
        "###########",
        "#ddddddddd#",
        "###########",
        "#wwwwwwwww#",
        "#w###w###w#",
        "#w#b#w#G#w#",
        "#w###w###w#",
        "#wwwwwwwww#",
        "###########",
    ], [
        "######",
        "#b##G#",
        "######",
    ], BADGE_COLOURS, at32=(10, 14), at16=(5, 7))


def disabled(design):
    """A special folder turned off (the Extensions Manager's "Disabled"
    folders): its picture greyed, a red stroke across it."""
    def draw(n):
        on = design(n)
        plain = folder(n)
        c = Canvas(n)
        lo, hi = None, None
        for y in range(n):
            for x in range(n):
                px = on.px[y][x]
                c.px[y][x] = px
                if px != plain.px[y][x]:
                    lo = (min(lo[0], x), min(lo[1], y)) if lo else (x, y)
                    hi = (max(hi[0], x), max(hi[1], y)) if hi else (x, y)
                    c.px[y][x] = G6 if px is not None and dark(px) else G3
        if lo:
            c.line(lo[0] - 1, hi[1] + 1, hi[0] + 1, lo[1] - 1, RED)
            if n == 32:
                c.line(lo[0], hi[1] + 1, hi[0] + 1, lo[1], RED)
        return c
    return draw


# ---------------------------------------------------------------------------
# Disks and the Trash

def hard_disk(n):
    c = Canvas(n)
    if n == 32:
        # the top, seen from a little above
        c.hline(5, 31, 10, K)
        for i, y in enumerate(range(11, 14)):
            c.set(4 - i, y, K)
            c.hline(5 - i, 30, y, G2 if i else G1)
        c.vline(30, 10, 25, K)
        # the front
        c.frame(1, 14, 31, 25, K, G3)
        c.hline(2, 30, 15, G1)
        c.vline(2, 15, 24, G1)
        c.hline(2, 30, 23, G6)
        c.vline(29, 15, 24, G6)
        c.hline(2, 30, 14, K)
        c.fill(5, 18, 7, 20, GREEN)          # the light
        c.set(5, 18, (0x99, 0xFF, 0x99))
        c.hline(16, 27, 18, GB)              # a slot
        c.hline(16, 27, 19, W)
        c.dither(9, 21, 28, 23, G4)
    else:
        c.hline(2, 16, 4, K)
        c.set(1, 5, K)
        c.hline(2, 15, 5, G1)
        c.vline(15, 4, 12, K)
        c.frame(0, 6, 16, 12, K, G3)
        c.hline(1, 15, 7, G1)
        c.hline(1, 15, 10, G6)
        c.set(2, 8, GREEN)
        c.hline(8, 13, 8, GB)
    return c


def floppy(n):
    c = Canvas(n)
    if n == 32:
        c.frame(2, 2, 30, 30, K, GA)
        c.set(29, 2, None)
        c.set(28, 3, K)
        c.set(29, 3, K)
        c.hline(3, 28, 3, G8)
        c.vline(3, 3, 29, G8)
        c.hline(4, 29, 28, GB)
        c.vline(28, 4, 29, GB)
        # the shutter, a metal slide with a window
        c.frame(8, 2, 24, 13, K, G3)
        c.hline(9, 23, 3, G1)
        c.vline(9, 3, 12, G1)
        c.hline(9, 23, 11, G6)
        c.frame(17, 4, 21, 10, K, GB)
        # the label
        c.frame(6, 16, 26, 30, K, W)
        for y in (19, 22, 25):
            c.hline(8, 24, y, G4)
        c.fill(4, 26, 6, 28, K)              # write-protect hole
    else:
        c.frame(1, 1, 15, 15, K, GA)
        c.frame(4, 1, 12, 7, K, G3)
        c.fill(8, 2, 10, 6, GB)
        c.frame(3, 8, 13, 15, K, W)
        c.hline(4, 12, 10, G4)
        c.hline(4, 12, 12, G4)
    return c


def trash(n, full=False):
    c = Canvas(n)
    if n == 32:
        top, bottom = 10, 31
        # the can, a little narrower at the foot, shaded as a cylinder
        shades = [G5, G4, G3, G2, G1, W, W, G1, G2, G2, G3, G3, G4, G4, G5, G5, G6, G7]
        for y in range(top, bottom):
            inset = (y - top) // 10
            l, r = 6 + inset, 26 - inset
            for x in range(l, r):
                k = (x - l) * len(shades) // (r - l)
                c.set(x, y, shades[k])
            c.set(l, y, K)
            c.set(r - 1, y, K)
        c.hline(7, 25, bottom - 1, K)
        # ribs
        for x in (10, 14, 18, 22):
            c.vline(x, top + 2, bottom - 2, G7)
            c.vline(x + 1, top + 2, bottom - 2, G1)
        # the lid and its handle
        lid = 6
        c.frame(4, lid, 28, lid + 4, K, G3)
        c.hline(5, 27, lid + 1, W)
        c.hline(5, 27, lid + 2, G2)
        c.frame(12, lid - 3, 20, lid + 1, K, G4)
        c.hline(13, 19, lid - 2, G1)
        c.hline(13, 19, lid, K)
        if full:
            # papers heaped up, the lid sitting on them
            for y in range(0, lid + 4):
                for x in range(0, 32):
                    if c.get(x, y) is not None:
                        c.set(x, y, None)
            c.art(3, 0, [
                ".....#####.....#####....",
                "...##wwwww#...#wwwww##..",
                "..#wwwwwwww#.#wwwwwwww#.",
                ".#wwwgwwwwwww#wwwwgwwww#",
                "#wwwwwwwgwwwwwwwwwwwwww#",
                "#wwgwwwwwwwwwgwwwwwwgww#",
            ], {"#": K, "w": W, "g": G4})
            c.frame(3, 5, 29, 9, K, G3)
            c.hline(4, 28, 6, W)
            c.hline(4, 28, 7, G2)
            c.frame(12, 2, 20, 6, K, G4)
            c.hline(13, 19, 3, G1)
    else:
        for y in range(5, 16):
            l, r = 3 + (y > 12), 13 - (y > 12)
            for x in range(l, r):
                c.set(x, y, G1 if x < 6 else G3 if x < 10 else G5)
            c.set(l, y, K)
            c.set(r - 1, y, K)
        c.hline(4, 12, 15, K)
        for x in (6, 9):
            c.vline(x, 7, 14, G7)
        c.frame(2, 3, 14, 5, K, G3)
        c.frame(6, 1, 10, 4, K, G4)
        if full:
            c.art(1, 0, [
                ".###..####.",
                "#www##wwww#",
                "#wwwwwwwwww#",
            ], {"#": K, "w": W})
            c.frame(1, 3, 15, 5, K, G3)
    return c


def desktop(n):
    c = Canvas(n)
    if n == 32:
        c.bevel(3, 2, 29, 25, G2, W, G6)     # the monitor
        c.frame(6, 5, 26, 20, K, SKY)        # its screen
        c.hline(7, 25, 6, W)
        c.dither(7, 8, 25, 19, (0x99, 0xCC, 0xFF))
        c.fill(9, 9, 12, 12, W)
        c.fill(5, 22, 7, 23, GREEN)
        c.frame(11, 25, 21, 28, K, G4)       # the stand
        c.frame(7, 27, 25, 31, K, G3)
        c.hline(8, 24, 28, G1)
    else:
        c.frame(1, 1, 15, 12, K, G2)
        c.frame(3, 3, 13, 10, K, SKY)
        c.frame(5, 12, 11, 15, K, G4)
    return c


def macintosh(n):
    """A compact Macintosh, for About This Macintosh (Gestalt 'micn')."""
    c = Canvas(n)
    if n == 32:
        c.bevel(6, 1, 26, 27, G1, W, G6)     # the case
        c.frame(9, 4, 23, 16, K, SKY)        # the screen
        c.hline(10, 22, 5, W)
        c.fill(12, 8, 14, 10, K)             # a happy face
        c.fill(18, 8, 20, 10, K)
        c.hline(13, 19, 12, K)
        c.set(12, 11, K)
        c.set(19, 11, K)
        c.hline(15, 22, 21, K)               # the floppy slot
        c.hline(15, 22, 22, W)
        c.fill(9, 22, 11, 23, GREEN)         # the light
        c.frame(5, 26, 27, 31, K, G4)        # the base
        c.hline(6, 26, 27, G2)
    else:
        c.frame(3, 0, 13, 13, K, G1)
        c.frame(5, 2, 11, 8, K, SKY)
        c.hline(8, 12, 10, K)
        c.frame(2, 13, 14, 16, K, G4)
    return c


def open_folder(n):
    return folder(n, open_=True)


def full_trash(n):
    return trash(n, True)


# The families by their resource IDs.
FAMILIES = {
    -4000: document, -3999: folder, -3998: floppy, -3997: open_folder,
    -3996: application, -3995: hard_disk, -3993: trash, -3992: desktop,
    -3991: desk_accessory, -3985: stationery, -3984: full_trash, -3983: system_folder,
    -3982: apple_menu_folder, -3981: startup_folder, -3976: control_panels_folder,
    -3974: preferences_folder, -3973: extensions_folder, -3970: suitcase,
    -3968: fonts_folder, -3967: shutdown_folder,
    # Mac OS 8's special folders (Icon Services' kinds; IDs of our own)
    -3950: help_folder, -3949: scripts_folder, -3948: scripting_additions_folder,
    -3947: contextual_menu_items_folder, -3946: control_strip_modules_folder,
    -3945: application_support_folder, -3944: printer_descriptions_folder,
    -3943: launcher_items_folder,
    -3942: disabled(extensions_folder), -3941: disabled(control_panels_folder),
    -3940: disabled(system_folder), -3939: disabled(startup_folder), -3938: disabled(shutdown_folder),
}
# The other special folders (owned, drop box, shared, mounted, Print
# Monitor ...) look like plain folders here.
for fid in (-3980, -3979, -3978, -3977, -3975, -3965, -3960):
    FAMILIES[fid] = folder


# ---------------------------------------------------------------------------
# The standard colour tables, and the families as resources

def std8():
    out = []
    for i in range(256):
        if i < 215:
            out.append(((5 - i // 36) * 0x33, (5 - (i // 6) % 6) * 0x33, (5 - i % 6) * 0x33))
        elif i == 255:
            out.append((0, 0, 0))
        else:
            v = (0xEE, 0xDD, 0xBB, 0xAA, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11)[(i - 215) % 10]
            ramp = (i - 215) // 10
            out.append(((v, 0, 0), (0, v, 0), (0, 0, v), (v, v, v))[ramp])
    return out


STD4 = [(0xFF, 0xFF, 0xFF), (0xFC, 0xF3, 0x05), (0xFF, 0x64, 0x02), (0xDD, 0x08, 0x06),
        (0xF2, 0x08, 0x84), (0x46, 0x00, 0xA5), (0x00, 0x00, 0xD4), (0x02, 0xAB, 0xEA),
        (0x1F, 0xB7, 0x14), (0x00, 0x64, 0x11), (0x56, 0x2C, 0x05), (0x90, 0x71, 0x3A),
        (0xC0, 0xC0, 0xC0), (0x80, 0x80, 0x80), (0x40, 0x40, 0x40), (0x00, 0x00, 0x00)]
STD8 = std8()


def nearest(table, c):
    best, bi = None, 0
    for i, t in enumerate(table):
        d = (t[0] - c[0]) ** 2 + (t[1] - c[1]) ** 2 + (t[2] - c[2]) ** 2
        if best is None or d < best:
            best, bi = d, i
    return bi


def nearest4(c):
    """The 4-bit colour: greys and lavenders keep to the greys (the
    sixteen colours have no pale tints), others the nearest hue."""
    if max(c) - min(c) <= 0x33 or (c[2] > c[0] and c[0] == c[1] and c[0] >= 0x99):
        lum = (c[0] * 30 + c[1] * 59 + c[2] * 11) // 100
        return min(((0, 0xFF), (12, 0xC0), (13, 0x80), (14, 0x40), (15, 0)), key=lambda g: abs(g[1] - lum))[0]
    return nearest(STD4, c)


def dark(c):
    """Black in the 1-bit icon."""
    return (c[0] * 30 + c[1] * 59 + c[2] * 11) // 100 < 0x60


def bits(rows, n):
    out = bytearray()
    for r in rows:
        for x in range(0, n, 8):
            b = 0
            for k in range(8):
                if r[x + k]:
                    b |= 0x80 >> k
            out.append(b)
    return bytes(out)


def family(draw):
    """ICN#, icl4, icl8, ics#, ics4, ics8 of a design."""
    out = {}
    for n, mono, c4, c8 in ((32, "ICN#", "icl4", "icl8"), (16, "ics#", "ics4", "ics8")):
        px = draw(n).px
        image = [[c is not None and dark(c) for c in row] for row in px]
        mask = [[c is not None for c in row] for row in px]
        out[mono] = bits(image, n) + bits(mask, n)
        b4, b8 = bytearray(), bytearray()
        for row in px:
            v4 = [nearest4(c) if c is not None else 0 for c in row]
            b8 += bytes(nearest(STD8, c) if c is not None else 0 for c in row)
            for i in range(0, n, 2):
                b4.append(v4[i] << 4 | v4[i + 1])
        out[c4] = bytes(b4)
        out[c8] = bytes(b8)
    return out


def preview(path, scale=4):
    """Every family at 8, 4 and 1 bits, large and small, on grey."""
    from PIL import Image
    ids = sorted(FAMILIES)
    cell = 36
    img = Image.new("RGB", (cell * len(ids), cell * 6), (0xBB, 0xBB, 0xBB))
    for col, rid in enumerate(ids):
        fam = family(FAMILIES[rid])
        for row, (n, mono, c4, c8) in enumerate(((32, "ICN#", "icl4", "icl8"), (16, "ics#", "ics4", "ics8"))):
            plane = n * n // 8
            for k, depth in enumerate((8, 4, 1)):
                y0 = (row * 3 + k) * cell
                for y in range(n):
                    for x in range(n):
                        i = y * n + x
                        if not fam[mono][plane + i // 8] & (0x80 >> (i % 8)):
                            continue
                        if depth == 8:
                            c = STD8[fam[c8][i]]
                        elif depth == 4:
                            v = fam[c4][i // 2]
                            c = STD4[(v >> 4) if i % 2 == 0 else (v & 15)]
                        else:
                            c = K if fam[mono][i // 8] & (0x80 >> (i % 8)) else W
                        img.putpixel((col * cell + 2 + x, y0 + 2 + y), c)
    img = img.resize((img.width * scale, img.height * scale), Image.NEAREST)
    img.save(path)


if __name__ == "__main__":
    import sys
    preview(sys.argv[1])
