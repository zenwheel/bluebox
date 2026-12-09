/*
 * The Jigsaw Puzzle: a picture cut into pieces with tabs and blanks,
 * scattered over a board, to be put together again.  The picture is a map
 * of the world (drawn here, our own outlines of the continents) or the
 * picture on the Clipboard.  A piece is dragged with the mouse (its grey
 * outline follows); dropped beside a neighbour where it fits, it locks to
 * it and they move together after that; when every piece is in one, the
 * puzzle is done and a sound says so.  The Jigsaw menu starts over, and
 * chooses Large, Medium or Small pieces, the World Map or the Clipboard
 * Picture (Paste takes the Clipboard's picture too).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deskacc_internal.h"

static const char *const icon[32] = {
    "                                ",
    "                                ",
    "   #########       #########    ",
    "   #       #       #       #    ",
    "   #       #       #       #    ",
    "   #       ##     ##       #    ",
    "   #        #     #        #    ",
    "   #       ##     ##       #    ",
    "   #       #       #       #    ",
    "   ###  ####       ###  ####    ",
    "     #  #            #  #       ",
    "     ####            ####       ",
    "                                ",
    "   #########                    ",
    "   #       #                    ",
    "   #       #   #########        ",
    "   #       #   #       #        ",
    "   #       #   #       #        ",
    "   #       #  ##       ##       ",
    "   #       #  #         #       ",
    "   #       #  ##       ##       ",
    "   #########   #       #        ",
    "               #       #        ",
    "               ###  ####        ",
    "                 #  #           ",
    "               ###  ####        ",
    "               #       #        ",
    "               #########        ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
};

enum { WIN_W = 460, WIN_H = 301, MENU_ID = -15802, MAX_COLS = 8, MAX_ROWS = 6, MAX_PIECES = MAX_COLS * MAX_ROWS };
enum { ITEM_START = 1, ITEM_LARGE = 3, ITEM_MEDIUM, ITEM_SMALL, ITEM_MAP = 7, ITEM_CLIP };
enum { SNAP = 8 };
static const int sizes[3][2] = { { 4, 2 }, { 6, 3 }, { 8, 4 } }; /* cols, rows: Large, Medium, Small */

typedef struct {
    int16_t col, row;
    int16_t h, v;       /* where its cell's top left is on the board */
    int16_t group;
    gaddr rgn;          /* its shape, its cell's top left at (0, 0) */
} piece;

static struct {
    gaddr window, pict_gw;
    int size;            /* 0 large, 1 medium, 2 small */
    bool clipboard;
    int cols, rows, pw, ph; /* the picture: pieces across, down, and its size */
    int cw, chh;          /* a cell's size */
    piece pieces[MAX_PIECES];
    int npieces;          /* in drawing order, the last on top */
    bool done;
    uint32_t seed;
} jg;

static uint32_t rnd(void)
{
    jg.seed = jg.seed * 1103515245u + 12345u;
    return (jg.seed >> 16) & 0x7FFF;
}

/* ---- The world map ---- */

