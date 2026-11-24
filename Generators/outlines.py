#!/usr/bin/env python3
"""TrueType outlines traced from Blue Box's own bitmap strikes.

Generators/fonts.py calls build_sfnt() with every strike of a family; it
returns a complete 'sfnt' (head, hhea, maxp, loca, glyf, cmap, hmtx, hdmx,
name, post, OS/2) for the family's FOND to list at size 0, as a Mac OS 8.6
System's families had beside their bitmaps.

How a glyph is traced (from the family's largest strike that has it):

 1. Contours: the pixel edges between black and white, joined into closed
    paths with the ink on the right (outer contours clockwise, holes
    anticlockwise, as TrueType has them). Where two black pixels touch only
    at a corner the path turns to join them, so diagonal strokes stay one
    piece. A path is kept as its corners, where the direction changes.
 2. A polygon: the fewest straight edges over the corners, each edge
    either one run of pixels or the steps of a straight line (one
    direction's runs all a pixel, the other's of two lengths a pixel
    apart, at least two steps, the corners within a one-pixel band), over
    every starting corner; ties go to the one whose corners sit most
    evenly about its edges (as potrace's optimal polygon does). Each edge
    is the line fitted through its corners, and each vertex is where its
    edges' lines meet, within half a pixel of its corner.
 3. Curves: a vertex where the outline turns by less than 75 degrees, or
    a step of a staircase (short edges to turns the other way), becomes a
    quadratic control point, with on-curve points at the middle of the
    edges beside it, so staircases become curves and diagonals. The
    control points are smoothed (Taubin's two-step smoothing, which keeps
    a shape's size) within three quarters of a pixel of their corners.
    A sharper turn (a stem's corner, a serif, the point of a V) stays a
    corner, on its pixel's corner where both edges are pixel edges; the
    end of a thin slanted stroke is cut square across it.

The largest strike is traced because it holds the most detail: Classic
Serif and Classic Sans from their 24-point strikes, Classic System, Mono
and Heavy from their 12-point ones (all they have).

Advances are whole pixels at every strike's size: hmtx holds a width that
rounds to each strike's where one does, and hdmx holds the strikes' own
widths at their sizes for the glyphs where none does.
"""

import math
import struct

UPM = 2048
CORNER_TURN = 75.0      # degrees: a sharper turn stays a corner
STEP_LEN = 1.5         # pixels: an edge this short between opposite turns is a stair step
SMOOTH_PASSES = 3
REACH = 0.75           # pixels: how far smoothing may move a control point
CAP = 0.5              # pixels: a thin stroke's end is cut this far in from its corner
BAND = 1.0             # pixels: a sloping edge's corners lie within this band

# ---------------------------------------------------------------------------
# Tracing

E, S, W, N = 0, 1, 2, 3


def trace(rows, ox, oy):
    """Closed paths around a glyph's ink: lists of corner points (x, y),
    y down from the baseline, in pixels. rows[r][c] is the pixel at
    x = ox + c, y = oy + r."""
    black = set()
    for r, line in enumerate(rows):
        for c, ch in enumerate(line):
            if ch == "#":
                black.add((ox + c, oy + r))
    out = {}  # start vertex -> [(end vertex, direction)]

    def edge(a, b, d):
        out.setdefault(a, []).append((b, d))

    for (x, y) in black:
        if (x, y - 1) not in black:
            edge((x, y), (x + 1, y), E)
        if (x + 1, y) not in black:
            edge((x + 1, y), (x + 1, y + 1), S)
        if (x, y + 1) not in black:
            edge((x + 1, y + 1), (x, y + 1), W)
        if (x - 1, y) not in black:
            edge((x, y + 1), (x, y), N)
    used = set()
    paths = []
    for start in sorted(out):
        for first in list(out[start]):
            if (start, first) in used:
                continue
            pts, dirs = [], []
            v, e = start, first
            while (v, e) not in used:
                used.add((v, e))
                pts.append(v)
                dirs.append(e[1])
                nv, d = e
                choices = [c for c in out[nv] if (nv, c) not in used]
                if not choices:
                    break
                # Two ways on: turn left, onto the pixel touching at the corner.
                left = (d + 3) % 4
                e = next((c for c in choices if c[1] == left), choices[0])
                v = nv
            # Keep the corners: where the direction changes.
            n = len(pts)
            corners = [pts[i] for i in range(n) if dirs[i] != dirs[i - 1]]
            if len(corners) >= 3:
                paths.append(corners)
    return paths


# ---------------------------------------------------------------------------
# The polygon