/* Our own outlines, (longitude, latitude) pairs, each ended by a pair of 999. */
static const int16_t land[] = {
    /* North America */
    -168, 66, -162, 70, -140, 70, -125, 70, -95, 72, -80, 73, -65, 62, -60, 55, -55, 50, -66, 45, -70, 42, -76, 35,
    -81, 31, -80, 25, -82, 27, -84, 30, -90, 29, -97, 27, -97, 22, -92, 18, -87, 21, -88, 16, -83, 10, -79, 8, -83, 8,
    -86, 12, -92, 14, -105, 20, -110, 24, -112, 30, -117, 32, -122, 37, -124, 42, -124, 48, -130, 54, -140, 60,
    -152, 60, -160, 58, -165, 62, 999, 999,
    /* Greenland */
    -55, 60, -45, 60, -35, 65, -20, 70, -20, 80, -40, 83, -60, 82, -70, 77, -60, 70, 999, 999,
    /* South America */
    -80, 8, -72, 12, -62, 10, -52, 5, -35, -5, -38, -13, -41, -22, -48, -26, -58, -35, -65, -42, -68, -52, -74, -52,
    -73, -40, -71, -30, -70, -18, -76, -14, -81, -5, -80, 0, 999, 999,
    /* Europe and Asia */
    -10, 36, -9, 43, -2, 44, -5, 48, 2, 51, 8, 54, 9, 57, 5, 62, 15, 69, 25, 71, 40, 68, 45, 68, 60, 70, 70, 73,
    80, 73, 100, 78, 113, 74, 140, 72, 170, 70, 180, 68, 178, 64, 162, 61, 155, 59, 137, 55, 141, 53, 142, 47,
    131, 43, 129, 35, 125, 40, 119, 39, 122, 37, 121, 30, 117, 23, 108, 21, 109, 12, 104, 10, 103, 1, 98, 16,
    92, 21, 88, 22, 80, 15, 77, 8, 72, 20, 66, 25, 57, 25, 50, 30, 56, 26, 58, 23, 52, 16, 43, 13, 35, 32, 36, 36,
    26, 40, 23, 36, 20, 40, 16, 38, 12, 44, 8, 44, 3, 43, -5, 36, 999, 999,
    /* Africa */
    -17, 21, -17, 15, -13, 8, -8, 4, 5, 5, 9, 4, 10, -3, 13, -12, 12, -18, 15, -27, 18, -34, 26, -34, 33, -28,
    35, -20, 40, -15, 40, -5, 51, 11, 44, 11, 38, 18, 33, 28, 32, 31, 20, 31, 10, 37, 0, 36, -6, 35, -10, 30,
    999, 999,
    /* Australia */
    114, -22, 114, -34, 118, -35, 125, -33, 131, -31, 137, -34, 140, -38, 147, -39, 150, -37, 153, -31, 153, -25,
    146, -19, 142, -11, 136, -12, 131, -12, 126, -14, 122, -18, 999, 999,
    /* Antarctica */
    -180, -78, -120, -74, -60, -64, 0, -70, 60, -67, 120, -66, 180, -78, 180, -90, -180, -90, 999, 999,
    /* Britain, Iceland, Japan, Madagascar, Borneo, Sumatra, New Guinea, New Zealand */
    -6, 50, 2, 51, -2, 58, -6, 58, -5, 54, 999, 999,
    -24, 64, -14, 64, -15, 66, -22, 66, 999, 999,
    130, 31, 141, 36, 142, 43, 140, 41, 135, 34, 999, 999,
    44, -25, 50, -15, 49, -12, 44, -17, 999, 999,
    109, 1, 117, 7, 119, 1, 116, -4, 110, -3, 999, 999,
    95, 5, 106, -6, 102, -4, 999, 999,
    131, -1, 141, -3, 150, -10, 142, -9, 138, -8, 999, 999,
    172, -34, 178, -38, 174, -41, 167, -46, 170, -46, 174, -42, 999, 999,
};

static int map_x(int lon, int w) { return (lon + 180) * w / 360; }
static int map_y(int lat, int h) { return (90 - lat) * h / 180; }

static void draw_world(int w, int h)
{
    qrect all = { 0, 0, (int16_t)h, (int16_t)w };
    da_rgb_fore(0x6666, 0x9999, 0xDDDD); /* the sea */
    tb_PaintRect(da_rect(all));
    da_rgb_fore(0x8888, 0xAAAA, 0xE5E5); /* the lines of latitude and longitude */
    for (int lon = -150; lon < 180; lon += 30) {
        tb_MoveTo((int16_t)map_x(lon, w), 0);
        tb_LineTo((int16_t)map_x(lon, w), (int16_t)h);
    }
    for (int lat = -60; lat <= 60; lat += 30) {
        tb_MoveTo(0, (int16_t)map_y(lat, h));
        tb_LineTo((int16_t)w, (int16_t)map_y(lat, h));
    }
    size_t n = sizeof land / sizeof land[0];
    for (size_t i = 0; i < n;) {
        size_t start = i;
        while (i < n && land[i] != 999)
            i += 2;
        bool ice = land[start + 1] <= -64;
        gaddr poly = tb_OpenPoly();
        tb_MoveTo((int16_t)map_x(land[start], w), (int16_t)map_y(land[start + 1], h));
        for (size_t k = start + 2; k < i; k += 2)
            tb_LineTo((int16_t)map_x(land[k], w), (int16_t)map_y(land[k + 1], h));
        tb_LineTo((int16_t)map_x(land[start], w), (int16_t)map_y(land[start + 1], h));
        tb_ClosePoly();
        if (ice)
            da_rgb_fore(0xF0F0, 0xF0F0, 0xF0F0);
        else
            da_rgb_fore(0x6666, 0xAAAA, 0x4444);
        tb_PaintPoly(poly);
        da_rgb_fore(0x3333, 0x5555, 0x2222);
        tb_FramePoly(poly);
        tb_KillPoly(poly);
        i += 2;
    }
    da_rgb_fore(0, 0, 0);
}

/* The picture, drawn once into a world of its own. */
static bool make_picture(void)
{
    if (jg.pict_gw) {
        tb_DisposeGWorld(jg.pict_gw);
        jg.pict_gw = 0;
    }
    gaddr pic = 0;
    int w = 320, h = 160;
    if (jg.clipboard) {
        pic = tb_NewHandle(0, false, false);
        gaddr off = da_long();
        if (tb_GetScrap(pic, (int32_t)fourcc("PICT"), off) <= 10) {
            tb_DisposeHandle(pic);
            pic = 0;
            jg.clipboard = false;
        } else {
            gaddr p = rd32(pic);
            int pw = (int16_t)rd16(p + 8) - (int16_t)rd16(p + 4), ph = (int16_t)rd16(p + 6) - (int16_t)rd16(p + 2);
            if (pw <= 0 || ph <= 0) {
                pw = 320;
                ph = 200;
            }
            /* scaled to fit the board with room to move the pieces */
            int mw = 400, mh = 260;
            w = pw, h = ph;
            if (w > mw || h > mh) {
                if (w * mh > h * mw) {
                    h = h * mw / w;
                    w = mw;
                } else {
                    w = w * mh / h;
                    h = mh;
                }
            }
            if (w < 80)
                w = 80;
            if (h < 60)
                h = 60;
        }
    }
    jg.pw = w, jg.ph = h;
    gaddr gwp = da_long(), cur = da_block(8);
    qrect bounds = { 0, 0, (int16_t)h, (int16_t)w };
    tb_GetGWorld(cur, cur + 4);
    gaddr saved_port = rd32(cur), saved_dev = rd32(cur + 4);
    if (tb_NewGWorld(gwp, 32, da_rect(bounds), 0, 0, 0) != 0) {
        if (pic)
            tb_DisposeHandle(pic);
        return false;
    }
    jg.pict_gw = rd32(gwp);
    tb_SetGWorld(jg.pict_gw, 0);
    tb_LockPixels(tb_GetGWorldPixMap(jg.pict_gw));
    tb_EraseRect(da_rect(bounds));
    if (pic) {
        tb_HLock(pic);
        tb_DrawPicture(pic, da_rect(bounds));
        tb_DisposeHandle(pic);
    } else {
        draw_world(w, h);
    }
    tb_SetGWorld(saved_port, saved_dev);
    return true;
}

/* ---- The pieces ---- */

/* The tabs: for each edge between two cells, +1 sticking into the second
 * (right or below), -1 into the first. */
static int8_t tab_right[MAX_ROWS][MAX_COLS], tab_down[MAX_ROWS][MAX_COLS];

static void add_knob(gaddr rgn, int cx, int cy, int r, bool out)
{
    gaddr k = tb_NewRgn();
    tb_OpenRgn();
    tb_FrameOval(da_rect((qrect){ (int16_t)(cy - r), (int16_t)(cx - r), (int16_t)(cy + r), (int16_t)(cx + r) }));
    tb_CloseRgn(k);
    if (out)
        tb_UnionRgn(rgn, k, rgn);
    else
        tb_DiffRgn(rgn, k, rgn);
    tb_DisposeRgn(k);
}

static gaddr piece_shape(int c, int r)
{
    int w = jg.cw, h = jg.chh, k = (w < h ? w : h) / 5;
    gaddr rgn = tb_NewRgn();
    tb_RectRgn(rgn, da_rect((qrect){ 0, 0, (int16_t)h, (int16_t)w }));
    if (c + 1 < jg.cols)
        add_knob(rgn, w + (tab_right[r][c] > 0 ? k - 1 : -k + 1), h / 2, k, tab_right[r][c] > 0);
    if (c > 0)
        add_knob(rgn, tab_right[r][c - 1] > 0 ? k - 1 : -k + 1, h / 2, k, tab_right[r][c - 1] < 0);
    if (r + 1 < jg.rows)
        add_knob(rgn, w / 2, h + (tab_down[r][c] > 0 ? k - 1 : -k + 1), k, tab_down[r][c] > 0);
    if (r > 0)
        add_knob(rgn, w / 2, tab_down[r - 1][c] > 0 ? k - 1 : -k + 1, k, tab_down[r - 1][c] < 0);
    return rgn;
}

static void free_pieces(void)
{
    for (int i = 0; i < jg.npieces; i++)
        if (jg.pieces[i].rgn)
            tb_DisposeRgn(jg.pieces[i].rgn);
    jg.npieces = 0;
}