def _direction(a, b):
    dx, dy = b[0] - a[0], b[1] - a[1]
    return (E if dx > 0 else W) if dx else (S if dy > 0 else N)


def _digital_line(runs):
    """Whether alternating runs (the first in direction d0) are the steps
    of a straight line: one direction's runs all one pixel, the other's
    of two lengths a pixel apart, the end ones no longer than those. A
    long run with a step at its end is not one, nor is a single step:
    those are corners (a stem meeting a bar), not slopes."""
    a, b = runs[0::2], runs[1::2]
    if len(runs) >= 3 and all(r == 1 for r in runs):
        return True  # forty-five degrees
    for minor, major in ((a, b), (b, a)):
        if any(r != 1 for r in minor) or len(minor) < 2:
            continue
        inner = major[1:-1] if len(major) > 2 else []
        if inner:
            lo, hi = min(inner), max(inner)
            if hi - lo <= 1 and max(major[0], major[-1]) <= hi + (1 if hi == lo else 0):
                return True
        elif len(major) == 2 and abs(major[0] - major[1]) <= 1:
            return True
    return False


def polygon(P):
    """The polygon's vertices as indices into the corners P."""
    n = len(P)
    if n <= 4:
        return list(range(n))
    dirs = [_direction(P[i], P[(i + 1) % n]) for i in range(n)]
    runs = [abs(P[(i + 1) % n][0] - P[i][0]) + abs(P[(i + 1) % n][1] - P[i][1]) for i in range(n)]
    # ok[i]: {length: penalty} for each straight edge from corner i
    ok = []
    for i in range(n):
        lens = {1: 0.0}
        seen = {dirs[i]}
        for L in range(2, n - 1):
            seen.add(dirs[(i + L - 1) % n])
            if len(seen) > 2 or (len(seen) == 2 and (min(seen) - max(seen)) % 2 == 0):
                break
            if not _digital_line([runs[(i + k) % n] for k in range(L)]):
                continue
            a, b = P[i], P[(i + L) % n]
            dx, dy = b[0] - a[0], b[1] - a[1]
            ln = math.hypot(dx, dy)
            ds = [((P[(i + k) % n][0] - a[0]) * dy - (P[(i + k) % n][1] - a[1]) * dx) / ln for k in range(L + 1)]
            if max(ds) - min(ds) > BAND + 1e-9:
                continue
            m = sum(ds) / len(ds)
            lens[L] = sum((d - m) ** 2 for d in ds)
        ok.append(lens)
    best = None
    starts = range(n) if n <= 48 else sorted(set(range(0, n, max(1, n // 24))))
    for s in starts:
        INF = (1 << 30, 0.0)
        dp = [INF] * (n + 1)
        prev = [0] * (n + 1)
        dp[0] = (0, 0.0)
        for t in range(n):
            if dp[t] == INF:
                continue
            for L, pen in ok[(s + t) % n].items():
                u = t + L
                if u > n:
                    continue
                cand = (dp[t][0] + 1, dp[t][1] + pen)
                if cand < dp[u]:
                    dp[u] = cand
                    prev[u] = t
        if dp[n] == INF:
            continue
        if best is None or dp[n] < best[0]:
            verts = []
            t = n
            while t > 0:
                t = prev[t]
                verts.append((s + t) % n)
            best = (dp[n], verts[::-1])
    return best[1] if best else list(range(n))


def _fit(points):
    """A line through points: (centre, unit direction)."""
    m = len(points)
    cx = sum(p[0] for p in points) / m
    cy = sum(p[1] for p in points) / m
    sxx = sum((p[0] - cx) ** 2 for p in points)
    syy = sum((p[1] - cy) ** 2 for p in points)
    sxy = sum((p[0] - cx) * (p[1] - cy) for p in points)
    ang = 0.5 * math.atan2(2 * sxy, sxx - syy)
    return (cx, cy), (math.cos(ang), math.sin(ang))


def _meet(l1, l2, near):
    (c1, d1), (c2, d2) = l1, l2
    den = d1[0] * d2[1] - d1[1] * d2[0]
    if abs(den) > 1e-6:
        t = ((c2[0] - c1[0]) * d2[1] - (c2[1] - c1[1]) * d2[0]) / den
        x, y = c1[0] + t * d1[0], c1[1] + t * d1[1]
    else:  # parallel: between the two lines, nearest the corner
        def proj(c, d):
            t = (near[0] - c[0]) * d[0] + (near[1] - c[1]) * d[1]
            return c[0] + t * d[0], c[1] + t * d[1]
        a, b = proj(c1, d1), proj(c2, d2)
        x, y = (a[0] + b[0]) / 2, (a[1] + b[1]) / 2
    x = min(max(x, near[0] - 0.5), near[0] + 0.5)
    y = min(max(y, near[1] - 0.5), near[1] + 0.5)
    return x, y


def smooth(P):
    """The corners P of one path as TrueType points: [(x, y, on_curve)] in
    pixels, y down."""
    idx = polygon(P)
    n, m = len(P), len(idx)
    lines = []
    for k in range(m):
        a, b = idx[k], idx[(k + 1) % m]
        span = (b - a) % n or n
        lines.append(_fit([P[(a + j) % n] for j in range(span + 1)]))
    V = [_meet(lines[k - 1], lines[k], P[idx[k]]) for k in range(m)]
    turn, sign, length = [], [], []
    for k in range(m):
        a, v, b = V[k - 1], V[k], V[(k + 1) % m]
        d1 = (v[0] - a[0], v[1] - a[1])
        d2 = (b[0] - v[0], b[1] - v[1])
        l1, l2 = math.hypot(*d1), math.hypot(*d2)
        length.append(l2)  # the edge after vertex k
        if l1 < 1e-9 or l2 < 1e-9:
            turn.append(180.0)
            sign.append(0)
            continue
        cosang = (d1[0] * d2[0] + d1[1] * d2[1]) / (l1 * l2)
        turn.append(math.degrees(math.acos(max(-1.0, min(1.0, cosang)))))
        cross = d1[0] * d2[1] - d1[1] * d2[0]
        sign.append((cross > 0) - (cross < 0))
    corner = []
    for k in range(m):
        if turn[k] < CORNER_TURN:
            corner.append(False)
            continue
        # A step of a staircase (short edges to turns the other way) is a
        # curve drawn in pixels; a bump or a stem's end turns the same way.
        short = [(length[k - 1] <= STEP_LEN, sign[k - 1]), (length[k] <= STEP_LEN, sign[(k + 1) % m])]
        step = any(sh for sh, _ in short) and all(sg == -sign[k] for sh, sg in short if sh)
        corner.append(not step or turn[k] >= 135.0)
    # A corner between two pixel edges stays on its pixel's corner, others
    # where their edges' lines meet; the curves' control points are
    # smoothed (Taubin's two steps, which keep a shape's size) within reach
    # of theirs, so a curve drawn in uneven steps comes out even.
    home = [P[i] for i in idx]
    single = [(idx[(k + 1) % m] - idx[k]) % n == 1 for k in range(m)]  # edge k is one run
    V = [home[k] if corner[k] and single[k - 1] and single[k] else V[k] for k in range(m)]
    for _ in range(SMOOTH_PASSES):
        for f in (0.5, -0.53):
            W = list(V)
            for k in range(m):
                if corner[k]:
                    continue
                a, b = V[k - 1], V[(k + 1) % m]
                x = V[k][0] + f * ((a[0] + b[0]) / 2 - V[k][0])
                y = V[k][1] + f * ((a[1] + b[1]) / 2 - V[k][1])
                hx, hy = home[k]
                W[k] = (min(max(x, hx - REACH), hx + REACH), min(max(y, hy - REACH), hy + REACH))
            V = W
    # The end of a thin slanted stroke (a spike, where the outline turns
    # back on itself) is cut square across the stroke, half a pixel in from
    # its last pixel's corner, so the stroke keeps its width to the end.
    ends = []
    for k in range(m):
        ends.append([V[k]])
        if not corner[k] or turn[k] < 150.0 or (single[k - 1] and single[k]):
            continue
        hx, hy = home[k]
        a1 = (V[k - 1][0] - hx, V[k - 1][1] - hy)
        a2 = (V[(k + 1) % m][0] - hx, V[(k + 1) % m][1] - hy)
        l1, l2 = math.hypot(*a1), math.hypot(*a2)
        ax, ay = a1[0] / l1 + a2[0] / l2, a1[1] / l1 + a2[1] / l2
        la = math.hypot(ax, ay)
        if la < 1e-6:
            continue
        ax, ay = ax / la, ay / la
        cut = []
        for (c, d) in (lines[k - 1], lines[k]):
            dd = d[0] * ax + d[1] * ay
            if abs(dd) < 0.2:
                break
            t = (CAP - ((c[0] - hx) * ax + (c[1] - hy) * ay)) / dd
            cut.append((c[0] + t * d[0], c[1] + t * d[1]))
        if len(cut) == 2 and math.hypot(cut[0][0] - cut[1][0], cut[0][1] - cut[1][1]) > 0.1:
            ends[k] = cut
    pts = []
    for k in range(m):
        nxt = ends[(k + 1) % m][0]
        for v in ends[k]:
            pts.append((v[0], v[1], corner[k]))
        v = ends[k][-1]
        if not (corner[k] and corner[(k + 1) % m]):
            pts.append(((v[0] + nxt[0]) / 2, (v[1] + nxt[1]) / 2, True))
    # Start on an on-curve point.
    first = next(i for i, p in enumerate(pts) if p[2])
    return pts[first:] + pts[:first]


def outline(glyph, scale):
    """A glyph (advance, left, top, rows) as contours of TrueType points
    in font units (y up)."""
    adv, ox, oy, rows = glyph
    contours = []
    for path in trace(rows, ox, oy):
        pts = smooth(path)
        out = []
        for x, y, on in pts:
            p = (int(round(x * scale)), int(round(-y * scale)), on)
            if out and out[-1][:2] == p[:2]:
                continue
            out.append(p)
        # An on-curve point midway between two off-curve ones is implied.
        keep = []
        L = len(out)
        for i, p in enumerate(out):
            a, b = out[i - 1], out[(i + 1) % L]
            if p[2] and not a[2] and not b[2] and i != 0 and \
                    abs(a[0] + b[0] - 2 * p[0]) <= 1 and abs(a[1] + b[1] - 2 * p[1]) <= 1:
                continue
            keep.append(p)
        if len(keep) >= 3:
            contours.append(keep)
    return contours


# ---------------------------------------------------------------------------
# Tables

def _glyf_entry(contours):
    if not contours:
        return b"", (0, 0, 0, 0)
    xs = [p[0] for c in contours for p in c]
    ys = [p[1] for c in contours for p in c]
    box = (min(xs), min(ys), max(xs), max(ys))
    ends, flags, xb, yb = [], [], bytearray(), bytearray()
    lx = ly = 0
    count = 0
    for c in contours:
        for x, y, on in c:
            f = 1 if on else 0
            dx, dy = x - lx, y - ly
            if dx == 0:
                f |= 0x10
            elif -255 <= dx <= 255:
                f |= 0x02 | (0x10 if dx > 0 else 0)
                xb.append(abs(dx))
            else:
                xb += struct.pack(">h", dx)
            if dy == 0:
                f |= 0x20
            elif -255 <= dy <= 255:
                f |= 0x04 | (0x20 if dy > 0 else 0)
                yb.append(abs(dy))
            else:
                yb += struct.pack(">h", dy)
            flags.append(f)
            lx, ly = x, y
            count += 1
        ends.append(count - 1)
    # Repeated flags.
    fb = bytearray()
    i = 0
    while i < len(flags):
        j = i
        while j + 1 < len(flags) and flags[j + 1] == flags[i] and j - i < 255:
            j += 1
        if j > i:
            fb += bytes([flags[i] | 0x08, j - i])
        else:
            fb.append(flags[i])
        i = j + 1
    data = struct.pack(">hhhhh", len(contours), *box)
    data += b"".join(struct.pack(">H", e) for e in ends)
    data += struct.pack(">H", 0)  # no instructions
    data += bytes(fb) + bytes(xb) + bytes(yb)
    if len(data) % 2:
        data += b"\0"
    return data, box


def _checksum(data):
    data = data + b"\0" * ((4 - len(data) % 4) % 4)
    return sum(struct.unpack(">%dI" % (len(data) // 4), data)) & 0xFFFFFFFF


def _cmap_format4(mapping):
    """mapping {unicode: glyph} (BMP) as a format 4 subtable."""
    codes = sorted(mapping)
    segs = []
    for c in codes:
        if segs and c == segs[-1][1] + 1 and mapping[c] - c == mapping[segs[-1][0]] - segs[-1][0]:
            segs[-1][1] = c
        else:
            segs.append([c, c])
    segs.append([0xFFFF, 0xFFFF])
    n = len(segs)
    ends = b"".join(struct.pack(">H", e) for _, e in segs)
    starts = b"".join(struct.pack(">H", s) for s, _ in segs)
    deltas = b"".join(struct.pack(">H", ((mapping.get(s, 0) - s) if s != 0xFFFF else 1) & 0xFFFF) for s, _ in segs)
    ranges = b"\0\0" * n
    p = 1 << (n.bit_length() - 1)
    body = struct.pack(">HHHH", 2 * n, 2 * p, p.bit_length() - 1, 2 * n - 2 * p) + ends + b"\0\0" + starts + deltas + ranges
    return struct.pack(">HHH", 4, 6 + len(body), 0) + body


MAC_NAMES = (
    ".notdef .null nonmarkingreturn space exclam quotedbl numbersign dollar percent ampersand quotesingle "
    "parenleft parenright asterisk plus comma hyphen period slash zero one two three four five six seven "
    "eight nine colon semicolon less equal greater question at A B C D E F G H I J K L M N O P Q R S T U V "
    "W X Y Z bracketleft backslash bracketright asciicircum underscore grave a b c d e f g h i j k l m n o p "
    "q r s t u v w x y z braceleft bar braceright asciitilde Adieresis Aring Ccedilla Eacute Ntilde "
    "Odieresis Udieresis aacute agrave acircumflex adieresis atilde aring ccedilla eacute egrave "
    "ecircumflex edieresis iacute igrave icircumflex idieresis ntilde oacute ograve ocircumflex odieresis "
    "otilde uacute ugrave ucircumflex udieresis dagger degree cent sterling section bullet paragraph "
    "germandbls registered copyright trademark acute dieresis notequal AE Oslash infinity plusminus "
    "lessequal greaterequal yen mu partialdiff summation product pi integral ordfeminine ordmasculine "
    "Omega ae oslash questiondown exclamdown logicalnot radical florin approxequal Delta guillemotleft "
    "guillemotright ellipsis nonbreakingspace Agrave Atilde Otilde OE oe endash emdash quotedblleft "
    "quotedblright quoteleft quoteright divide lozenge ydieresis Ydieresis fraction currency "
    "guilsinglleft guilsinglright fi fl daggerdbl periodcentered quotesinglbase quotedblbase "
    "perthousand Acircumflex Ecircumflex Aacute Edieresis Egrave Iacute Icircumflex Idieresis Igrave "
    "Oacute Ocircumflex apple Ograve Uacute Ucircumflex Ugrave dotlessi circumflex tilde macron breve "
    "dotaccent ring cedilla hungarumlaut ogonek caron Lslash lslash Scaron scaron Zcaron zcaron "
    "brokenbar Eth eth Yacute yacute Thorn thorn minus multiply onesuperior twosuperior threesuperior "
    "onehalf onequarter threequarters franc Gbreve gbreve Idotaccent Scedilla scedilla Cacute cacute "
    "Ccaron ccaron dcroat").split()
assert len(MAC_NAMES) == 258

# The low codes the menu fonts draw: command key, check mark, diamond, and
# the first menu's mark (ours, not a logo: no Unicode).
LOW_UNICODE = {0x11: 0x2318, 0x12: 0x2713, 0x13: 0x25C6}


def unicode_of(code):
    if code >= 0x80:
        if code == 0xDB:
            return 0x20AC     # Mac OS 8.5 put the euro here
        if code == 0xF0:
            return None       # the Apple logo: none of ours
        return ord(bytes([code]).decode("mac_roman"))
    if code >= 0x20:
        return code
    return {0x00: 0x0000, 0x09: 0x0009, 0x0D: 0x000D}.get(code, LOW_UNICODE.get(code))


def glyph_name(code):
    """The standard Macintosh name for a MacRoman code, else uniXXXX."""
    if 0x20 <= code <= 0x7E:
        return MAC_NAMES[code - 29]
    if code >= 0x80:
        if code == 0xDB:
            return "Euro"
        if code == 0xCA:
            return "nonbreakingspace"
        return MAC_NAMES[code - 0x80 + 98] if code != 0xF0 else "apple"
    u = unicode_of(code)
    return "uni%04X" % u if u is not None else "glyph%02X" % code


def _name_table(names):
    recs, strings = [], bytearray()
    for (plat, enc, lang) in ((1, 0, 0), (3, 1, 0x409)):
        for nid in sorted(names):
            s = names[nid]
            data = s.encode("mac_roman") if plat == 1 else s.encode("utf-16-be")
            recs.append(struct.pack(">HHHHHH", plat, enc, lang, nid, len(data), len(strings)))
            strings += data
    hdr = struct.pack(">HHH", 0, len(recs), 6 + 12 * len(recs))
    return hdr + b"".join(recs) + bytes(strings)


def _post_table(names, mono, ul_pos, ul_thick):
    idx, extra = [], []
    for n in names:
        if n in MAC_NAMES:
            idx.append(MAC_NAMES.index(n))
        else:
            if n not in extra:
                extra.append(n)
            idx.append(258 + extra.index(n))
    data = struct.pack(">IihhIIIII", 0x00020000, 0, ul_pos, ul_thick, 1 if mono else 0, 0, 0, 0, 0)
    data += struct.pack(">H", len(names)) + b"".join(struct.pack(">H", i) for i in idx)
    for n in extra:
        data += bytes([len(n)]) + n.encode("ascii")
    return data


def build_sfnt(family_name, ps_name, strikes, copyright, mono=False, weight=400):
    """strikes: [(size, ascent, descent, leading, {code: (adv, left, top, rows)}, missing)]
    in increasing size. Returns the sfnt's bytes and a summary for the FOND
    (ascent, descent, leading, widMax as fractions of the em, and the bounding box)."""
    big = max(strikes, key=lambda s: s[0])
    size, asc, desc, lead, _, missing = big
    scale = UPM / size
    codes = sorted(set(c for s in strikes for c in s[4]))
    # Each code's glyph from the largest strike that has it.
    source = {}
    for c in codes:
        for s in sorted(strikes, key=lambda s: -s[0]):
            if c in s[4]:
                source[c] = (s[0], s[4][c])
                break
    # Glyph order: .notdef, .null, nonmarkingreturn, space, then by code.
    order = [None, 0x00, 0x0D, 0x20] + [c for c in codes if c not in (0x00, 0x0D, 0x20, 0x09)]
    gid = {c: i for i, c in enumerate(order) if c is not None}
    gid[0x09] = gid[0x20]  # tab: drawn as a space
    glyf, loca, metrics, boxes = bytearray(), [], [], []
    max_pts = max_cont = 0
    for c in order:
        if c is None:
            sz, g = size, missing
        else:
            sz, g = source[c]
        s = UPM / sz
        contours = outline(g, s) if g[3] else []
        data, box = _glyf_entry(contours)
        loca.append(len(glyf))
        glyf += data
        boxes.append(box if contours else None)
        max_pts = max(max_pts, sum(len(k) for k in contours))
        max_cont = max(max_cont, len(contours))
        # The advance: one that rounds to every strike's width, if any does.
        lo, hi = -1e9, 1e9
        for ssz, _, _, _, gl, miss in strikes:
            gg = miss if c is None else gl.get(c)
            if gg is None:
                continue
            w = gg[0]
            lo = max(lo, (w - 0.5) * UPM / ssz)
            hi = min(hi, (w + 0.5) * UPM / ssz)
        aw = g[0] * s
        if lo <= hi:
            aw = min(max(aw, math.ceil(lo + 1e-6)), math.floor(hi - 1e-6))
            if not lo < aw < hi:
                aw = g[0] * s
        metrics.append((int(round(aw)), box[0] if contours else 0))
    loca.append(len(glyf))
    ng = len(order)
    inked = [b for b in boxes if b]
    xmin = min(b[0] for b in inked)
    ymin = min(b[1] for b in inked)
    xmax = max(b[2] for b in inked)
    ymax = max(b[3] for b in inked)
    advmax = max(m[0] for m in metrics)
    min_rsb = min(m[0] - b[2] for m, b in zip(metrics, boxes) if b)
    max_extent = max(m[1] + (b[2] - b[0]) for m, b in zip(metrics, boxes) if b)
    min_lsb = min(m[1] for m, b in zip(metrics, boxes) if b)
    ascender = int(round(asc * scale))
    descender = -int(round(desc * scale))
    linegap = int(round(lead * scale))

    t = {}
    t["head"] = struct.pack(">IIIIHHqqhhhhHHhhh", 0x00010000, 0x00010000, 0, 0x5F0F3CF5,
                            0x000B,           # baseline and left side bearing at 0, integer ppem
                            UPM, 0x00000000B4C6A280, 0x00000000B4C6A280,  # 1996-01-01
                            xmin, ymin, xmax, ymax,
                            1 if weight >= 700 else 0,
                            9, 2, 1, 0)
    t["hhea"] = struct.pack(">IhhhHhhhhhhhhhhhH", 0x00010000, ascender, descender, linegap, advmax,
                            min_lsb, min_rsb, max_extent, 1, 0, 0, 0, 0, 0, 0, 0, ng)
    t["maxp"] = struct.pack(">IHHHHHHHHHHHHHH", 0x00010000, ng, max_pts, max_cont, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0)
    t["hmtx"] = b"".join(struct.pack(">Hh", aw, lsb) for aw, lsb in metrics)
    t["loca"] = b"".join(struct.pack(">I", o) for o in loca)
    t["glyf"] = bytes(glyf)
    # hdmx: the strikes' own widths at their sizes.
    recs = []
    rec_size = (2 + ng + 3) & ~3
    for ssz, _, _, _, gl, miss in strikes:
        widths = []
        for i, c in enumerate(order):
            gg = miss if c is None else gl.get(c)
            widths.append(gg[0] if gg is not None else int(round(metrics[i][0] * ssz / UPM)))
        rec = bytes([ssz, max(widths)]) + bytes(min(w, 255) for w in widths)
        recs.append(rec + b"\0" * (rec_size - len(rec)))
    t["hdmx"] = struct.pack(">HHI", 0, len(recs), rec_size) + b"".join(recs)
    # cmap: Macintosh Roman (format 0), and Unicode (format 4) for 0/3 and 3/1.
    mac = bytearray(256)
    uni = {}
    for c in codes:
        g = gid.get(c, 0)
        if c < 256:
            mac[c] = g
        u = unicode_of(c)
        if u is not None:
            uni.setdefault(u, g)
    mac[0x09] = gid[0x09]
    uni[0x09] = gid[0x09]
    if 0xCA not in codes and 0x20 in gid:  # a no-break space even if the strike lacks one
        mac[0xCA] = gid[0x20]
        uni.setdefault(0xA0, gid[0x20])
    f0 = struct.pack(">HHH", 0, 262, 0) + bytes(mac)
    f4 = _cmap_format4(uni)
    t["cmap"] = struct.pack(">HH", 0, 3) + struct.pack(">HHI", 0, 3, 28) + struct.pack(">HHI", 1, 0, 28 + len(f4)) + \
        struct.pack(">HHI", 3, 1, 28) + f4 + f0
    # The entries must be sorted by platform then encoding: 0/3, 1/0, 3/1 (above).
    names = {
        0: copyright,
        1: family_name,
        2: "Regular",
        3: "Blue Box: %s" % family_name,
        4: family_name,
        5: "Version 1.0",
        6: ps_name,
        10: "Outlines traced by Blue Box from its %s bitmap strikes." % family_name,
    }
    t["name"] = _name_table(names)
    t["post"] = _post_table([".notdef" if c is None else glyph_name(c) for c in order], mono,
                            -int(round(UPM * 0.1)), int(round(UPM / size)))
    xh = source.get(ord("x"))
    cap = source.get(ord("H"))
    sx = int(round(-xh[1][2] * UPM / xh[0])) if xh else 0
    sc = int(round(-cap[1][2] * UPM / cap[0])) if cap else 0
    widths = [m[0] for m, c in zip(metrics, order) if c is not None and 0x20 <= c <= 0x7E]
    avg = int(round(sum(widths) / len(widths)))
    t["OS/2"] = _os2(avg, weight, mono, size, sx, sc, uni, ascender, descender, linegap, ymax, ymin)
    sfnt = _assemble(t)
    summary = dict(ascent=asc / size, descent=desc / size, leading=lead / size,
                   widmax=advmax / UPM, box=(xmin / UPM, ymin / UPM, xmax / UPM, ymax / UPM))
    return sfnt, summary


def _os2(avg, weight, mono, size, sx, sc, uni, ascender, descender, linegap, ymax, ymin):
    r1 = 0x00000003  # Basic Latin, Latin-1
    if any(0x0100 <= u < 0x0180 for u in uni):
        r1 |= 1 << 2
    if any(0x0370 <= u < 0x0400 for u in uni):
        r1 |= 1 << 7
    if any(0x2000 <= u < 0x2070 for u in uni):
        r1 |= 1 << 31
    r2 = 0
    if any(0x2200 <= u < 0x2300 for u in uni):
        r2 |= 1 << (38 - 32)
    if any(0x2300 <= u < 0x2400 for u in uni):
        r2 |= 1 << (39 - 32)
    if any(0x25A0 <= u < 0x2600 for u in uni):
        r2 |= 1 << (45 - 32)
    if any(0x2700 <= u < 0x27C0 for u in uni):
        r2 |= 1 << (47 - 32)
    if any(0xFB00 <= u < 0xFB50 for u in uni):
        r2 |= 1 << (62 - 32)
    panose = bytes([2, 11, 8 if weight >= 700 else 5, 9 if mono else 3, 0, 0, 0, 0, 0, 0])
    first = min(u for u in uni if u >= 0x20)
    last = max(u for u in uni if u < 0xFFFF)
    data = struct.pack(">HhHHH", 3, avg, weight, 5, 0)
    data += struct.pack(">hhhhhhhhhhh",
                        UPM * 13 // 20, UPM * 12 // 20, 0, UPM * 3 // 20,
                        UPM * 13 // 20, UPM * 12 // 20, 0, UPM * 9 // 20,
                        int(round(UPM / size)), sx // 2 if sx else UPM // 4, 0)
    data += panose
    data += struct.pack(">IIII", r1, r2, 0, 0)
    data += b"BBOX"
    data += struct.pack(">HHH", 0x0040, first, last)
    data += struct.pack(">hhhHH", ascender, descender, linegap, max(ymax, ascender), max(-ymin, -descender))
    data += struct.pack(">II", (1 << 0) | (1 << 29), 0)
    data += struct.pack(">hhHHH", sx, sc, 0, 0x20, 1)
    assert len(data) == 96
    return data


def _assemble(t):
    tags = sorted(t, key=lambda s: s.encode("ascii"))
    n = len(tags)
    p = 1 << (n.bit_length() - 1)
    head = struct.pack(">IHHHH", 0x00010000, n, 16 * p, p.bit_length() - 1, 16 * n - 16 * p)
    offset = 12 + 16 * n
    dirs, body = b"", b""
    for tag in tags:
        data = t[tag]
        if tag == "head":
            data = data[:8] + b"\0\0\0\0" + data[12:]
        dirs += struct.pack(">4sIII", tag.encode("ascii"), _checksum(data), offset + len(body), len(data))
        body += data + b"\0" * ((4 - len(data) % 4) % 4)
    font = bytearray(head + dirs + body)
    adjust = (0xB1B0AFBA - _checksum(bytes(font))) & 0xFFFFFFFF
    for i, tag in enumerate(tags):
        if tag == "head":
            at = struct.unpack(">I", font[12 + 16 * i + 8:12 + 16 * i + 12])[0]
    font[at + 8:at + 12] = struct.pack(">I", adjust)
    return bytes(font)


# ---------------------------------------------------------------------------
# Drawing (for looking at the outlines; Blue Box's own scaler is in C)

def flatten(contour, steps=8):
    pts = contour
    L = len(pts)
    # Expand implied on-curve points.
    full = []
    for i in range(L):
        p, q = pts[i], pts[(i + 1) % L]
        full.append(p)
        if not p[2] and not q[2]:
            full.append(((p[0] + q[0]) / 2, (p[1] + q[1]) / 2, True))
    start = next(i for i, p in enumerate(full) if p[2])
    full = full[start:] + full[:start]
    out = [full[0][:2]]
    i = 0
    L = len(full)
    while i < L:
        p = full[i]
        q = full[(i + 1) % L]
        if q[2]:
            out.append(q[:2])
            i += 1
        else:
            r = full[(i + 2) % L]
            for k in range(1, steps + 1):
                t = k / steps
                x = (1 - t) ** 2 * p[0] + 2 * (1 - t) * t * q[0] + t * t * r[0]
                y = (1 - t) ** 2 * p[1] + 2 * (1 - t) * t * q[1] + t * t * r[1]
                out.append((x, y))
            i += 2
    return out


def coverage(contours, ppem, ox, oy, w, h, ss=4):
    """Grey coverage (0..ss*ss) of a w x h image whose pixel (0,0) has its
    top-left at (ox, oy) in pixels, y down, by non-zero winding."""
    polys = [[(x * ppem / UPM, -y * ppem / UPM) for x, y in flatten(c)] for c in contours]
    img = [[0] * w for _ in range(h)]
    for sy in range(h * ss):
        y = oy + (sy + 0.5) / ss
        xs = []
        for poly in polys:
            L = len(poly)
            for i in range(L):
                (x0, y0), (x1, y1) = poly[i], poly[(i + 1) % L]
                if (y0 <= y < y1) or (y1 <= y < y0):
                    x = x0 + (y - y0) * (x1 - x0) / (y1 - y0)
                    xs.append((x, 1 if y1 > y0 else -1))
        xs.sort()
        wind = 0
        for k in range(len(xs) - 1):
            wind += xs[k][1]
            if wind:
                a = (xs[k][0] - ox) * ss
                b = (xs[k + 1][0] - ox) * ss
                for sx in range(max(0, math.ceil(a - 0.5)), min(w * ss, math.ceil(b - 0.5))):
                    img[sy // ss][sx // ss] += 1
    return img