static void start(void)
{
    free_pieces();
    if (!make_picture())
        return;
    jg.cols = sizes[jg.size][0];
    jg.rows = sizes[jg.size][1];
    jg.cw = jg.pw / jg.cols;
    jg.chh = jg.ph / jg.rows;
    for (int r = 0; r < jg.rows; r++)
        for (int c = 0; c < jg.cols; c++) {
            tab_right[r][c] = rnd() & 1 ? 1 : -1;
            tab_down[r][c] = rnd() & 1 ? 1 : -1;
        }
    int margin = (jg.cw < jg.chh ? jg.cw : jg.chh) / 5 + 2;
    for (int r = 0; r < jg.rows; r++)
        for (int c = 0; c < jg.cols; c++) {
            piece *p = &jg.pieces[jg.npieces];
            p->col = (int16_t)c, p->row = (int16_t)r;
            p->group = (int16_t)jg.npieces;
            p->rgn = piece_shape(c, r);
            int span_h = WIN_W - jg.cw - 2 * margin, span_v = WIN_H - jg.chh - 2 * margin;
            p->h = (int16_t)(margin + (int)(rnd() % (uint32_t)(span_h > 1 ? span_h : 1)));
            p->v = (int16_t)(margin + (int)(rnd() % (uint32_t)(span_v > 1 ? span_v : 1)));
            jg.npieces++;
        }
    /* shuffled, so the pieces overlap in no order */
    for (int i = jg.npieces - 1; i > 0; i--) {
        int k = (int)(rnd() % (uint32_t)(i + 1));
        piece t = jg.pieces[i];
        jg.pieces[i] = jg.pieces[k];
        jg.pieces[k] = t;
    }
    jg.done = false;
    if (jg.window) {
        tb_SetPort(jg.window);
        tb_InvalRect(da_rect((qrect){ 0, 0, WIN_H, WIN_W }));
    }
}

static void draw_piece(piece *p)
{
    int hx = p->col * jg.cw, hy = p->row * jg.chh;
    int k = 2 * ((jg.cw < jg.chh ? jg.cw : jg.chh) / 5); /* the tabs reach out twice their radius */
    tb_OffsetRgn(p->rgn, p->h, p->v);
    qrect src = { (int16_t)(hy - k), (int16_t)(hx - k), (int16_t)(hy + jg.chh + k), (int16_t)(hx + jg.cw + k) };
    qrect dst = { (int16_t)(p->v - k), (int16_t)(p->h - k), (int16_t)(p->v + jg.chh + k), (int16_t)(p->h + jg.cw + k) };
    da_rgb_fore(0, 0, 0);
    da_rgb_back(0xFFFF, 0xFFFF, 0xFFFF);
    gaddr pm = tb_GetGWorldPixMap(jg.pict_gw);
    tb_CopyBits(rd32(pm), jg.window + GrafPort_portBits_off, da_rect(src), da_rect(dst), 0 /* srcCopy */, p->rgn);
    tb_FrameRgn(p->rgn);
    tb_OffsetRgn(p->rgn, (int16_t)-p->h, (int16_t)-p->v);
}

static void draw_board(void)
{
    /* the table: QuickDraw's grey, black and white dots, as 7.5's */
    qrect all = { 0, 0, WIN_H, WIN_W };
    static const uint8_t gray[8] = { 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55 };
    gaddr pat = da_block(8);
    gput(pat, gray, 8);
    tb_FillRect(da_rect(all), pat);
    for (int i = 0; i < jg.npieces; i++)
        draw_piece(&jg.pieces[i]);
    da_rgb_back(0xFFFF, 0xFFFF, 0xFFFF);
}

static int piece_at(uint32_t where)
{
    for (int i = jg.npieces - 1; i >= 0; i--) {
        piece *p = &jg.pieces[i];
        tb_OffsetRgn(p->rgn, p->h, p->v);
        bool in = tb_PtInRgn(where, p->rgn);
        tb_OffsetRgn(p->rgn, (int16_t)-p->h, (int16_t)-p->v);
        if (in)
            return i;
    }
    return -1;
}

static void move_group(int g, int dh, int dv)
{
    for (int i = 0; i < jg.npieces; i++)
        if (jg.pieces[i].group == g) {
            jg.pieces[i].h = (int16_t)(jg.pieces[i].h + dh);
            jg.pieces[i].v = (int16_t)(jg.pieces[i].v + dv);
        }
}

static int find_piece(int c, int r)
{
    for (int i = 0; i < jg.npieces; i++)
        if (jg.pieces[i].col == c && jg.pieces[i].row == r)
            return i;
    return -1;
}

/* Each piece of the group beside a neighbour where it fits: the group
 * moved the last little way and joined to the neighbour's. */
static bool snap(int g)
{
    static const int dirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    for (int i = 0; i < jg.npieces; i++) {
        piece *p = &jg.pieces[i];
        if (p->group != g)
            continue;
        for (int d = 0; d < 4; d++) {
            int q = find_piece(p->col + dirs[d][0], p->row + dirs[d][1]);
            if (q < 0 || jg.pieces[q].group == g)
                continue;
            piece *n = &jg.pieces[q];
            int eh = p->h + dirs[d][0] * jg.cw, ev = p->v + dirs[d][1] * jg.chh;
            int dh = n->h - eh, dv = n->v - ev;
            if (abs(dh) <= SNAP && abs(dv) <= SNAP) {
                move_group(g, dh, dv);
                int other = n->group;
                for (int k = 0; k < jg.npieces; k++)
                    if (jg.pieces[k].group == other)
                        jg.pieces[k].group = (int16_t)g;
                return true;
            }
        }
    }
    return false;
}

/* The group's pieces to the top of the pile, keeping their order. */
static void raise_group(int g)
{
    piece tmp[MAX_PIECES];
    int n = 0;
    for (int i = 0; i < jg.npieces; i++)
        if (jg.pieces[i].group != g)
            tmp[n++] = jg.pieces[i];
    for (int i = 0; i < jg.npieces; i++)
        if (jg.pieces[i].group == g)
            tmp[n++] = jg.pieces[i];
    memcpy(jg.pieces, tmp, sizeof(piece) * (size_t)n);
}

static void check_done(void)
{
    for (int i = 1; i < jg.npieces; i++)
        if (jg.pieces[i].group != jg.pieces[0].group)
            return;
    if (!jg.done) {
        jg.done = true;
        tb_SysBeep(1);
    }
}

/* The pieces and how many groups they are in, and a drop of the piece at
 * home (col, row) with its group moved by (dh, dv): for the tests. */
int jigsaw_groups(int *pieces)
{
    int groups = 0;
    for (int i = 0; i < jg.npieces; i++) {
        bool seen = false;
        for (int k = 0; k < i; k++)
            seen |= jg.pieces[k].group == jg.pieces[i].group;
        groups += !seen;
    }
    *pieces = jg.npieces;
    return groups;
}

bool jigsaw_drop(int col, int row, int dh, int dv)
{
    int i = find_piece(col, row);
    if (i < 0)
        return false;
    int g = jg.pieces[i].group;
    move_group(g, dh, dv);
    while (snap(g))
        ;
    check_done();
    return jg.done;
}

/* Where the piece at home (col, row) is in the window (its cell's top
 * left) and a cell's size; and the piece on top at a point in the window. */
bool jigsaw_piece_place(int col, int row, int *h, int *v, int *w, int *hh)
{
    int i = find_piece(col, row);
    if (i < 0)
        return false;
    *h = jg.pieces[i].h;
    *v = jg.pieces[i].v;
    *w = jg.cw;
    *hh = jg.chh;
    return true;
}

bool jigsaw_piece_under(int h, int v, int *col, int *row)
{
    int i = piece_at(make_pt((int16_t)v, (int16_t)h));
    if (i < 0)
        return false;
    *col = jg.pieces[i].col;
    *row = jg.pieces[i].row;
    return true;
}

/* Where the piece at home (col, row) would go beside its left or upper
 * neighbour (dir 0 left, 1 up), as the move from where it is. */
bool jigsaw_offset_to_fit(int col, int row, int dir, int *dh, int *dv)
{
    int i = find_piece(col, row), n = find_piece(col - (dir == 0), row - (dir == 1));
    if (i < 0 || n < 0)
        return false;
    *dh = jg.pieces[n].h + (dir == 0) * jg.cw - jg.pieces[i].h;
    *dv = jg.pieces[n].v + (dir == 1) * jg.chh - jg.pieces[i].v;
    return true;
}

static void click(gaddr evt)
{
    uint32_t where = da_local_where(evt);
    int i = piece_at(where);
    if (i < 0)
        return;
    int g = jg.pieces[i].group;
    gaddr all = tb_NewRgn();
    for (int k = 0; k < jg.npieces; k++) {
        piece *p = &jg.pieces[k];
        if (p->group != g)
            continue;
        tb_OffsetRgn(p->rgn, p->h, p->v);
        tb_UnionRgn(all, p->rgn, all);
        tb_OffsetRgn(p->rgn, (int16_t)-p->h, (int16_t)-p->v);
    }
    qrect board = { 0, 0, WIN_H, WIN_W };
    uint32_t moved = (uint32_t)tb_DragGrayRgn(all, where, da_rect(board), da_rect(board), 0, 0);
    tb_DisposeRgn(all);
    raise_group(g);
    if (moved != 0x80008000u && moved) {
        move_group(g, (int16_t)(moved & 0xFFFF), (int16_t)(moved >> 16));
        while (snap(g))
            ;
        check_done();
    }
    tb_InvalRect(da_rect(board));
}

static void jg_event(gaddr evt)
{
    switch ((int16_t)rd16(evt + EventRecord_what_off)) {
    case da_mouseDown: click(evt); break;
    case da_updateEvt:
        tb_BeginUpdate(jg.window);
        draw_board();
        tb_EndUpdate(jg.window);
        break;
    case da_activateEvt: {
        gaddr m = da_menu();
        if (m) {
            gaddr h = tb_NewHandle(0, false, false);
            gaddr off = da_long();
            if (tb_GetScrap(h, (int32_t)fourcc("PICT"), off) > 10)
                tb_EnableItem(m, ITEM_CLIP);
            else
                tb_DisableItem(m, ITEM_CLIP);
            tb_DisposeHandle(h);
        }
        break;
    }
    default: break;
    }
}

static void check_menu(void)
{
    gaddr m = da_menu();
    if (!m)
        return;
    for (int s = 0; s < 3; s++)
        tb_CheckItem(m, (int16_t)(ITEM_LARGE + s), jg.size == s);
    tb_CheckItem(m, ITEM_MAP, !jg.clipboard);
    tb_CheckItem(m, ITEM_CLIP, jg.clipboard);
}

static void jg_menu(int item)
{
    switch (item) {
    case ITEM_START: break;
    case ITEM_LARGE:
    case ITEM_MEDIUM:
    case ITEM_SMALL: jg.size = item - ITEM_LARGE; break;
    case ITEM_MAP: jg.clipboard = false; break;
    case ITEM_CLIP: jg.clipboard = true; break;
    default: return;
    }
    start();
    check_menu();
}

static void jg_edit(int cmd)
{
    if (cmd == da_accPaste) {
        jg.clipboard = true;
        start();
        check_menu();
    }
}

static bool jg_open(void)
{
    memset(&jg, 0, sizeof jg);
    jg.size = 1;
    jg.seed = rd32(LM_Ticks) | 1;
    /* in the middle of the screen, as 7.5's */
    gaddr wmgr = rd32(LM_WMgrPort);
    qrect scr = wmgr ? qrect_get(wmgr + GrafPort_portRect_off) : (qrect){ 0, 0, 768, 1024 };
    int top = scr.top + (scr.bottom - scr.top - WIN_H) / 2, left = scr.left + (scr.right - scr.left - WIN_W) / 2;
    qrect b = { (int16_t)top, (int16_t)left, (int16_t)(top + WIN_H), (int16_t)(left + WIN_W) };
    jg.window = da_new_window(b, "Jigsaw Puzzle", 4 /* noGrowDocProc */, true, true);
    if (!jg.window)
        return false;
    gaddr m = tb_NewMenu(MENU_ID, da_pstr("Jigsaw"));
    if (m) {
        tb_AppendMenu(m, da_pstr("Start Over;(-;Large Pieces;Medium Pieces;Small Pieces;(-;World Map;Clipboard Picture"));
        da_set_menu(m);
    }
    start();
    check_menu();
    tb_ShowWindow(jg.window);
    tb_SelectWindow(jg.window);
    return true;
}

static void jg_close(void)
{
    free_pieces();
    if (jg.pict_gw)
        tb_DisposeGWorld(jg.pict_gw);
    da_dispose_window(jg.window);
    memset(&jg, 0, sizeof jg);
}

const da_class da_jigsaw = {
    .name = "Jigsaw Puzzle",
    .creator = 0x62624A50u, /* 'bbJP' */
    .emask = (1 << da_mouseDown) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = -1,
    .menu_id = MENU_ID,
    .icon = icon,
    .open = jg_open,
    .close = jg_close,
    .event = jg_event,
    .edit = jg_edit,
    .menu = jg_menu,
};
