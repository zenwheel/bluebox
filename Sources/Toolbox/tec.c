/*
 * The Text Encoding Converter (Mac OS 8's TextCommon, UnicodeConverter and
 * TextEncodingConverter libraries, as TEC 1.3 had them): TextEncodings,
 * conversions between Unicode and other encodings, converters between any
 * two, Internet charset names and an encoding sniffer.  Apple's own
 * libraries find their globals through a table their boot-time code set
 * up, which nothing here runs, so these are ours.
 *
 * A TextEncoding is its base (bits 0-15), variant (16-25) and format
 * (26-31).  Unicode (bases 0x100-0x1FF) in UTF-16, UTF-8 and UTF-32 is
 * converted here; every other encoding by the host (hosttext.c:
 * CoreFoundation on macOS, iconv elsewhere), to and from UTF-16.  UTF-16
 * in guest memory is big-endian, as a PowerPC Mac's UniChars are.
 *
 * Conversions go through UTF-16: the text decoded, then encoded.  A whole
 * buffer goes at once when it can; where it can't (the output full, a
 * byte sequence that isn't a character, a character the other encoding
 * lacks) the trouble is found a character at a time.  Fallbacks are '?'
 * (U+FFFD into Unicode), with kTECUsedFallbacksStatus, or without them an
 * error.  A TEC converter keeps a character cut short at the end of one
 * buffer until the next (TECFlushText gives it up as a fallback).
 *
 * The objects (TECObjectRef, TextToUnicodeInfo, UnicodeToTextInfo,
 * UnicodeToTextRunInfo, TECSnifferObjectRef) are blocks of ours in the
 * application heap: a tag, the encodings, options, the pending bytes.
 *
 * The sniffer is a heuristic: each candidate decoded, scored by the byte
 * sequences that aren't characters in it (errors) and the multibyte
 * characters and shifts it found (features).  Stateful encodings
 * (ISO-2022) are converted a buffer at a time only.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "forks.h"
#include "machine.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

#define R(n) (c->gpr[3 + (n)])
/* The result, and back to the caller. */
#define RETURN(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; return; } while (0)

/* Argument word n of a call (GPR slots, then the parameter area). */
static uint32_t arg(const ppc_cpu *c, unsigned n) { return n < 8 ? c->gpr[3 + n] : rd32(c->gpr[1] + 24 + 4 * n); }

/* hosttext.c */
enum { HT_OK, HT_FULL, HT_INVALID, HT_INCOMPLETE, HT_UNSUPPORTED };
bool host_text_supported(uint32_t enc);
int host_text_decode(uint32_t enc, const uint8_t *in, size_t n, size_t *used, uint16_t *out, size_t cap,
                     size_t *produced);
int host_text_encode(uint32_t enc, const uint16_t *in, size_t n, size_t *used, uint8_t *out, size_t cap,
                     size_t *produced);
size_t host_text_decompose(const uint16_t *in, size_t n, uint16_t *out, size_t cap);

enum {
    kTextUnsupportedEncodingErr = -8738,
    kTextMalformedInputErr = -8739,
    kTextUndefinedElementErr = -8740,
    kTECCorruptConverterErr = -8748,
    kTECNoConversionPathErr = -8749,
    kTECArrayFullErr = -8751,
    kTECPartialCharErr = -8753,
    kTECUnmappableElementErr = -8754,
    kTECItemUnavailableErr = -8771,
    kTECUsedFallbacksStatus = -8783,
    kTECOutputBufferFullStatus = -8785,
};

enum {
    kTextEncodingMacRoman = 0,
    kTextEncodingMacSymbol = 33,
    kTextEncodingMacDingbats = 34,
    kTextEncodingUnicodeDefault = 0x100,
    kTextEncodingUnicodeV2_0 = 0x103,
    kTextEncodingUS_ASCII = 0x600,
    kTextScriptDontCare = -128,
    kTextLanguageDontCare = -128,
    kTextRegionDontCare = -128,
};
enum { kUnicodeUTF16Format = 0, kUnicodeUTF7Format = 1, kUnicodeUTF8Format = 2, kUnicodeUTF32Format = 3,
       kUnicodeUTF16BEFormat = 4, kUnicodeUTF16LEFormat = 5, kUnicodeUTF32BEFormat = 6, kUnicodeUTF32LEFormat = 7 };
/* Control flags */
enum { kUnicodeUseFallbacksMask = 1 << 0, kUnicodeKeepInfoMask = 1 << 1, kUnicodeStringUnterminatedMask = 1 << 6,
       kUnicodeKeepSameEncodingMask = 1 << 8,
       kTECDisableFallbacksMask = 1 << 16 };

static uint32_t te_base(uint32_t e) { return e & 0xFFFF; }
static uint32_t te_format(uint32_t e) { return e >> 26 & 0x3F; }
static uint32_t te_variant(uint32_t e) { return e >> 16 & 0x3FF; }
static uint32_t te_make(uint32_t base, uint32_t variant, uint32_t format)
{
    return (base & 0xFFFF) | (variant & 0x3FF) << 16 | (format & 0x3F) << 26;
}
static bool is_unicode(uint32_t e) { return te_base(e) >= 0x100 && te_base(e) <= 0x1FF; }
/* Unicode in a form converted here (UTF-7 is the host's). */
static bool own_unicode(uint32_t e) { return is_unicode(e) && te_format(e) != kUnicodeUTF7Format && te_format(e) <= 7; }
static bool supported(uint32_t e);
static uint32_t utf16(void) { return kTextEncodingUnicodeDefault; }

/* ---------------------------------------------------------------------- */
/* Unicode forms */

static bool is_high(uint32_t u) { return (u & 0xFC00) == 0xD800; }
static bool is_low(uint32_t u) { return (u & 0xFC00) == 0xDC00; }

/* One UTF-8 sequence at in: its scalar value and length; 0 if it isn't
 * one, -1 if it is cut short by the end. */
static int utf8_char(const uint8_t *in, size_t n, uint32_t *cp)
{
    uint8_t b = in[0];
    int len = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 0;
    if (!len)
        return 0;
    uint32_t v = len == 1 ? b : b & (0x7F >> len);
    for (int i = 1; i < len; i++) {
        if ((size_t)i >= n)
            return -1;
        if ((in[i] & 0xC0) != 0x80)
            return 0;
        v = v << 6 | (in[i] & 0x3F);
    }
    static const uint32_t least[] = { 0, 0, 0x80, 0x800, 0x10000 };
    if (v < least[len] || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
        return 0;
    *cp = v;
    return len;
}

static uint32_t get_unit(const uint8_t *p, bool le, int size)
{
    if (size == 2)
        return le ? (uint32_t)p[1] << 8 | p[0] : (uint32_t)p[0] << 8 | p[1];
    return le ? (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]
              : (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put_unit(uint8_t *p, uint32_t v, bool le, int size)
{
    for (int i = 0; i < size; i++)
        p[le ? i : size - 1 - i] = (uint8_t)(v >> 8 * i);
}

/* Bytes of Unicode to UTF-16, with the host's conventions (HT_...). */
static int unicode_decode(uint32_t e, const uint8_t *in, size_t n, size_t *used, uint16_t *out, size_t cap,
                          size_t *produced)
{
    uint32_t f = te_format(e);
    size_t pos = 0, opos = 0;
    int st = HT_OK;
    while (pos < n) {
        uint32_t cp;
        size_t len;
        if (f == kUnicodeUTF8Format) {
            int l = utf8_char(in + pos, n - pos, &cp);
            if (l <= 0) {
                st = l < 0 ? HT_INCOMPLETE : HT_INVALID;
                break;
            }
            len = (size_t)l;
        } else if (f == kUnicodeUTF32Format || f == kUnicodeUTF32BEFormat || f == kUnicodeUTF32LEFormat) {
            if (n - pos < 4) {
                st = HT_INCOMPLETE;
                break;
            }
            cp = get_unit(in + pos, f == kUnicodeUTF32LEFormat, 4);
            if (cp > 0x10FFFF) {
                st = HT_INVALID;
                break;
            }
            len = 4;
        } else {
            bool le = f == kUnicodeUTF16LEFormat;
            if (n - pos < 2) {
                st = HT_INCOMPLETE;
                break;
            }
            cp = get_unit(in + pos, le, 2);
            len = 2;
            if (is_high(cp)) {
                /* A pair kept together; a lone surrogate passes as it is. */
                if (n - pos < 4) {
                    st = HT_INCOMPLETE;
                    break;
                }
                uint32_t lo = get_unit(in + pos + 2, le, 2);
                if (is_low(lo)) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    len = 4;
                }
            }
        }
        size_t units = cp >= 0x10000 ? 2 : 1;
        if (opos + units > cap) {
            st = HT_FULL;
            break;
        }
        if (units == 2) {
            out[opos++] = (uint16_t)(0xD800 + ((cp - 0x10000) >> 10));
            out[opos++] = (uint16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
        } else {
            out[opos++] = (uint16_t)cp;
        }
        pos += len;
    }
    *used = pos;
    *produced = opos;
    return st;
}

static int unicode_encode(uint32_t e, const uint16_t *in, size_t n, size_t *used, uint8_t *out, size_t cap,
                          size_t *produced)
{
    uint32_t f = te_format(e);
    size_t pos = 0, opos = 0;
    int st = HT_OK;
    while (pos < n) {
        uint32_t cp = in[pos];
        size_t units = 1;
        if (is_high(cp)) {
            if (pos + 1 == n) {
                st = HT_INCOMPLETE;
                break;
            }
            if (is_low(in[pos + 1])) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (in[pos + 1] - 0xDC00u);
                units = 2;
            }
        }
        uint8_t b[4];
        size_t len;
        if (f == kUnicodeUTF8Format) {
            if (cp >= 0xD800 && cp <= 0xDFFF) {
                st = HT_INVALID; /* a lone surrogate has no UTF-8 */
                break;
            }
            if (cp < 0x80) {
                b[0] = (uint8_t)cp, len = 1;
            } else if (cp < 0x800) {
                b[0] = (uint8_t)(0xC0 | cp >> 6), b[1] = (uint8_t)(0x80 | (cp & 0x3F)), len = 2;
            } else if (cp < 0x10000) {
                b[0] = (uint8_t)(0xE0 | cp >> 12), b[1] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
                b[2] = (uint8_t)(0x80 | (cp & 0x3F)), len = 3;
            } else {
                b[0] = (uint8_t)(0xF0 | cp >> 18), b[1] = (uint8_t)(0x80 | (cp >> 12 & 0x3F));
                b[2] = (uint8_t)(0x80 | (cp >> 6 & 0x3F)), b[3] = (uint8_t)(0x80 | (cp & 0x3F)), len = 4;
            }
        } else if (f == kUnicodeUTF32Format || f == kUnicodeUTF32BEFormat || f == kUnicodeUTF32LEFormat) {
            put_unit(b, cp, f == kUnicodeUTF32LEFormat, 4);
            len = 4;
        } else {
            bool le = f == kUnicodeUTF16LEFormat;
            put_unit(b, in[pos], le, 2);
            if (units == 2)
                put_unit(b + 2, in[pos + 1], le, 2);
            len = units * 2;
        }
        if (opos + len > cap) {
            st = HT_FULL;
            break;
        }
        memcpy(out + opos, b, len);
        opos += len;
        pos += units;
    }
    *used = pos;
    *produced = opos;
    return st;
}

/* ---------------------------------------------------------------------- */
/* Stateful encodings: ISO-2022-JP (-1, -2), ISO-2022-KR, ISO-2022-CN,
 * HZ-GB-2312 and UTF-7, converted here so that their shift state lasts
 * from one call to the next.  Their double-byte sets are the host's EUC
 * encodings (EUC-JP for JIS X 0208 and 0212, EUC-CN for GB 2312, EUC-KR
 * for KS C 5601, EUC-TW for CNS 11643), the bytes with their high bits
 * set.  A codec_state is what an object keeps between calls: the sets
 * designated to G0-G3, the shift, and UTF-7's bits. */

typedef struct {
    uint8_t g[4];   /* CS_... designated to G0-G3 (G0's CS_NONE is ASCII) */
    uint8_t shift;  /* 1: shifted out to G1 (SO); HZ's GB mode */
    uint8_t flags;  /* ST_... */
    uint8_t nbits;  /* UTF-7: bits waiting in bits */
    uint8_t pad;
    uint32_t bits;
} codec_state;
enum { ST_HEADER = 1, ST_B64 = 2 };
enum { CS_NONE, CS_ASCII, CS_ROMAN, CS_KANA, CS_JIS78, CS_JIS83, CS_JIS212, CS_GB, CS_KSC, CS_CNS1, CS_CNS2,
       CS_LATIN1, CS_GREEK,
       /* Appended: their numbers are kept in a converter's saved state, so
        * the earlier ones must not move.  ISO-2022-CN-EXT's CNS 11643
        * planes 3-7 and ISO-IR-165, and ISO-2022-JP-3's JIS X 0213 planes
        * 1 and 2. */
       CS_CNS3, CS_CNS4, CS_CNS5, CS_CNS6, CS_CNS7, CS_IR165, CS_X0213_1, CS_X0213_2 };
enum { SF_NONE, SF_JP, SF_JP1, SF_JP2, SF_KR, SF_CN, SF_CNEXT, SF_HZ, SF_UTF7, SF_JP3 };
enum { ESC = 0x1B, SO = 0x0E, SI = 0x0F };

static int stateful(uint32_t e)
{
    if (is_unicode(e))
        return te_format(e) == kUnicodeUTF7Format ? SF_UTF7 : SF_NONE;
    switch (te_base(e)) {
    case 0x0820: return SF_JP;
    case 0x0821: return SF_JP2;
    case 0x0822: return SF_JP1;
    case 0x0823: return SF_JP3;
    case 0x0830: return SF_CN;
    case 0x0831: return SF_CNEXT;
    case 0x0840: return SF_KR;
    case 0x0A05: return SF_HZ;
    default: return SF_NONE;
    }
}

/* The host encoding that has a set's characters, with its high bits set. */
static uint32_t set_host(int cs)
{
    switch (cs) {
    case CS_JIS78: case CS_JIS83: case CS_JIS212: return 0x0920; /* EUC-JP */
    case CS_GB: return 0x0930;                                    /* EUC-CN */
    case CS_KSC: return 0x0940;                                   /* EUC-KR */
    case CS_CNS1: case CS_CNS2: case CS_CNS3: case CS_CNS4:
    case CS_CNS5: case CS_CNS6: case CS_CNS7: return 0x0931;      /* EUC-TW */
    case CS_X0213_1: case CS_X0213_2: return 0x0628;              /* Shift-JIS X0213 */
    case CS_GREEK: return 0x0207;                                 /* ISO 8859-7 */
    default: return 0;  /* CS_IR165: no host encoding of its own */
    }
}

/* The CNS 11643 plane a set holds (1-7), or 0. */
static int cns_plane(int cs)
{
    switch (cs) {
    case CS_CNS1: return 1; case CS_CNS2: return 2; case CS_CNS3: return 3; case CS_CNS4: return 4;
    case CS_CNS5: return 5; case CS_CNS6: return 6; case CS_CNS7: return 7; default: return 0;
    }
}

/* A JIS X 0213 cell (plane 1 or 2, row and cell 1-94) as its two Shift-JIS
 * X0213 bytes, so the host's Shift-JIS X0213 can decode it.  Plane 2's rows
 * are not contiguous, so its lead byte goes by the cell's place in the list
 * of the plane's rows. */
static const uint8_t x0213_men2_rows[] = { 1, 3, 4, 5, 8, 12, 13, 14, 15, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87,
                                           88, 89, 90, 91, 92, 93, 94 };
static bool x0213_sjis(int plane, uint8_t row, uint8_t cell, uint8_t out[2])
{
    if (row < 1 || row > 94 || cell < 1 || cell > 94)
        return false;
    int idx, lead;
    if (plane == 1) {
        idx = row - 1;
        lead = idx / 2 + (row <= 62 ? 0x81 : 0xC1);
    } else {
        int p = -1;
        for (unsigned k = 0; k < sizeof x0213_men2_rows; k++)
            if (x0213_men2_rows[k] == row) {
                p = (int)k;
                break;
            }
        if (p < 0)
            return false;
        idx = p;
        lead = 0xF0 + idx / 2;
    }
    out[0] = (uint8_t)lead;
    out[1] = (uint8_t)(idx % 2 == 0 ? cell + (cell <= 63 ? 0x3F : 0x40) : cell + 0x9E);
    return true;
}

static bool stateful_supported(int sf)
{
    switch (sf) {
    case SF_JP: case SF_JP1: return host_text_supported(0x0920);
    case SF_JP2: return host_text_supported(0x0920) && host_text_supported(0x0930) && host_text_supported(0x0940);
    case SF_JP3: return host_text_supported(0x0920) && host_text_supported(0x0628);
    case SF_KR: return host_text_supported(0x0940);
    case SF_CN: case SF_CNEXT: case SF_HZ: return host_text_supported(0x0930);
    case SF_UTF7: return true;
    default: return false;
    }
}

static bool supported(uint32_t e)
{
    int sf = stateful(e);
    return sf ? stateful_supported(sf) : own_unicode(e) || host_text_supported(e);
}

static bool is_wide(int cs)
{
    return (cs >= CS_JIS78 && cs <= CS_CNS2) || (cs >= CS_CNS3 && cs <= CS_X0213_2);
}

/* A character of a 94x94 set (row and cell bytes $21-$7E) as UTF-16.  Most
 * sets go through the host's EUC encoding (the bytes with their high bits
 * set, a plane prefix for EUC-TW's planes 2-7 and EUC-JP's JIS X 0212);
 * JIS X 0213 through the host's Shift-JIS X0213. */
static bool set_decode(int cs, uint8_t b1, uint8_t b2, uint16_t *u, size_t cap, size_t *nu)
{
    uint8_t buf[4];
    size_t n = 0, used;
    if (cs == CS_X0213_1 || cs == CS_X0213_2) {
        if (!x0213_sjis(cs == CS_X0213_1 ? 1 : 2, (uint8_t)(b1 - 0x20), (uint8_t)(b2 - 0x20), buf))
            return false;
        return host_text_decode(0x0628, buf, 2, &used, u, cap, nu) == HT_OK && used == 2 && *nu;
    }
    int plane = cns_plane(cs);
    if (cs == CS_JIS212)
        buf[n++] = 0x8F;
    else if (plane >= 2)
        buf[n++] = 0x8E, buf[n++] = (uint8_t)(0xA1 + plane - 1);
    buf[n++] = b1 | 0x80;
    buf[n++] = b2 | 0x80;
    return host_text_decode(set_host(cs), buf, n, &used, u, cap, nu) == HT_OK && used == n && *nu;
}

/* A character of a 96-character G2 set (ISO-2022-JP-2's) as UTF-16. */
static bool set96_decode(int cs, uint8_t b, uint16_t *u)
{
    if (cs == CS_LATIN1) {
        *u = (uint16_t)(b | 0x80);
        return true;
    }
    uint8_t hi = b | 0x80;
    size_t used, nu;
    return cs == CS_GREEK && host_text_decode(0x0207, &hi, 1, &used, u, 1, &nu) == HT_OK && nu == 1;
}

/* The escape sequence at in (n bytes): its length, and the designation it
 * makes (G-number and set); 0 if it is cut short, -1 if it is none. */
static int iso2022_escape(const uint8_t *in, size_t n, int *gn, int *cs)
{
    static const struct { const char *seq; uint8_t g, cs; } escs[] = {
        { "(B", 0, CS_ASCII }, { "(J", 0, CS_ROMAN }, { "(I", 0, CS_KANA }, { "$@", 0, CS_JIS78 },
        { "$B", 0, CS_JIS83 }, { "$A", 0, CS_GB }, { "$(B", 0, CS_JIS83 }, { "$(C", 0, CS_KSC },
        { "$(D", 0, CS_JIS212 }, { ".A", 2, CS_LATIN1 }, { ".F", 2, CS_GREEK }, { "$)C", 1, CS_KSC },
        { "$)A", 1, CS_GB }, { "$)G", 1, CS_CNS1 }, { "$*H", 2, CS_CNS2 }, { "N", 4, 0 },
        /* ISO-2022-JP-3: JIS X 0213:2000 and :2004 plane 1, and plane 2. */
        { "$(O", 0, CS_X0213_1 }, { "$(Q", 0, CS_X0213_1 }, { "$(P", 0, CS_X0213_2 },
        /* ISO-2022-CN-EXT: ISO-IR-165 to G1, CNS planes 3-7 to G3, SS3. */
        { "$)E", 1, CS_IR165 }, { "$+I", 3, CS_CNS3 }, { "$+J", 3, CS_CNS4 }, { "$+K", 3, CS_CNS5 },
        { "$+L", 3, CS_CNS6 }, { "$+M", 3, CS_CNS7 }, { "O", 5, 0 },
    };
    bool partial = false;
    for (unsigned i = 0; i < sizeof escs / sizeof escs[0]; i++) {
        size_t l = strlen(escs[i].seq);
        size_t have = n - 1 < l ? n - 1 : l;
        if (memcmp(in + 1, escs[i].seq, have))
            continue;
        if (have < l) {
            partial = true;
            continue;
        }
        *gn = escs[i].g;
        *cs = escs[i].cs;
        return (int)l + 1;
    }
    return partial ? 0 : -1;
}

/* ISO-2022-JP, -KR and -CN, bytes to UTF-16. */
static int iso2022_decode(int sf, codec_state *s, const uint8_t *in, size_t n, size_t *used, uint16_t *out,
                          size_t cap, size_t *produced)
{
    size_t pos = 0, opos = 0;
    int st = HT_OK;
    while (pos < n) {
        uint8_t b = in[pos];
        uint16_t u[4];
        size_t nu = 0, len = 1;
        if (b == ESC) {
            int gn, cs, l = iso2022_escape(in + pos, n - pos, &gn, &cs);
            if (l < 0) {
                st = HT_INVALID;
                break;
            }
            if (l == 0) {
                st = HT_INCOMPLETE;
                break;
            }
            if (gn < 4) {
                s->g[gn] = (uint8_t)cs;
                pos += (size_t)l;
                continue;
            }
            /* SS2 (gn 4) one character from G2, SS3 (gn 5) from G3. */
            int gi = gn == 4 ? 2 : 3;
            int gset = s->g[gi];
            size_t need = is_wide(gset) ? 2 : 1;
            if (!gset) {
                st = HT_INVALID;
                break;
            }
            if (n - pos < (size_t)l + need) {
                st = HT_INCOMPLETE;
                break;
            }
            const uint8_t *c = in + pos + (size_t)l;
            bool ok = need == 2 ? set_decode(gset, c[0] & 0x7F, c[1] & 0x7F, u, 4, &nu)
                                : (nu = 1, set96_decode(gset, c[0] & 0x7F, u));
            if (!ok) {
                st = HT_INVALID;
                break;
            }
            len = (size_t)l + need;
        } else if (b == SO || b == SI) {
            if (b == SO && !s->g[1]) {
                st = HT_INVALID;
                break;
            }
            s->shift = b == SO;
            pos++;
            continue;
        } else if (b >= 0x80) {
            st = HT_INVALID;
            break;
        } else {
            int cs = s->shift ? s->g[1] : s->g[0];
            if (b == '\r' || b == '\n') {
                /* A line starts shifted in, and ISO-2022-CN's designations
                 * last a line. */
                if (sf == SF_KR || sf == SF_CN || sf == SF_CNEXT)
                    s->shift = 0;
                if (sf == SF_CN || sf == SF_CNEXT)
                    s->g[1] = s->g[2] = 0;
                cs = CS_ASCII;
            }
            if (is_wide(cs) && b > 0x20 && b < 0x7F) {
                if (n - pos < 2) {
                    st = HT_INCOMPLETE;
                    break;
                }
                if (!set_decode(cs, b, in[pos + 1], u, 4, &nu)) {
                    st = HT_INVALID;
                    break;
                }
                len = 2;
            } else if (cs == CS_KANA && b > 0x20 && b < 0x60) {
                u[0] = (uint16_t)(0xFF61 + (b - 0x21));
                nu = 1;
            } else if (cs == CS_ROMAN && (b == 0x5C || b == 0x7E)) {
                u[0] = b == 0x5C ? 0x00A5 : 0x203E;
                nu = 1;
            } else {
                u[0] = b;
                nu = 1;
            }
        }
        if (opos + nu > cap) {
            st = HT_FULL;
            break;
        }
        memcpy(out + opos, u, nu * sizeof *u);
        opos += nu;
        pos += len;
    }
    *used = pos;
    *produced = opos;
    return st;
}

/* HZ-GB-2312 (RFC 1843): "~{" into GB 2312, "~}" out, "~~" a tilde, "~"
 * and a newline nothing. */
static int hz_decode(codec_state *s, const uint8_t *in, size_t n, size_t *used, uint16_t *out, size_t cap,
                     size_t *produced)
{
    size_t pos = 0, opos = 0;
    int st = HT_OK;
    while (pos < n) {
        uint8_t b = in[pos];
        uint16_t u[4];
        size_t nu = 1, len = 1;
        u[0] = b;
        if (b == '~') {
            if (n - pos < 2) {
                st = HT_INCOMPLETE;
                break;
            }
            uint8_t c = in[pos + 1];
            if (c == '{' || c == '}' || c == '\n') {
                if (c != '\n')
                    s->shift = c == '{';
                pos += 2;
                continue;
            }
            if (c != '~' || s->shift) {
                st = HT_INVALID;
                break;
            }
            len = 2;
        } else if (b >= 0x80) {
            st = HT_INVALID;
            break;
        } else if (b == '\n' || b == '\r') {
            s->shift = 0;
        } else if (s->shift) {
            if (n - pos < 2) {
                st = HT_INCOMPLETE;
                break;
            }
            if (!set_decode(CS_GB, b, in[pos + 1], u, 4, &nu)) {
                st = HT_INVALID;
                break;
            }
            len = 2;
        }
        if (opos + nu > cap) {
            st = HT_FULL;
            break;
        }
        memcpy(out + opos, u, nu * sizeof *u);
        opos += nu;
        pos += len;
    }
    *used = pos;
    *produced = opos;
    return st;
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_value(uint8_t c)
{
    const char *p = c ? strchr(b64, c) : NULL;
    return p ? (int)(p - b64) : -1;
}

/* UTF-7 (RFC 2152), bytes to UTF-16: "+" starts base 64, "-" or any other
 * character ends it, "+-" is a plus. */
static int utf7_decode(codec_state *s, const uint8_t *in, size_t n, size_t *used, uint16_t *out, size_t cap,
                       size_t *produced)
{
    size_t pos = 0, opos = 0;
    int st = HT_OK;
    while (pos < n) {
        uint8_t b = in[pos];
        if (s->flags & ST_B64) {
            int v = b64_value(b);
            if (v >= 0) {
                if (s->nbits + 6 >= 16 && opos == cap) {
                    st = HT_FULL;
                    break;
                }
                s->bits = s->bits << 6 | (uint32_t)v;
                s->nbits += 6;
                if (s->nbits >= 16) {
                    s->nbits -= 16;
                    out[opos++] = (uint16_t)(s->bits >> s->nbits);
                }
                s->bits &= (1u << s->nbits) - 1;
                pos++;
                continue;
            }
            s->flags &= (uint8_t)~ST_B64;
            s->bits = s->nbits = 0;
            if (b == '-') {
                pos++;
                continue;
            }
        }
        if (b >= 0x80) {
            st = HT_INVALID;
            break;
        }
        if (b == '+') {
            if (n - pos < 2) {
                st = HT_INCOMPLETE;
                break;
            }
            if (in[pos + 1] != '-') {
                s->flags |= ST_B64;
                s->bits = s->nbits = 0;
                pos++;
                continue;
            }
            if (opos == cap) {
                st = HT_FULL;
                break;
            }
            out[opos++] = '+';
            pos += 2;
            continue;
        }
        if (opos == cap) {
            st = HT_FULL;
            break;
        }
        out[opos++] = b;
        pos++;
    }
    *used = pos;
    *produced = opos;
    return st;
}

/* A character into a 94x94 set: its row and cell, or false. */
static bool set_encode(int cs, const uint16_t *u, size_t nu, uint8_t rc[2])
{
    uint8_t buf[8];
    size_t used, n;
    if (host_text_encode(set_host(cs), u, nu, &used, buf, sizeof buf, &n) != HT_OK || used != nu)
        return false;
    size_t skip = cs == CS_JIS212 ? 1 : cs == CS_CNS2 ? 2 : 0;
    if (n != skip + 2 || buf[skip] < 0xA1 || buf[skip + 1] < 0xA1)
        return false;
    if ((cs == CS_JIS212 && buf[0] != 0x8F) || (cs == CS_CNS2 && (buf[0] != 0x8E || buf[1] != 0xA2)))
        return false;
    if ((cs == CS_JIS83 || cs == CS_GB || cs == CS_KSC || cs == CS_CNS1) && buf[0] == 0x8E)
        return false;
    rc[0] = buf[skip] & 0x7F;
    rc[1] = buf[skip + 1] & 0x7F;
    return true;
}

static size_t put_escape(uint8_t *t, const char *seq)
{
    t[0] = ESC;
    memcpy(t + 1, seq, strlen(seq));
    return 1 + strlen(seq);
}

static const char *designation(int cs)
{
    switch (cs) {
    case CS_ASCII: return "(B";
    case CS_JIS83: return "$B";
    case CS_JIS212: return "$(D";
    case CS_GB: return "$A";
    case CS_KSC: return "$(C";
    case CS_LATIN1: return ".A";
    case CS_GREEK: return ".F";
    default: return "";
    }
}

/* The bytes that end a text: back to ASCII, shifted in, out of base 64. */
static size_t stateful_finish(int sf, codec_state *s, uint8_t *t)
{
    size_t k = 0;
    if ((sf == SF_JP || sf == SF_JP1 || sf == SF_JP2 || sf == SF_JP3) && s->g[0] > CS_ASCII)
        k = put_escape(t, "(B");
    else if ((sf == SF_KR || sf == SF_CN || sf == SF_CNEXT) && s->shift)
        t[k++] = SI;
    else if (sf == SF_HZ && s->shift)
        t[k++] = '~', t[k++] = '}';
    else if (sf == SF_UTF7 && (s->flags & ST_B64)) {
        if (s->nbits)
            t[k++] = (uint8_t)b64[(s->bits << (6 - s->nbits)) & 0x3F];
        t[k++] = '-';
    }
    memset(s, 0, sizeof *s);
    return k;
}

static bool utf7_direct(uint16_t u)
{
    return u < 0x80 && u != '+' && u != '\\' && u != '~' && (u >= 0x20 || u == '\t' || u == '\r' || u == '\n');
}

/* UTF-16 into a stateful encoding; a character none of its sets has
 * stops it (HT_INVALID). */
static int stateful_encode(int sf, codec_state *s, const uint16_t *in, size_t n, size_t *used, uint8_t *out,
                           size_t cap, size_t *produced)
{
    size_t pos = 0, opos = 0;
    int st = HT_OK;
    while (pos < n) {
        uint16_t u = in[pos];
        size_t nu = is_high(u) && pos + 1 < n && is_low(in[pos + 1]) ? 2 : 1;
        if (is_high(u) && nu == 1 && pos + 1 == n) {
            st = HT_INCOMPLETE;
            break;
        }
        codec_state t = *s;
        uint8_t b[24];
        size_t k = 0;
        if (sf == SF_UTF7) {
            if (utf7_direct(u)) {
                if (t.flags & ST_B64)
                    k = stateful_finish(sf, &t, b);
                b[k++] = (uint8_t)u;
            } else if (u == '+' && !(t.flags & ST_B64)) {
                b[k++] = '+', b[k++] = '-';
            } else {
                if (!(t.flags & ST_B64)) {
                    b[k++] = '+';
                    t.flags |= ST_B64;
                    t.bits = t.nbits = 0;
                }
                for (size_t i = 0; i < nu; i++) {
                    t.bits = t.bits << 16 | in[pos + i];
                    t.nbits += 16;
                    while (t.nbits >= 6) {
                        t.nbits -= 6;
                        b[k++] = (uint8_t)b64[(t.bits >> t.nbits) & 0x3F];
                    }
                    t.bits &= (1u << t.nbits) - 1;
                }
            }
        } else if (u < 0x80) {
            if (sf == SF_HZ) {
                if (t.shift)
                    b[k++] = '~', b[k++] = '}', t.shift = 0;
                if (u == '~')
                    b[k++] = '~';
            } else if (sf == SF_KR || sf == SF_CN || sf == SF_CNEXT) {
                if (sf == SF_KR && !(t.flags & ST_HEADER)) {
                    k += put_escape(b + k, "$)C");
                    t.flags |= ST_HEADER;
                    t.g[1] = CS_KSC;
                }
                if (t.shift)
                    b[k++] = SI, t.shift = 0;
                if (u == '\r' || u == '\n') {
                    if (sf != SF_KR)
                        t.g[1] = t.g[2] = 0;
                }
            } else if (t.g[0] > CS_ASCII) {
                k += put_escape(b + k, "(B");
                t.g[0] = CS_ASCII;
            }
            b[k++] = (uint8_t)u;
        } else {
            static const uint8_t jp[] = { CS_JIS83 }, jp1[] = { CS_JIS83, CS_JIS212 },
                                 jp2[] = { CS_JIS83, CS_JIS212, CS_GB, CS_KSC, CS_LATIN1, CS_GREEK },
                                 kr[] = { CS_KSC }, cn[] = { CS_GB, CS_CNS1, CS_CNS2 }, hz[] = { CS_GB };
            const uint8_t *sets = sf == SF_JP || sf == SF_JP3 ? jp : sf == SF_JP1 ? jp1 : sf == SF_JP2 ? jp2
                                : sf == SF_KR ? kr : sf == SF_HZ ? hz : cn;
            size_t nsets = sf == SF_JP || sf == SF_JP3 ? 1 : sf == SF_JP1 ? 2 : sf == SF_JP2 ? 6
                         : sf == SF_KR || sf == SF_HZ ? 1 : sf == SF_CN ? 2 : 3;
            int cs = 0;
            uint8_t rc[2];
            for (size_t i = 0; i < nsets && !cs; i++) {
                int c = sets[i];
                if (c == CS_LATIN1 || c == CS_GREEK) {
                    uint8_t hi;
                    size_t uu, nb;
                    if (nu == 1 && (c == CS_LATIN1 ? (u >= 0xA0 && u <= 0xFF && (hi = (uint8_t)u, true))
                                                   : (host_text_encode(0x0207, &u, 1, &uu, &hi, 1, &nb) == HT_OK &&
                                                      nb == 1 && hi >= 0xA0))) {
                        rc[0] = hi & 0x7F;
                        cs = c;
                    }
                } else if ((c != CS_CNS1 && c != CS_CNS2) || host_text_supported(0x0931)) {
                    if (set_encode(c, in + pos, nu, rc))
                        cs = c;
                }
            }
            if (!cs) {
                st = HT_INVALID;
                break;
            }
            if (sf == SF_HZ) {
                if (!t.shift)
                    b[k++] = '~', b[k++] = '{', t.shift = 1;
                b[k++] = rc[0], b[k++] = rc[1];
            } else if (sf == SF_KR || sf == SF_CN || sf == SF_CNEXT) {
                if (sf == SF_KR && !(t.flags & ST_HEADER)) {
                    k += put_escape(b + k, "$)C");
                    t.flags |= ST_HEADER;
                    t.g[1] = CS_KSC;
                }
                if (cs == CS_CNS2) {
                    if (t.g[2] != CS_CNS2)
                        k += put_escape(b + k, "$*H"), t.g[2] = CS_CNS2;
                    k += put_escape(b + k, "N");
                } else {
                    if (t.g[1] != cs)
                        k += put_escape(b + k, cs == CS_GB ? "$)A" : cs == CS_CNS1 ? "$)G" : "$)C"), t.g[1] = (uint8_t)cs;
                    if (!t.shift)
                        b[k++] = SO, t.shift = 1;
                }
                b[k++] = rc[0], b[k++] = rc[1];
            } else if (cs == CS_LATIN1 || cs == CS_GREEK) {
                if (t.g[2] != cs)
                    k += put_escape(b + k, designation(cs)), t.g[2] = (uint8_t)cs;
                k += put_escape(b + k, "N");
                b[k++] = rc[0];
            } else {
                if (t.g[0] != cs)
                    k += put_escape(b + k, designation(cs)), t.g[0] = (uint8_t)cs;
                b[k++] = rc[0], b[k++] = rc[1];
            }
        }
        if (opos + k > cap) {
            st = HT_FULL;
            break;
        }
        memcpy(out + opos, b, k);
        opos += k;
        pos += nu;
        *s = t;
    }
    *used = pos;
    *produced = opos;
    return st;
}

static int stateful_decode(int sf, codec_state *s, const uint8_t *in, size_t n, size_t *used, uint16_t *out,
                           size_t cap, size_t *produced)
{
    if (sf == SF_HZ)
        return hz_decode(s, in, n, used, out, cap, produced);
    if (sf == SF_UTF7)
        return utf7_decode(s, in, n, used, out, cap, produced);
    return iso2022_decode(sf, s, in, n, used, out, cap, produced);
}

/* Bytes in e to UTF-16; s, the state a stateful encoding starts in and
 * ends in (none: a fresh one, for a whole text). */
static int decode(uint32_t e, codec_state *s, const uint8_t *in, size_t n, size_t *used, uint16_t *out, size_t cap,
                  size_t *produced)
{
    int sf = stateful(e);
    if (sf) {
        codec_state fresh = { { 0 } };
        return stateful_decode(sf, s ? s : &fresh, in, n, used, out, cap, produced);
    }
    if (own_unicode(e))
        return unicode_decode(e, in, n, used, out, cap, produced);
    return host_text_decode(e, in, n, used, out, cap, produced);
}

/* UTF-16 to e; without a state, a whole text, ended as its encoding ends
 * one (back to ASCII). */
static int encode(uint32_t e, codec_state *s, const uint16_t *in, size_t n, size_t *used, uint8_t *out, size_t cap,
                  size_t *produced)
{
    int sf = stateful(e);
    if (sf) {
        if (s)
            return stateful_encode(sf, s, in, n, used, out, cap, produced);
        codec_state fresh = { { 0 } };
        int st = stateful_encode(sf, &fresh, in, n, used, out, cap, produced);
        if (st == HT_OK) {
            uint8_t t[8];
            size_t k = stateful_finish(sf, &fresh, t);
            if (*produced + k > cap)
                return HT_FULL; /* (the text's end doesn't fit) */
            memcpy(out + *produced, t, k);
            *produced += k;
        }
        return st;
    }
    if (n == 0) {
        *used = *produced = 0;
        return HT_OK;
    }
    if (own_unicode(e))
        return unicode_encode(e, in, n, used, out, cap, produced);
    return host_text_encode(e, in, n, used, out, cap, produced);
}

/* One character from in: its UTF-16 (up to 8 units) and its bytes, from
 * state s, and the state after it in *after; a shift alone is a character
 * of no units.  HT_OK, or why there isn't one. */
static int decode_one(uint32_t e, const codec_state *s, const uint8_t *in, size_t n, uint16_t *units,
                      size_t *nunits, size_t *bytes, codec_state *after)
{
    /* No character is longer than this (with a shift before it). */
    enum { LONGEST = 16 };
    size_t look = n < LONGEST ? n : LONGEST;
    codec_state t = s ? *s : (codec_state){ { 0 } };
    for (size_t cap = 1; cap <= 8; cap *= 2) {
        t = s ? *s : (codec_state){ { 0 } };
        int st = decode(e, &t, in, look, bytes, units, cap, nunits);
        if (after)
            *after = t;
        if (*nunits)
            return HT_OK;
        if ((st == HT_OK || st == HT_INCOMPLETE) && *bytes && stateful(e))
            return HT_OK; /* shifts, then the end or a character cut short */
        if (st == HT_INCOMPLETE && look < n)
            return HT_INVALID;
        if (st != HT_FULL)
            return st == HT_OK ? HT_INCOMPLETE : st;
    }
    return HT_INVALID;
}

/* ---------------------------------------------------------------------- */
/* Conversion */

enum { CV_OK, CV_FULL, CV_PARTIAL, CV_MALFORMED, CV_UNMAPPABLE, CV_UNSUPPORTED };

/* A program's own fallback handler (SetFallbackUnicodeToText): called for
 * the character at in[pos] (bytes long, nu UTF-16 units), its output in
 * out[0, cap); noErr with what it took and made, else it failed. */
typedef int32_t (*custom_fallback)(void *ctx, const uint8_t *in, size_t n, size_t pos, const uint16_t *units,
                                   size_t nu, size_t bytes, uint8_t *out, size_t cap, size_t *took, size_t *made);
/* kUnicodeFallbackSequencing: whose fallback is tried, in what order. */
enum { kUnicodeFallbackDefaultOnly, kUnicodeFallbackCustomOnly, kUnicodeFallbackDefaultFirst,
       kUnicodeFallbackCustomFirst };

typedef struct {
    uint32_t src, dst;
    bool fallbacks;
    bool final;        /* the end of the text: a character cut short is a bad one */
    /* The stateful encodings' states (none: fresh ones for this call). */
    codec_state *sst, *dst_st;
    /* The program's fallback handler and the order of the two. */
    custom_fallback custom;
    void *custom_ctx;
    int sequence;
    /* Offsets in the input to find in the output (ascending), or none. */
    const uint32_t *in_offsets;
    size_t n_in_offsets;
    uint32_t *out_offsets;
    size_t n_out_offsets;
    /* Results */
    size_t used, produced;
    bool fell_back;
} conversion;

/* The default fallback's approximations of characters an encoding may
 * lack: punctuation as ASCII, then the compatibility decomposition with
 * its marks left off ("ﬁ" fi, "ā" a, a full-width letter its own).  The
 * length in out, 0 for none. */
static size_t approximate(const uint16_t *u, size_t nu, uint16_t *out, size_t cap)
{
    static const struct { uint16_t u; const char *s; } punct[] = {
        { 0x00A0, " " }, { 0x2002, " " }, { 0x2003, " " }, { 0x2009, " " }, { 0x202F, " " }, { 0x2010, "-" },
        { 0x2011, "-" }, { 0x2012, "-" }, { 0x2013, "-" }, { 0x2014, "--" }, { 0x2015, "--" }, { 0x2018, "'" },
        { 0x2019, "'" }, { 0x201A, "," }, { 0x201B, "'" }, { 0x201C, "\"" }, { 0x201D, "\"" }, { 0x201E, "\"" },
        { 0x2022, "*" }, { 0x2026, "..." }, { 0x2032, "'" }, { 0x2033, "\"" }, { 0x2039, "<" }, { 0x203A, ">" },
        { 0x00AB, "<<" }, { 0x00BB, ">>" }, { 0x2122, "TM" }, { 0x00A9, "(C)" }, { 0x00AE, "(R)" },
        { 0x20AC, "EUR" }, { 0x2212, "-" }, { 0x00D7, "x" }, { 0x00F7, "/" }, { 0x00B7, "." }, { 0x2044, "/" },
        { 0x0152, "OE" }, { 0x0153, "oe" }, { 0x00C6, "AE" }, { 0x00E6, "ae" }, { 0x00DF, "ss" },
        { 0x00D8, "O" }, { 0x00F8, "o" }, { 0x0141, "L" }, { 0x0142, "l" }, { 0x0131, "i" },
    };
    if (nu == 1)
        for (unsigned i = 0; i < sizeof punct / sizeof punct[0]; i++)
            if (punct[i].u == u[0]) {
                size_t k = strlen(punct[i].s);
                if (k > cap)
                    return 0;
                for (size_t c = 0; c < k; c++)
                    out[c] = (uint8_t)punct[i].s[c];
                return k;
            }
    uint16_t d[32];
    size_t n = host_text_decompose(u, nu, d, 32), k = 0;
    for (size_t i = 0; i < n && k < cap; i++) {
        uint16_t c = d[i];
        bool mark = (c >= 0x0300 && c <= 0x036F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
                    (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE20 && c <= 0xFE2F);
        if (!mark)
            out[k++] = c;
    }
    return k && !(k == nu && !memcmp(out, u, nu * sizeof *u)) ? k : 0;
}

/* The default fallback for a character dst lacks: an approximation it
 * has; else HT_INVALID. */
static int default_fallback(conversion *j, const uint16_t *u, size_t nu, uint8_t *out, size_t cap, size_t *len)
{
    uint16_t a[32];
    size_t na = approximate(u, nu, a, 32), used;
    if (!na)
        return HT_INVALID;
    codec_state t = *j->dst_st;
    int st = encode(j->dst, &t, a, na, &used, out, cap, len);
    if (st == HT_OK && used == na)
        *j->dst_st = t;
    return st == HT_OK && used != na ? HT_INVALID : st;
}

/* The last fallback, for a character dst can't have or a bad one in the
 * input: the replacement character into Unicode, else a question mark. */
static int write_fallback(conversion *j, uint8_t *out, size_t cap, size_t *len)
{
    uint16_t rep = is_unicode(j->dst) ? 0xFFFD : '?';
    size_t u;
    codec_state t = *j->dst_st;
    int st = encode(j->dst, &t, &rep, 1, &u, out, cap, len);
    if (st == HT_INVALID && rep != '?') {
        rep = '?';
        t = *j->dst_st;
        st = encode(j->dst, &t, &rep, 1, &u, out, cap, len);
    }
    if (st == HT_OK)
        *j->dst_st = t;
    j->fell_back = true;
    return st;
}

/* A character dst lacks, at in[pos]: the fallbacks in the order the
 * program set; CV_OK with *took bytes of input and *made of output. */
static int unmappable(conversion *j, const uint8_t *in, size_t n, size_t pos, const uint16_t *units, size_t nu,
                      size_t bytes, uint8_t *out, size_t cap, size_t *took, size_t *made)
{
    *took = bytes;
    bool custom = j->custom && j->sequence != kUnicodeFallbackDefaultOnly;
    bool def = j->sequence != kUnicodeFallbackCustomOnly || !j->custom;
    bool custom_first = j->sequence == kUnicodeFallbackCustomOnly || j->sequence == kUnicodeFallbackCustomFirst;
    for (int pass = 0; pass < 2; pass++) {
        bool try_custom = (pass == 0) == custom_first;
        if (try_custom && custom) {
            size_t t = 0, m = 0;
            int32_t r = j->custom(j->custom_ctx, in, n, pos, units, nu, bytes, out, cap, &t, &m);
            if (r == kTECOutputBufferFullStatus)
                return CV_FULL;
            if (r == noErr || r == kTECUsedFallbacksStatus) {
                *took = t > bytes ? t : bytes;
                *made = m;
                j->fell_back = true;
                return CV_OK;
            }
        } else if (!try_custom && def) {
            int st = default_fallback(j, units, nu, out, cap, made);
            if (st == HT_FULL)
                return CV_FULL;
            if (st == HT_OK) {
                j->fell_back = true;
                return CV_OK;
            }
        }
    }
    if (!def)
        return CV_UNMAPPABLE; /* the program's alone, and it couldn't */
    return write_fallback(j, out, cap, made) == HT_OK ? CV_OK : CV_FULL;
}

static void note_offsets(conversion *j, size_t pos, size_t opos)
{
    while (j->n_out_offsets < j->n_in_offsets && j->in_offsets[j->n_out_offsets] <= pos)
        j->out_offsets[j->n_out_offsets++] = (uint32_t)opos;
}

/* One character at in[pos]: CV_OK to go on, else why it stopped. */
static int convert_one(conversion *j, const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *pos,
                       size_t *opos, size_t *units_done)
{
    uint16_t units[8];
    size_t nu = 0, bytes = 0, eu, ep;
    codec_state after;
    int st = decode_one(j->src, j->sst, in + *pos, n - *pos, units, &nu, &bytes, &after);
    if (st == HT_UNSUPPORTED)
        return CV_UNSUPPORTED;
    if (st == HT_INCOMPLETE && !j->final)
        return CV_PARTIAL;
    if (st != HT_OK) {
        if (!j->fallbacks)
            return CV_MALFORMED;
        if (write_fallback(j, out + *opos, cap - *opos, &ep) != HT_OK)
            return CV_FULL;
        *opos += ep;
        *pos += 1;
        *units_done += 1;
        return CV_OK;
    }
    codec_state t = *j->dst_st;
    st = encode(j->dst, &t, units, nu, &eu, out + *opos, cap - *opos, &ep);
    if (st == HT_UNSUPPORTED)
        return CV_UNSUPPORTED;
    if (st == HT_FULL)
        return CV_FULL;
    size_t took = bytes;
    if (st != HT_OK) {
        if (!j->fallbacks)
            return CV_UNMAPPABLE;
        int r = unmappable(j, in, n, *pos, units, nu, bytes, out + *opos, cap - *opos, &took, &ep);
        if (r != CV_OK)
            return r;
        if (took > n - *pos)
            took = n - *pos;
        if (took != bytes) {
            /* The handler took more: the source's state after it. */
            uint16_t scratch[64];
            after = *j->sst;
            for (size_t done = 0; done < took;) {
                size_t u2, k2;
                int s2 = decode(j->src, &after, in + *pos + done, took - done, &u2, scratch, 64, &k2);
                done += u2;
                if (s2 != HT_FULL || !u2)
                    break;
            }
        }
    } else {
        *j->dst_st = t;
    }
    *j->sst = after;
    *opos += ep;
    *pos += took;
    *units_done += nu ? nu : 1;
    return CV_OK;
}

/* Convert in[0, n) into out[0, cap): j->used and j->produced say how far
 * it got; the result says why it stopped.  The states move on with it. */
static int convert(conversion *j, const uint8_t *in, size_t n, uint8_t *out, size_t cap)
{
    codec_state own_s = { { 0 } }, own_d = { { 0 } };
    bool fresh_s = !j->sst, fresh_d = !j->dst_st;
    if (fresh_s)
        j->sst = &own_s;
    if (fresh_d)
        j->dst_st = &own_d;
    size_t pos = 0, opos = 0;
    int result = CV_OK;
    bool slow = j->n_in_offsets > 0; /* offsets are found a character at a time */
    uint16_t *ubuf = NULL;
    while (pos < n) {
        size_t trouble = 0; /* UTF-16 units to go a character at a time */
        if (!slow) {
            size_t ucap = (n - pos) * 4 + 8, u, k, eu, ep;
            uint16_t *nb = bb_realloc(ubuf, ucap * sizeof *ubuf, BB_BYTES);
            if (!nb) {
                result = CV_FULL;
                break;
            }
            ubuf = nb;
            codec_state s1 = *j->sst, s2 = *j->dst_st;
            int st1 = decode(j->src, &s1, in + pos, n - pos, &u, ubuf, ucap, &k);
            if (st1 == HT_UNSUPPORTED) {
                result = CV_UNSUPPORTED;
                break;
            }
            int st2 = encode(j->dst, &s2, ubuf, k, &eu, out + opos, cap - opos, &ep);
            if (st2 == HT_UNSUPPORTED) {
                result = CV_UNSUPPORTED;
                break;
            }
            if (st2 == HT_OK && eu == k) {
                pos += u;
                opos += ep;
                *j->sst = s1;
                *j->dst_st = s2;
                if (st1 == HT_OK || st1 == HT_FULL)
                    continue;
                trouble = 1; /* the bad or cut-short character at pos */
            } else {
                trouble = eu + 1; /* through the one that stopped it */
            }
        }
        size_t done = 0;
        do {
            note_offsets(j, pos, opos);
            result = convert_one(j, in, n, out, cap, &pos, &opos, &done);
        } while (result == CV_OK && pos < n && (slow || done < trouble));
        if (result != CV_OK)
            break;
    }
    bb_free(ubuf);
    if (result == CV_OK)
        note_offsets(j, pos, opos);
    j->used = pos;
    j->produced = opos;
    if (fresh_s)
        j->sst = NULL;
    if (fresh_d)
        j->dst_st = NULL;
    return result;
}

/* The end of a text in a stateful encoding: its closing bytes (back to
 * ASCII) after what out has, if they fit; false if they don't. */
static bool finish_text(conversion *j, uint8_t *out, size_t cap)
{
    int sf = stateful(j->dst);
    if (!sf || !j->dst_st)
        return true;
    codec_state t = *j->dst_st;
    uint8_t b[8];
    size_t k = stateful_finish(sf, &t, b);
    if (j->produced + k > cap)
        return false;
    memcpy(out + j->produced, b, k);
    j->produced += k;
    *j->dst_st = t;
    return true;
}

/* Guest buffers: copied in, converted, the output copied back; with
 * finish, the text ended as the output encoding ends one. */
static int convert_guest(conversion *j, gaddr in, uint32_t n, gaddr out, uint32_t cap, const uint8_t *prefix,
                         size_t nprefix, bool finish)
{
    uint8_t *src = bb_malloc(nprefix + n + 1, BB_BYTES), *dst = bb_malloc((size_t)cap + 1, BB_BYTES);
    if (!src || !dst) {
        bb_free(src);
        bb_free(dst);
        j->used = j->produced = 0;
        return CV_FULL;
    }
    memcpy(src, prefix, nprefix);
    if (n)
        gget(src + nprefix, in, n);
    codec_state own_d = { { 0 } };
    bool fresh = !j->dst_st;
    if (fresh)
        j->dst_st = &own_d;
    int r = convert(j, src, nprefix + n, dst, cap);
    if (r == CV_OK && finish && !finish_text(j, dst, cap))
        r = CV_FULL;
    if (fresh)
        j->dst_st = NULL;
    if (j->produced)
        gput(out, dst, (uint32_t)j->produced);
    bb_free(src);
    bb_free(dst);
    return r;
}

/* ---------------------------------------------------------------------- */
/* Objects */

enum {
    TAG_TEC = 0x54454363,  /* 'TECc': a TECObjectRef */
    TAG_T2U = 0x54325563,  /* 'T2Uc': TextToUnicodeInfo */
    TAG_U2T = 0x55325463,  /* 'U2Tc': UnicodeToTextInfo */
    TAG_RUN = 0x55325272,  /* 'U2Rr': UnicodeToTextRunInfo */
    TAG_SNIFF = 0x54454373 /* 'TECs': TECSnifferObjectRef */
};
#define OBJ_TAG 0
#define OBJ_SRC 4          /* the source encoding */
#define OBJ_DST 8          /* the destination (the first of several) */
#define OBJ_OPTIONS 12
#define OBJ_NPEND 16       /* a character cut short: its bytes so far */
#define OBJ_PEND 17
#define OBJ_NENC 32        /* encodings for runs, one-to-many and sniffing */
#define OBJ_ENC 36
enum { MAX_PEND = 15, MAX_ENC = 64 };
/* After the encodings: the source's and the output's states (12 bytes
 * each, for the stateful encodings), the program's fallback handler (its
 * UPP, flags and infoPtr), and a plug-in's converter (its context record
 * and the plug-in).  An object made before these were kept (in a machine
 * resumed from an older snapshot) has none, and converts as then. */
#define EXTRA_SRC_STATE 0
#define EXTRA_DST_STATE 12
#define EXTRA_FALLBACK 24
#define EXTRA_FB_FLAGS 28
#define EXTRA_FB_INFO 32
#define EXTRA_PLUGIN_CTX 36
#define EXTRA_PLUGIN 40
#define EXTRA_CHAIN 44     /* a chained-through-Unicode converter's block, or 0 */
#define EXTRA_SIZE 48

/* A conversion between two encodings with no direct path (one of them a
 * plug-in's) is made of two child converters through Unicode.  Its block
 * holds them and the intermediate Unicode a full output buffer left over
 * for the next call. */
#define CH_A 0             /* child converter: the source to Unicode */
#define CH_B 4             /* child converter: Unicode to the destination */
#define CH_NPEND 8
#define CH_PEND 12
#define CH_MAXPEND 256
#define CH_SIZE (CH_PEND + CH_MAXPEND)

/* A sniffer object keeps, after its encodings, one of these records per
 * encoding, so a text may be sniffed in several calls: the decode state,
 * the running error and feature counts, and the bytes of a character cut
 * off at the end of a chunk.  An object made before this (an older
 * snapshot) has no room and sniffs each call afresh. */
#define SN_STATE 0         /* codec_state, 12 bytes */
#define SN_ERRS 12
#define SN_FEAT 16
#define SN_NPEND 20
#define SN_PEND 21         /* MAX_PEND bytes */
#define SN_CTX 40          /* the record's stride */

typedef struct {
    codec_state state;
    uint32_t errs, features;
    uint8_t npend;
    uint8_t pend[MAX_PEND];
} sniff_state;

static gaddr obj_new(uint32_t tag, uint32_t src, uint32_t dst, uint32_t nenc)
{
    if (nenc > MAX_ENC)
        nenc = MAX_ENC;
    int32_t extra = tag == TAG_SNIFF ? SN_CTX * (int32_t)nenc : EXTRA_SIZE;
    gaddr o = tb_NewPtr(OBJ_ENC + 4 * (int32_t)nenc + extra, false, true);
    if (!o)
        return 0;
    wr32(o + OBJ_TAG, tag);
    wr32(o + OBJ_SRC, src);
    wr32(o + OBJ_DST, dst);
    wr32(o + OBJ_NENC, nenc);
    return o;
}

static bool obj_is(gaddr o, uint32_t tag) { return o && o < 0xF0000000u && rd32(o + OBJ_TAG) == tag; }

static void obj_dispose(gaddr o)
{
    wr32(o + OBJ_TAG, 0);
    tb_DisposePtr(o);
}

static uint32_t obj_nenc(gaddr o)
{
    uint32_t n = rd32(o + OBJ_NENC);
    return n > MAX_ENC ? MAX_ENC : n;
}

/* The object's area after its encodings, or 0 when it has none. */
static gaddr obj_extra(gaddr o)
{
    uint32_t at = OBJ_ENC + 4 * obj_nenc(o);
    return (uint32_t)tb_GetPtrSize(o) >= at + EXTRA_SIZE ? o + at : 0;
}

static void load_state(gaddr o, unsigned which, codec_state *s)
{
    gaddr x = obj_extra(o);
    memset(s, 0, sizeof *s);
    if (!x)
        return;
    gaddr p = x + which;
    for (int i = 0; i < 4; i++)
        s->g[i] = rd8(p + (uint32_t)i);
    s->shift = rd8(p + 4);
    s->flags = rd8(p + 5);
    s->nbits = rd8(p + 6);
    s->bits = rd32(p + 8);
}

static void save_state(gaddr o, unsigned which, const codec_state *s)
{
    gaddr x = obj_extra(o);
    if (!x)
        return;
    gaddr p = x + which;
    for (int i = 0; i < 4; i++)
        wr8(p + (uint32_t)i, s->g[i]);
    wr8(p + 4, s->shift);
    wr8(p + 5, s->flags);
    wr8(p + 6, s->nbits);
    wr8(p + 7, 0);
    wr32(p + 8, s->bits);
}

/* Both states back to the start of a text. */
static void reset_states(gaddr o)
{
    codec_state z = { { 0 } };
    save_state(o, EXTRA_SRC_STATE, &z);
    save_state(o, EXTRA_DST_STATE, &z);
}

/* A sniffer object's per-encoding context area (one SN_CTX record each),
 * or 0 for an older object with no room. */
static gaddr sniff_ctx_base(gaddr o)
{
    uint32_t nenc = obj_nenc(o), at = OBJ_ENC + 4 * nenc;
    return nenc && (uint32_t)tb_GetPtrSize(o) >= at + SN_CTX * nenc ? o + at : 0;
}

static void load_sniff(gaddr o, uint32_t i, sniff_state *s)
{
    memset(s, 0, sizeof *s);
    gaddr base = sniff_ctx_base(o);
    if (!base)
        return;
    gaddr p = base + i * SN_CTX;
    for (int k = 0; k < 4; k++)
        s->state.g[k] = rd8(p + SN_STATE + (uint32_t)k);
    s->state.shift = rd8(p + SN_STATE + 4);
    s->state.flags = rd8(p + SN_STATE + 5);
    s->state.nbits = rd8(p + SN_STATE + 6);
    s->state.bits = rd32(p + SN_STATE + 8);
    s->errs = rd32(p + SN_ERRS);
    s->features = rd32(p + SN_FEAT);
    s->npend = rd8(p + SN_NPEND);
    if (s->npend > MAX_PEND)
        s->npend = 0;
    gget(s->pend, p + SN_PEND, s->npend);
}

static void save_sniff(gaddr o, uint32_t i, const sniff_state *s)
{
    gaddr base = sniff_ctx_base(o);
    if (!base)
        return;
    gaddr p = base + i * SN_CTX;
    for (int k = 0; k < 4; k++)
        wr8(p + SN_STATE + (uint32_t)k, s->state.g[k]);
    wr8(p + SN_STATE + 4, s->state.shift);
    wr8(p + SN_STATE + 5, s->state.flags);
    wr8(p + SN_STATE + 6, s->state.nbits);
    wr8(p + SN_STATE + 7, 0);
    wr32(p + SN_STATE + 8, s->state.bits);
    wr32(p + SN_ERRS, s->errs);
    wr32(p + SN_FEAT, s->features);
    wr8(p + SN_NPEND, s->npend);
    gput(p + SN_PEND, s->pend, s->npend <= MAX_PEND ? s->npend : 0);
}

static uint32_t mac_encoding_for_script(int16_t script) { return (uint32_t)(uint16_t)script; }

/* ---------------------------------------------------------------------- */
/* TextCommon */

/* CreateTextEncoding(base, variant, format) */
static void tc_CreateTextEncoding(ppc_cpu *c) { RETURN(te_make(R(0), R(1), R(2))); }
static void tc_GetTextEncodingBase(ppc_cpu *c) { RETURN(te_base(R(0))); }
static void tc_GetTextEncodingVariant(ppc_cpu *c) { RETURN(R(0) >> 16 & 0x3FF); }
static void tc_GetTextEncodingFormat(ppc_cpu *c) { RETURN(te_format(R(0))); }

/* ResolveDefaultTextEncoding(encoding): Unicode's default is 2.0. */
static void tc_ResolveDefaultTextEncoding(ppc_cpu *c)
{
    uint32_t e = R(0);
    if (te_base(e) == kTextEncodingUnicodeDefault)
        e = (e & ~0xFFFFu) | kTextEncodingUnicodeV2_0;
    RETURN(e);
}

static bool pstr_is(gaddr p, const char *s)
{
    size_t n = strlen(s);
    if (!p || rd8(p) != n)
        return false;
    for (size_t i = 0; i < n; i++) {
        uint8_t a = rd8(p + 1 + (gaddr)i), b = (uint8_t)s[i];
        if ((a | 0x20) != (b | 0x20))
            return false;
    }
    return true;
}

static void pstr_put(gaddr p, const char *s)
{
    size_t n = strlen(s) > 255 ? 255 : strlen(s);
    wr8(p, (uint8_t)n);
    gput(p + 1, s, (uint32_t)n);
}

/* Languages and regions that have encodings (or scripts) of their own. */
static const struct {
    int16_t lang;
    uint16_t encoding;
} lang_encodings[] = {
    { 17, 35 }, { 15, 37 }, { 18, 36 }, { 37, 38 }, { 31, 0x8C }, { 45, 0x98 },  /* Turkish, Icelandic, Croatian, Romanian, Farsi, Ukrainian */
    { 11, 1 }, { 19, 2 }, { 23, 3 }, { 12, 4 }, { 10, 5 }, { 14, 6 }, { 32, 7 }, { 22, 21 }, { 33, 25 },
    { 25, 29 }, { 26, 29 }, { 27, 29 }, { 28, 29 }, { 24, 29 }, { 38, 29 }, { 39, 29 }, /* Central European */
    { 21, 9 }, { 75, 9 },  /* Hindi, Marathi: Devanagari */
    { 30, 30 },            /* Vietnamese */
};
static const struct {
    int16_t region;
    int16_t lang;
} region_langs[] = {
    { 24, 17 }, { 21, 15 }, { 68, 18 }, { 39, 37 }, { 48, 31 }, { 62, 45 }, { 14, 11 }, { 53, 19 }, { 51, 23 },
    { 16, 12 }, { 13, 10 }, { 20, 14 }, { 49, 32 }, { 54, 22 }, { 52, 33 },
};

static int32_t encoding_for_lang(int16_t lang)
{
    for (unsigned i = 0; i < sizeof lang_encodings / sizeof lang_encodings[0]; i++)
        if (lang_encodings[i].lang == lang)
            return lang_encodings[i].encoding;
    return -1;
}

/* UpgradeScriptInfoToTextEncoding(script, language, region, fontName, *encoding) */
static void tc_UpgradeScriptInfoToTextEncoding(ppc_cpu *c)
{
    int16_t script = (int16_t)R(0), lang = (int16_t)R(1), region = (int16_t)R(2);
    gaddr font = R(3), out = R(4);
    if (!out)
        RETURN(paramErr);
    int32_t e = -1;
    if (pstr_is(font, "Symbol"))
        e = kTextEncodingMacSymbol;
    else if (pstr_is(font, "Zapf Dingbats"))
        e = kTextEncodingMacDingbats;
    if (e < 0 && lang == kTextLanguageDontCare && region != kTextRegionDontCare)
        for (unsigned i = 0; i < sizeof region_langs / sizeof region_langs[0]; i++)
            if (region_langs[i].region == region)
                lang = region_langs[i].lang;
    if (e < 0 && script == kTextScriptDontCare) {
        e = lang == kTextLanguageDontCare ? -1 : encoding_for_lang(lang);
        if (e < 0)
            e = kTextEncodingMacRoman; /* the system script's */
    }
    if (e < 0) {
        if (script < 0 || script > 32)
            RETURN(paramErr);
        e = (int32_t)mac_encoding_for_script(script);
        /* The languages with encodings of their own in a script. */
        int32_t le = lang == kTextLanguageDontCare ? -1 : encoding_for_lang(lang);
        if ((script == 0 && (le == 35 || le == 36 || le == 37 || le == 38)) || (script == 4 && le == 0x8C) ||
            (script == 7 && le == 0x98))
            e = le;
    }
    wr32(out, (uint32_t)e);
    RETURN(noErr);
}

/* RevertTextEncodingToScriptInfo(encoding, *script, *language, fontName) */
static void tc_RevertTextEncodingToScriptInfo(ppc_cpu *c)
{
    uint32_t base = te_base(R(0));
    gaddr script = R(1), lang = R(2), font = R(3);
    int16_t s, l = kTextLanguageDontCare;
    const char *fname = "";
    if (base <= 32) {
        s = (int16_t)base;
    } else if (base >= 33 && base <= 41) {
        static const int16_t langs[] = { -128, -128, 17, 18, 15, 37, -128, -128, -128 };
        s = 0;
        l = langs[base - 33];
        fname = base == 33 ? "Symbol" : base == 34 ? "Zapf Dingbats" : "";
    } else if (base == 0x8C) {
        s = 4, l = 31;
    } else if (base == 0x98) {
        s = 7, l = 45;
    } else {
        RETURN(kTextUnsupportedEncodingErr);
    }
    if (script)
        wr16(script, (uint16_t)s);
    if (lang)
        wr16(lang, (uint16_t)l);
    if (font)
        pstr_put(font, fname);
    RETURN(noErr);
}

/* GetTextEncodingFromScriptInfo(script, language, region, *encoding) */
static void tc_GetTextEncodingFromScriptInfo(ppc_cpu *c)
{
    R(4) = R(3);
    R(3) = 0;
    tc_UpgradeScriptInfoToTextEncoding(c);
}

/* GetScriptInfoFromTextEncoding(encoding, *script, *language) */
static void tc_GetScriptInfoFromTextEncoding(ppc_cpu *c)
{
    R(3) = 0;
    tc_RevertTextEncodingToScriptInfo(c);
}

/* The Mac OS encoding nearest each other one, by base. */
static const struct {
    uint16_t lo, hi, mac;
} nearest[] = {
    { 0x0100, 0x01FF, 0 }, { 0x0201, 0x0201, 0 }, { 0x0202, 0x0202, 29 }, { 0x0203, 0x0203, 0 },
    { 0x0204, 0x0204, 29 }, { 0x0205, 0x0205, 7 }, { 0x0206, 0x0206, 4 }, { 0x0207, 0x0207, 6 },
    { 0x0208, 0x0208, 5 }, { 0x0209, 0x0209, 35 }, { 0x020A, 0x0210, 0 },
    { 0x0400, 0x0404, 0 }, { 0x0405, 0x0405, 6 }, { 0x0406, 0x0406, 29 }, { 0x0410, 0x0410, 0 },
    { 0x0411, 0x0411, 6 }, { 0x0412, 0x0412, 29 }, { 0x0413, 0x0413, 7 }, { 0x0414, 0x0414, 35 },
    { 0x0415, 0x0416, 0 }, { 0x0417, 0x0417, 5 }, { 0x0418, 0x0418, 0 }, { 0x0419, 0x0419, 4 },
    { 0x041A, 0x041A, 0 }, { 0x041B, 0x041B, 7 }, { 0x041C, 0x041C, 6 }, { 0x041D, 0x041D, 21 },
    { 0x0420, 0x0420, 1 }, { 0x0421, 0x0421, 25 }, { 0x0422, 0x0422, 3 }, { 0x0423, 0x0423, 2 },
    { 0x0500, 0x0500, 0 }, { 0x0501, 0x0501, 29 }, { 0x0502, 0x0502, 7 }, { 0x0503, 0x0503, 6 },
    { 0x0504, 0x0504, 35 }, { 0x0505, 0x0505, 5 }, { 0x0506, 0x0506, 4 }, { 0x0507, 0x0507, 29 },
    { 0x0508, 0x0508, 30 }, { 0x0510, 0x0510, 3 },
    { 0x0600, 0x0601, 0 }, { 0x0620, 0x062F, 1 }, { 0x0630, 0x063F, 25 }, { 0x0640, 0x064F, 3 },
    { 0x0650, 0x065F, 2 }, { 0x0820, 0x082F, 1 }, { 0x0830, 0x083F, 25 }, { 0x0840, 0x084F, 3 },
    { 0x0920, 0x0920, 1 }, { 0x0930, 0x0930, 25 }, { 0x0931, 0x0931, 2 }, { 0x0940, 0x0940, 3 },
    { 0x0A01, 0x0A01, 1 }, { 0x0A02, 0x0A02, 7 }, { 0x0A03, 0x0A03, 2 }, { 0x0A04, 0x0A04, 0 },
    { 0x0A05, 0x0A05, 25 }, { 0x0A06, 0x0A06, 2 }, { 0x0A07, 0x0A07, 30 }, { 0x0A08, 0x0A08, 7 },
    { 0x0A09, 0x0A09, 2 }, { 0x0B01, 0x0B01, 0 }, { 0x0B02, 0x0B02, 1 }, { 0x0C01, 0x0C02, 0 },
};

/* NearestMacTextEncodings(generalEncoding, *bestMacEncoding, *alternateMacEncoding) */
static void tc_NearestMacTextEncodings(ppc_cpu *c)
{
    uint32_t base = te_base(R(0));
    int32_t mac = base <= 0xFF ? (int32_t)base : -1;
    for (unsigned i = 0; mac < 0 && i < sizeof nearest / sizeof nearest[0]; i++)
        if (base >= nearest[i].lo && base <= nearest[i].hi)
            mac = nearest[i].mac;
    if (mac < 0)
        RETURN(kTextUnsupportedEncodingErr);
    if (R(1))
        wr32(R(1), base <= 0xFF ? R(0) : (uint32_t)mac);
    if (R(2))
        wr32(R(2), kTextEncodingMacRoman);
    RETURN(noErr);
}

/* Names, for GetTextEncodingName and the Internet's charsets. */
static const struct {
    uint16_t base;
    const char *name;
} encoding_names[] = {
    { 0, "Mac OS Roman" }, { 1, "Mac OS Japanese" }, { 2, "Mac OS Traditional Chinese" }, { 3, "Mac OS Korean" },
    { 4, "Mac OS Arabic" }, { 5, "Mac OS Hebrew" }, { 6, "Mac OS Greek" }, { 7, "Mac OS Cyrillic" },
    { 9, "Mac OS Devanagari" }, { 10, "Mac OS Gurmukhi" }, { 11, "Mac OS Gujarati" }, { 21, "Mac OS Thai" },
    { 25, "Mac OS Simplified Chinese" }, { 29, "Mac OS Central European" }, { 30, "Mac OS Vietnamese" },
    { 33, "Mac OS Symbol" }, { 34, "Mac OS Dingbats" }, { 35, "Mac OS Turkish" }, { 36, "Mac OS Croatian" },
    { 37, "Mac OS Icelandic" }, { 38, "Mac OS Romanian" }, { 0x8C, "Mac OS Farsi" }, { 0x98, "Mac OS Ukrainian" },
    { 0x100, "Unicode" },
    { 0x201, "ISO Latin 1" }, { 0x202, "ISO Latin 2" }, { 0x203, "ISO Latin 3" }, { 0x204, "ISO Latin 4" },
    { 0x205, "ISO Cyrillic" }, { 0x206, "ISO Arabic" }, { 0x207, "ISO Greek" }, { 0x208, "ISO Hebrew" },
    { 0x209, "ISO Latin 5" }, { 0x20A, "ISO Latin 6" }, { 0x20D, "ISO Latin 7" }, { 0x20E, "ISO Latin 8" },
    { 0x20F, "ISO Latin 9" }, { 0x400, "DOS Latin US" }, { 0x410, "DOS Latin 1" }, { 0x41B, "DOS Russian" },
    { 0x420, "DOS Japanese" }, { 0x421, "DOS Simplified Chinese" }, { 0x422, "DOS Korean" },
    { 0x423, "DOS Traditional Chinese" },
    { 0x500, "Windows Latin 1" }, { 0x501, "Windows Latin 2" }, { 0x502, "Windows Cyrillic" },
    { 0x503, "Windows Greek" }, { 0x504, "Windows Latin 5" }, { 0x505, "Windows Hebrew" },
    { 0x506, "Windows Arabic" }, { 0x507, "Windows Baltic" }, { 0x508, "Windows Vietnamese" },
    { 0x600, "ASCII" }, { 0x820, "ISO-2022-JP" }, { 0x821, "ISO-2022-JP-2" }, { 0x823, "ISO-2022-JP-3" },
    { 0x830, "ISO-2022-CN" }, { 0x831, "ISO-2022-CN-EXT" },
    { 0x840, "ISO-2022-KR" }, { 0x920, "EUC-JP" }, { 0x930, "EUC-CN" }, { 0x931, "EUC-TW" }, { 0x940, "EUC-KR" },
    { 0xA01, "Shift-JIS" }, { 0xA02, "KOI8-R" }, { 0xA03, "Big-5" }, { 0xA05, "HZ" }, { 0xA08, "KOI8-U" },
};

/* GetTextEncodingName(encoding, selector, preferredRegion, preferredEncoding, bufLen, *nameLength,
 *                     *actualRegion, *actualEncoding, name): in Mac OS Roman, U.S. English. */
static void tc_GetTextEncodingName(ppc_cpu *c)
{
    uint32_t e = R(0), sel = R(1), buflen = R(4);
    gaddr namelen = R(5), region = R(6), actual = R(7), out = arg(c, 8);
    const char *name = NULL;
    static const char *const formats[] = { "UTF-16", "UTF-7", "UTF-8", "UTF-32", "UTF-16BE", "UTF-16LE",
                                           "UTF-32BE", "UTF-32LE" };
    if (sel == 3) { /* kTextEncodingFormatName */
        if (is_unicode(e) && te_format(e) < 8)
            name = formats[te_format(e)];
    } else if (sel == 2) { /* kTextEncodingVariantName */
        name = "";
    } else {
        uint32_t base = is_unicode(e) ? 0x100 : te_base(e);
        for (unsigned i = 0; i < sizeof encoding_names / sizeof encoding_names[0]; i++)
            if (encoding_names[i].base == base)
                name = encoding_names[i].name;
    }
    if (!name)
        RETURN(kTECItemUnavailableErr);
    char full[64];
    if (sel == 0 && is_unicode(e) && te_format(e) < 8) /* kTextEncodingFullName */
        snprintf(full, sizeof full, "Unicode (%s)", formats[te_format(e)]);
    else
        snprintf(full, sizeof full, "%s", name);
    size_t n = strlen(full);
    if (out)
        gput(out, full, (uint32_t)(n < buflen ? n : buflen));
    if (namelen)
        wr32(namelen, (uint32_t)n);
    if (region)
        wr16(region, 0); /* verUS */
    if (actual)
        wr32(actual, kTextEncodingMacRoman);
    RETURN(n > buflen ? kTECArrayFullErr : noErr);
}

/* TECGetInfo(*tecInfo): a new handle, TEC 1.3.1's (the caller disposes of it). */
static void tc_TECGetInfo(ppc_cpu *c)
{
    gaddr h = tb_NewHandle(84, false, true);
    if (!h)
        RETURN(memFullErr);
    gaddr p = rd32(h);
    wr16(p + 0, 2);       /* kTECInfoCurrentFormat */
    wr16(p + 2, 0x0131);  /* tecVersion */
    wr32(p + 4, 0);
    wr32(p + 8, 0x0F);    /* the Unicode Converter's fixes through 1.3 */
    wr32(p + 12, 0);
    pstr_put(p + 16, "Text Encodings");
    pstr_put(p + 48, "Text Encoding Converter");
    wr16(p + 80, 0x0131);
    wr16(p + 82, 0x0131);
    if (R(0))
        wr32(R(0), h);
    RETURN(noErr);
}

/* ---------------------------------------------------------------------- */
/* UnicodeConverter */

/* A UnicodeMapping: unicodeEncoding, otherEncoding, mappingVersion. */
static void create_info(ppc_cpu *c, uint32_t tag, uint32_t unicode, uint32_t other, gaddr out)
{
    if (!out)
        RETURN(paramErr);
    wr32(out, 0);
    if (!is_unicode(unicode) || !supported(unicode) || !supported(other))
        RETURN(kTextUnsupportedEncodingErr);
    gaddr o = tag == TAG_T2U ? obj_new(tag, other, unicode, 0) : obj_new(tag, unicode, other, 0);
    if (!o)
        RETURN(memFullErr);
    wr32(out, o);
    RETURN(noErr);
}

/* CreateTextToUnicodeInfo(mapping, *info) */
static void uc_CreateTextToUnicodeInfo(ppc_cpu *c)
{
    gaddr m = R(0);
    if (!m)
        RETURN(paramErr);
    create_info(c, TAG_T2U, rd32(m), rd32(m + 4), R(1));
}

static void uc_CreateTextToUnicodeInfoByEncoding(ppc_cpu *c) { create_info(c, TAG_T2U, utf16(), R(0), R(1)); }

static void uc_CreateUnicodeToTextInfo(ppc_cpu *c)
{
    gaddr m = R(0);
    if (!m)
        RETURN(paramErr);
    create_info(c, TAG_U2T, rd32(m), rd32(m + 4), R(1));
}

static void uc_CreateUnicodeToTextInfoByEncoding(ppc_cpu *c) { create_info(c, TAG_U2T, utf16(), R(0), R(1)); }

/* Run infos: the encodings, from mappings (12 bytes each, the other
 * encoding at 4), encodings or script codes; none means the system's. */
static void create_run_info(ppc_cpu *c, uint32_t n, gaddr list, int kind, gaddr out)
{
    if (!out)
        RETURN(paramErr);
    wr32(out, 0);
    if (n > MAX_ENC)
        n = MAX_ENC;
    gaddr o = obj_new(TAG_RUN, utf16(), kTextEncodingMacRoman, n ? n : 1);
    if (!o)
        RETURN(memFullErr);
    for (uint32_t i = 0; i < n && list; i++) {
        uint32_t e = kind == 0 ? rd32(list + 12 * i + 4)
                   : kind == 1 ? rd32(list + 4 * i)
                               : mac_encoding_for_script((int16_t)rd16(list + 2 * i));
        if (kind == 0 && i == 0)
            wr32(o + OBJ_SRC, rd32(list));
        if (!supported(e)) {
            obj_dispose(o);
            RETURN(kTextUnsupportedEncodingErr);
        }
        wr32(o + OBJ_ENC + 4 * i, e);
    }
    if (!n || !list) {
        wr32(o + OBJ_NENC, 1);
        wr32(o + OBJ_ENC, kTextEncodingMacRoman);
    }
    wr32(out, o);
    RETURN(noErr);
}

static void uc_CreateUnicodeToTextRunInfo(ppc_cpu *c) { create_run_info(c, R(0), R(1), 0, R(2)); }
static void uc_CreateUnicodeToTextRunInfoByEncoding(ppc_cpu *c) { create_run_info(c, R(0), R(1), 1, R(2)); }
static void uc_CreateUnicodeToTextRunInfoByScriptCode(ppc_cpu *c) { create_run_info(c, R(0), R(1), 2, R(2)); }

/* Dispose...Info(*info): the info, and the reference cleared. */
static void dispose_info(ppc_cpu *c, uint32_t tag)
{
    gaddr p = R(0);
    if (!p || !obj_is(rd32(p), tag))
        RETURN(paramErr);
    obj_dispose(rd32(p));
    wr32(p, 0);
    RETURN(noErr);
}

static void uc_DisposeTextToUnicodeInfo(ppc_cpu *c) { dispose_info(c, TAG_T2U); }
static void uc_DisposeUnicodeToTextInfo(ppc_cpu *c) { dispose_info(c, TAG_U2T); }
static void uc_DisposeUnicodeToTextRunInfo(ppc_cpu *c) { dispose_info(c, TAG_RUN); }

/* Change...Info(info, mapping) */
static void change_info(ppc_cpu *c, uint32_t tag)
{
    gaddr o = R(0), m = R(1);
    if (!obj_is(o, tag) || !m)
        RETURN(paramErr);
    uint32_t unicode = rd32(m), other = rd32(m + 4);
    if (!is_unicode(unicode) || !supported(unicode) || !supported(other))
        RETURN(kTextUnsupportedEncodingErr);
    wr32(o + OBJ_SRC, tag == TAG_T2U ? other : unicode);
    wr32(o + OBJ_DST, tag == TAG_T2U ? unicode : other);
    wr8(o + OBJ_NPEND, 0);
    reset_states(o);
    RETURN(noErr);
}

static void uc_ChangeTextToUnicodeInfo(ppc_cpu *c) { change_info(c, TAG_T2U); }
static void uc_ChangeUnicodeToTextInfo(ppc_cpu *c) { change_info(c, TAG_U2T); }

static void uc_ResetInfo(ppc_cpu *c)
{
    gaddr o = R(0);
    if (!obj_is(o, TAG_T2U) && !obj_is(o, TAG_U2T) && !obj_is(o, TAG_RUN))
        RETURN(paramErr);
    wr8(o + OBJ_NPEND, 0);
    reset_states(o);
    RETURN(noErr);
}

/* Offsets wanted in the output: the guest's array read in. */
static uint32_t *read_offsets(gaddr a, uint32_t n)
{
    if (!a || !n)
        return NULL;
    uint32_t *v = bb_malloc(n * sizeof *v, BB_BYTES);
    for (uint32_t i = 0; v && i < n; i++)
        v[i] = rd32(a + 4 * i);
    return v;
}

/* The status a Unicode Converter call returns for a conversion. */
static int32_t uc_status(int r, const conversion *j)
{
    switch (r) {
    case CV_FULL: return kTECOutputBufferFullStatus;
    case CV_PARTIAL: return kTECPartialCharErr;
    case CV_MALFORMED: return kTextMalformedInputErr;
    case CV_UNMAPPABLE: return kTECUnmappableElementErr;
    case CV_UNSUPPORTED: return kTextUnsupportedEncodingErr;
    default: return j->fell_back ? kTECUsedFallbacksStatus : noErr;
    }
}

/* A program's fallback handler, called for the Unicode Converter: the
 * source in place when it is UTF-16 in the guest's order, else the
 * character alone; the output in a block of ours, copied after. */
typedef struct {
    gaddr upp, info;
    gaddr src;            /* the guest's source, in place, or 0 */
    uint32_t unicode, other;
} uc_hook;

static int32_t uc_call_fallback(void *ctx, const uint8_t *in, size_t n, size_t pos, const uint16_t *units,
                                size_t nu, size_t bytes, uint8_t *out, size_t cap, size_t *took, size_t *made)
{
    (void)in;
    const uc_hook *h = ctx;
    uint32_t ocap = cap > 4096 ? 4096 : (uint32_t)cap;
    gaddr words = tb_NewPtr(20, false, true), tmp_out = tb_NewPtr(ocap ? (int32_t)ocap : 1, false, true);
    gaddr tmp_in = h->src ? 0 : tb_NewPtr(2 * (int32_t)nu + 2, false, true);
    int32_t r = memFullErr;
    if (words && tmp_out && (h->src || tmp_in)) {
        gaddr srcp = h->src ? h->src + (gaddr)pos : tmp_in;
        uint32_t srclen = h->src ? (uint32_t)(n - pos) : 2 * (uint32_t)nu;
        for (size_t i = 0; !h->src && i < nu; i++)
            wr16(tmp_in + 2 * (gaddr)i, units[i]);
        gaddr mapping = words + 8;
        wr32(mapping, h->unicode);
        wr32(mapping + 4, h->other);
        wr32(mapping + 8, 0xFFFFFFFFu); /* kUnicodeUseLatestMapping */
        LOGF(LOG_TRAPS, "Unicode Converter: the program's fallback handler %08X for U+%04X\n", h->upp, units[0]);
        r = (int32_t)aem_call_proc(h->upp, 0x003FFFF0u, /* uppUnicodeToTextFallbackProcInfo */
                                   (uint32_t[]){ srcp, srclen, words, tmp_out, ocap, words + 4, h->info, mapping },
                                   8);
        size_t t = rd32(words), m = rd32(words + 4);
        if (m > ocap)
            m = ocap;
        if (r == noErr || r == kTECUsedFallbacksStatus) {
            gget(out, tmp_out, (uint32_t)m);
            *made = m;
            *took = h->src ? t : bytes;
        }
    }
    if (words)
        tb_DisposePtr(words);
    if (tmp_out)
        tb_DisposePtr(tmp_out);
    if (tmp_in)
        tb_DisposePtr(tmp_in);
    return r;
}

/* The handler an info has, set up for a conversion from guest text at src. */
static void uc_attach_fallback(gaddr o, conversion *j, uc_hook *h, gaddr src)
{
    gaddr x = obj_extra(o);
    if (!x || !rd32(x + EXTRA_FALLBACK))
        return;
    uint32_t f = te_format(j->src);
    *h = (uc_hook){ .upp = rd32(x + EXTRA_FALLBACK), .info = rd32(x + EXTRA_FB_INFO),
                    .src = src && (f == kUnicodeUTF16Format || f == kUnicodeUTF16BEFormat) ? src : 0,
                    .unicode = j->src, .other = j->dst };
    j->custom = uc_call_fallback;
    j->custom_ctx = h;
    j->sequence = (int)(rd32(x + EXTRA_FB_FLAGS) & 3);
}

/* The calls' common part: info, length, source, flags, offsetCount, offsets, *oOffsetCount,
 * oOffsets, outLen, *read, *outLength, output. */
static void uc_convert(ppc_cpu *c, uint32_t tag)
{
    gaddr o = arg(c, 0), src = arg(c, 2), in_off = arg(c, 5), n_out_off = arg(c, 6), out_off = arg(c, 7);
    uint32_t len = arg(c, 1), flags = arg(c, 3), n_in_off = arg(c, 4), cap = arg(c, 8);
    gaddr read = arg(c, 9), outlen = arg(c, 10), out = arg(c, 11);
    if (!obj_is(o, tag))
        RETURN(paramErr);
    conversion j = { .src = rd32(o + OBJ_SRC), .dst = rd32(o + OBJ_DST),
                     .fallbacks = (flags & kUnicodeUseFallbacksMask) != 0, .final = false };
    /* The stateful encodings' states: kept from the last call with
     * kUnicodeKeepInfoMask, else a new text; and without
     * kUnicodeStringUnterminatedMask the text ends here. */
    codec_state ss, ds;
    if (flags & kUnicodeKeepInfoMask) {
        load_state(o, EXTRA_SRC_STATE, &ss);
        load_state(o, EXTRA_DST_STATE, &ds);
    } else {
        memset(&ss, 0, sizeof ss);
        memset(&ds, 0, sizeof ds);
    }
    j.sst = &ss;
    j.dst_st = &ds;
    uc_hook hook;
    if (tag == TAG_U2T)
        uc_attach_fallback(o, &j, &hook, src);
    uint32_t *want = out_off && n_out_off ? read_offsets(in_off, n_in_off) : NULL;
    uint32_t *found = want ? bb_calloc(n_in_off, sizeof *found, BB_BYTES) : NULL;
    if (want && found) {
        j.in_offsets = want;
        j.n_in_offsets = n_in_off;
        j.out_offsets = found;
    }
    int r = convert_guest(&j, src, len, out, cap, NULL, 0, !(flags & kUnicodeStringUnterminatedMask));
    save_state(o, EXTRA_SRC_STATE, &ss);
    save_state(o, EXTRA_DST_STATE, &ds);
    if (read)
        wr32(read, (uint32_t)j.used);
    if (outlen)
        wr32(outlen, (uint32_t)j.produced);
    if (n_out_off)
        wr32(n_out_off, (uint32_t)j.n_out_offsets);
    for (size_t i = 0; found && i < j.n_out_offsets; i++)
        wr32(out_off + 4 * (gaddr)i, found[i]);
    bb_free(want);
    bb_free(found);
    RETURN(uc_status(r, &j));
}

static void uc_ConvertFromTextToUnicode(ppc_cpu *c) { uc_convert(c, TAG_T2U); }
static void uc_ConvertFromUnicodeToText(ppc_cpu *c) { uc_convert(c, TAG_U2T); }

/* Whether a character can be made in e: its bytes, or 0. */
static size_t encode_char(uint32_t e, const uint16_t *units, size_t nu, uint8_t *out, size_t cap, int *st)
{
    size_t u, p;
    *st = encode(e, NULL, units, nu, &u, out, cap, &p);
    return *st == HT_OK ? p : 0;
}

/* Text in several encodings: each character in the first of encs that has
 * it (the current one first, keeping the same encoding), runs recorded
 * as TextEncodingRuns (offset, encoding) in runs. */
typedef struct {
    conversion j;      /* src, fallbacks; used and produced */
    const uint32_t *encs;
    uint32_t nencs;
    bool keep_same;
    uint32_t current;  /* the run's encoding, or ~0 */
    gaddr runs;
    uint32_t max_runs, nruns;
    bool scripts;      /* ScriptCodeRuns (offset, a 2-byte script) */
} run_conversion;

static int convert_runs(run_conversion *rc, const uint8_t *in, size_t n, uint8_t *out, size_t cap)
{
    size_t pos = 0, opos = 0;
    int result = CV_OK;
    while (pos < n) {
        uint16_t units[8];
        size_t nu, bytes, len = 0;
        codec_state after;
        int st = decode_one(rc->j.src, rc->j.sst, in + pos, n - pos, units, &nu, &bytes, &after);
        if (st == HT_UNSUPPORTED) {
            result = CV_UNSUPPORTED;
            break;
        }
        if (st == HT_OK && rc->j.sst)
            *rc->j.sst = after;
        if (st == HT_OK && !nu) {
            pos += bytes; /* a shift alone */
            continue;
        }
        if (st == HT_INCOMPLETE && !rc->j.final) {
            result = CV_PARTIAL;
            break;
        }
        uint8_t tmp[32];
        uint32_t enc = rc->current;
        bool found = false;
        if (st == HT_OK) {
            int est;
            if (rc->keep_same && enc != ~0u && (len = encode_char(enc, units, nu, tmp, sizeof tmp, &est)) > 0)
                found = true;
            for (uint32_t i = 0; !found && i < rc->nencs; i++)
                if ((len = encode_char(rc->encs[i], units, nu, tmp, sizeof tmp, &est)) > 0) {
                    enc = rc->encs[i];
                    found = true;
                }
        } else {
            bytes = 1;
        }
        if (!found) {
            if (!rc->j.fallbacks) {
                result = st == HT_OK ? CV_UNMAPPABLE : CV_MALFORMED;
                break;
            }
            if (enc == ~0u)
                enc = rc->encs[0];
            rc->j.fell_back = true;
            len = 0;
            if (st == HT_OK) {
                /* The program's handler first (unless ours is to be), in
                 * the run's encoding; then an approximation in any. */
                conversion *j = &rc->j;
                bool custom = j->custom && j->sequence != kUnicodeFallbackDefaultOnly;
                bool def = j->sequence != kUnicodeFallbackCustomOnly || !j->custom;
                for (int pass = 0; pass < 2 && !len; pass++) {
                    bool try_custom = (pass == 0) == (j->sequence == kUnicodeFallbackCustomOnly ||
                                                      j->sequence == kUnicodeFallbackCustomFirst);
                    if (try_custom && custom) {
                        size_t took = 0, made = 0;
                        j->dst = enc;
                        int32_t r = j->custom(j->custom_ctx, in, n, pos, units, nu, bytes, tmp, sizeof tmp, &took,
                                              &made);
                        if ((r == noErr || r == kTECUsedFallbacksStatus) && made) {
                            len = made;
                            bytes = took > bytes && took <= n - pos ? took : bytes;
                        }
                    } else if (!try_custom && def) {
                        uint16_t a[32];
                        size_t na = approximate(units, nu, a, 32);
                        int est;
                        if (na && (len = encode_char(enc, a, na, tmp, sizeof tmp, &est)) == 0)
                            for (uint32_t i = 0; !len && i < rc->nencs; i++)
                                if ((len = encode_char(rc->encs[i], a, na, tmp, sizeof tmp, &est)) > 0)
                                    enc = rc->encs[i];
                    }
                }
                if (!len && !def) {
                    result = CV_UNMAPPABLE;
                    break;
                }
            }
            if (!len) {
                uint16_t q = '?';
                int est;
                len = encode_char(enc, &q, 1, tmp, sizeof tmp, &est);
            }
        }
        if (opos + len > cap) {
            result = CV_FULL;
            break;
        }
        if (enc != rc->current) {
            if (rc->nruns >= rc->max_runs) {
                result = -1; /* the runs are full */
                break;
            }
            if (rc->runs) {
                gaddr r = rc->runs + (rc->scripts ? 6 : 8) * rc->nruns;
                wr32(r, (uint32_t)opos);
                if (rc->scripts) {
                    uint32_t b = te_base(enc);
                    wr16(r + 4, (uint16_t)(b <= 32 ? b : b == 0x8C ? 4 : b == 0x98 ? 7 : 0));
                } else {
                    wr32(r + 4, enc);
                }
            }
            rc->nruns++;
            rc->current = enc;
        }
        memcpy(out + opos, tmp, len);
        opos += len;
        pos += bytes;
    }
    rc->j.used = pos;
    rc->j.produced = opos;
    return result;
}

/* ConvertFromUnicodeToTextRun(info, len, source, flags, offsetCount, offsets, *oOffsetCount,
 *     oOffsets, outLen, *read, *outLength, output, runBufLen, *runCount, runs);
 * ConvertFromUnicodeToScriptCodeRun: the same, with ScriptCodeRuns. */
static void uc_convert_runs(ppc_cpu *c, bool scripts)
{
    gaddr o = arg(c, 0), src = arg(c, 2), n_out_off = arg(c, 6);
    uint32_t len = arg(c, 1), flags = arg(c, 3), cap = arg(c, 8);
    gaddr read = arg(c, 9), outlen = arg(c, 10), out = arg(c, 11), nruns = arg(c, 13), runs = arg(c, 14);
    if (!obj_is(o, TAG_RUN))
        RETURN(paramErr);
    uint32_t encs[MAX_ENC], n = obj_nenc(o);
    for (uint32_t i = 0; i < n; i++)
        encs[i] = rd32(o + OBJ_ENC + 4 * i);
    run_conversion rc = { .j = { .src = rd32(o + OBJ_SRC), .fallbacks = (flags & kUnicodeUseFallbacksMask) != 0 },
                          .encs = encs, .nencs = n, .keep_same = (flags & kUnicodeKeepSameEncodingMask) != 0,
                          .current = ~0u, .runs = runs, .max_runs = arg(c, 12), .scripts = scripts };
    codec_state ss = { { 0 } };
    if (flags & kUnicodeKeepInfoMask)
        load_state(o, EXTRA_SRC_STATE, &ss);
    rc.j.sst = &ss;
    rc.j.dst = encs[0];
    uc_hook hook;
    uc_attach_fallback(o, &rc.j, &hook, src);
    uint8_t *s = bb_malloc((size_t)len + 1, BB_BYTES), *d = bb_malloc((size_t)cap + 1, BB_BYTES);
    int r = CV_FULL;
    if (s && d) {
        if (len)
            gget(s, src, len);
        r = convert_runs(&rc, s, len, d, cap);
        if (rc.j.produced)
            gput(out, d, (uint32_t)rc.j.produced);
    }
    bb_free(s);
    bb_free(d);
    save_state(o, EXTRA_SRC_STATE, &ss);
    if (read)
        wr32(read, (uint32_t)rc.j.used);
    if (outlen)
        wr32(outlen, (uint32_t)rc.j.produced);
    if (n_out_off)
        wr32(n_out_off, 0);
    if (nruns)
        wr32(nruns, rc.nruns);
    RETURN(r < 0 ? kTECArrayFullErr : uc_status(r, &rc.j));
}

static void uc_ConvertFromUnicodeToTextRun(ppc_cpu *c) { uc_convert_runs(c, false); }
static void uc_ConvertFromUnicodeToScriptCodeRun(ppc_cpu *c) { uc_convert_runs(c, true); }

/* TruncateForUnicodeToText(info, len, source, flags, maxLen, *truncatedLen):
 * not between a surrogate pair. */
static void uc_TruncateForUnicodeToText(ppc_cpu *c)
{
    uint32_t len = R(1), max = R(4) & ~1u;
    gaddr src = R(2);
    if (!R(5))
        RETURN(paramErr);
    uint32_t n = len < max ? len & ~1u : max;
    if (n < len && n >= 2 && is_high(rd16(src + n - 2)))
        n -= 2;
    wr32(R(5), n);
    RETURN(noErr);
}

/* TruncateForTextToUnicode(info, len, source, maxLen, *truncatedLen): at
 * the last whole character. */
static void uc_TruncateForTextToUnicode(ppc_cpu *c)
{
    gaddr o = R(0), src = R(2);
    uint32_t len = R(1), max = R(3);
    if (!obj_is(o, TAG_T2U) || !R(4))
        RETURN(paramErr);
    uint32_t n = len < max ? len : max;
    uint8_t *b = bb_malloc((size_t)n + 1, BB_BYTES);
    size_t pos = 0;
    if (b) {
        gget(b, src, n);
        uint16_t u[8];
        size_t nu, bytes;
        codec_state st = { { 0 } }, after;
        while (pos < n && decode_one(rd32(o + OBJ_SRC), &st, b + pos, n - pos, u, &nu, &bytes, &after) == HT_OK) {
            pos += bytes;
            st = after;
        }
        if (pos < n && n == len)
            pos = n; /* the end of the text itself */
        bb_free(b);
    }
    wr32(R(4), (uint32_t)pos);
    RETURN(noErr);
}

/* ConvertFromPStringToUnicode(info, pString, outLen, *unicodeLen, unicodeStr) */
static void uc_ConvertFromPStringToUnicode(ppc_cpu *c)
{
    gaddr o = R(0), p = R(1);
    if (!obj_is(o, TAG_T2U) || !p)
        RETURN(paramErr);
    conversion j = { .src = rd32(o + OBJ_SRC), .dst = rd32(o + OBJ_DST), .final = true };
    int r = convert_guest(&j, p + 1, rd8(p), R(4), R(2), NULL, 0, true);
    if (R(3))
        wr32(R(3), (uint32_t)j.produced);
    RETURN(uc_status(r, &j));
}

/* ConvertFromUnicodeToPString(info, unicodeLen, unicodeStr, pString) */
static void uc_ConvertFromUnicodeToPString(ppc_cpu *c)
{
    gaddr o = R(0), p = R(3);
    if (!obj_is(o, TAG_U2T) || !p)
        RETURN(paramErr);
    conversion j = { .src = rd32(o + OBJ_SRC), .dst = rd32(o + OBJ_DST), .final = true };
    int r = convert_guest(&j, R(2), R(1), p + 1, 255, NULL, 0, true);
    wr8(p, (uint8_t)j.produced);
    RETURN(uc_status(r, &j));
}

/* SetFallbackUnicodeToText(info, fallback, controlFlags, infoPtr) and
 * SetFallbackUnicodeToTextRun: the program's handler, called with
 * kUnicodeUseFallbacksMask for a character the encoding lacks, before or
 * after ours or alone as kUnicodeFallbackSequencingMask says. */
static void set_fallback(ppc_cpu *c, uint32_t tag)
{
    gaddr o = R(0), x;
    if (!obj_is(o, tag))
        RETURN(paramErr);
    if ((R(2) & 3) != kUnicodeFallbackDefaultOnly && !R(1))
        RETURN(paramErr);
    if ((x = obj_extra(o))) {
        wr32(x + EXTRA_FALLBACK, R(1));
        wr32(x + EXTRA_FB_FLAGS, R(2));
        wr32(x + EXTRA_FB_INFO, R(3));
    }
    RETURN(noErr);
}

static void uc_SetFallback(ppc_cpu *c) { set_fallback(c, TAG_U2T); }
static void uc_SetFallbackRun(ppc_cpu *c) { set_fallback(c, TAG_RUN); }

/* ---------------------------------------------------------------------- */
/* Plug-ins (TextEncodingPlugin.h): files of type 'ecpg' in the System
 * Folder's Text Encodings folder, code fragments whose main routine gives
 * a TECPluginDispatchTable.  A conversion Blue Box hasn't got goes to the
 * plug-in that lists it, through a TECConverterContextRec whose buffer
 * pointers the plug-in moves on; a sniffer for an encoding ours don't
 * know, the same with a TECSnifferContextRec.  The plug-ins' encodings,
 * sniffers, web and mail encodings and Internet names are listed with
 * ours. */

enum { MAX_PLUGINS = 16, MAX_PAIRS = 64 };
enum {
    PT_COMPATIBLE = 4, PT_NEW_CONVERTER = 12, PT_CLEAR = 16, PT_CONVERT = 20, PT_FLUSH = 24, PT_DISPOSE = 28,
    PT_NEW_SNIFFER = 32, PT_SNIFF = 40, PT_DISPOSE_SNIFFER = 44, PT_ENCODINGS = 48, PT_PAIRS = 52, PT_SUBS = 60,
    PT_SNIFFERS = 64, PT_WEB = 68, PT_MAIL = 72, PT_INTERNET_NAME = 76, PT_FROM_INTERNET_NAME = 80,
};
/* TECConverterContextRec */
enum { CC_PLUGIN = 0, CC_SRC = 4, CC_DST = 8, CC_IN = 20, CC_IN_END = 24, CC_OUT = 28, CC_OUT_END = 32,
       CC_OPTIONS1 = 68, CC_SIZE = 96 };
/* TECSnifferContextRec */
enum { SC_PLUGIN = 0, SC_ENCODING = 4, SC_MAX_ERRS = 8, SC_MAX_FEATURES = 12, SC_IN = 16, SC_IN_END = 20,
       SC_FEATURES = 24, SC_ERRS = 28, SC_SIZE = 64 };

static struct {
    gaddr table; /* its TECPluginDispatchTable */
    uint32_t npairs;
    uint32_t pairs[MAX_PAIRS][2];
} plugins[MAX_PLUGINS];
static int nplugins;
static bool plugins_scanned;

/* A routine of a plug-in's table (the web, mail and Internet name ones
 * from TEC 1.2's on), 0 if it has none. */
static gaddr plugin_routine(int i, unsigned slot)
{
    gaddr t = plugins[i].table;
    if (slot >= PT_WEB && rd32(t) < 0x00010002u)
        return 0;
    return rd32(t + slot);
}

static int32_t plugin_call(int i, unsigned slot, const uint32_t *args, int n)
{
    gaddr tv = plugin_routine(i, slot);
    return tv ? (int32_t)ppc_call(tv, args, n) : kTECItemUnavailableErr;
}

/* A plug-in's dispatch table taken, and the conversions it lists. */
static void add_plugin(gaddr table)
{
    if (!table || nplugins >= MAX_PLUGINS || rd32(table + PT_COMPATIBLE) > 0x00010002u)
        return;
    int i = nplugins++;
    plugins[i].table = table;
    plugins[i].npairs = 0;
    gaddr buf = tb_NewPtr(12 * MAX_PAIRS + 4, false, true);
    if (!buf)
        return;
    gaddr count = buf + 12 * MAX_PAIRS;
    int32_t r = plugin_call(i, PT_PAIRS, (uint32_t[]){ buf, MAX_PAIRS, count }, 3);
    uint32_t n = rd32(count) < MAX_PAIRS ? rd32(count) : MAX_PAIRS;
    for (uint32_t k = 0; (r == noErr || r == kTECArrayFullErr) && k < n; k++) {
        plugins[i].pairs[k][0] = rd32(buf + 12 * k);
        plugins[i].pairs[k][1] = rd32(buf + 12 * k + 4);
        plugins[i].npairs++;
    }
    tb_DisposePtr(buf);
}

void tec_plugins_reset(void)
{
    nplugins = 0;
    plugins_scanned = false;
}

/* For the tests: a dispatch table of native routines, as a plug-in's. */
void tec_add_plugin(gaddr table)
{
    plugins_scanned = true;
    add_plugin(table);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The Text Encodings folder's plug-ins, loaded once, in the order of their
 * names. */
static void scan_plugins(void)
{
    if (plugins_scanned)
        return;
    plugins_scanned = true;
    if (!cfm_ppc_cpu())
        return;
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/Text Encodings", fm_system_folder_host());
    DIR *d = opendir(dir);
    if (!d)
        return;
    char *names[64];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 64)
        if (e->d_name[0] != '.')
            names[n++] = bb_strdup(e->d_name);
    closedir(d);
    qsort(names, (size_t)n, sizeof names[0], by_name);
    for (int k = 0; k < n; k++) {
        char path[1200], name[64], err[256];
        snprintf(path, sizeof path, "%s/%s", dir, names[k]);
        mac_file mf;
        uint32_t type = 0;
        if (appledouble_read_meta(path, &mf)) {
            const uint8_t *fi = mf.finder_info;
            type = mf.has_finder_info ? (uint32_t)fi[0] << 24 | fi[1] << 16 | fi[2] << 8 | fi[3] : 0;
            mac_file_free(&mf);
        }
        if (type == 0x65637067u /* ecpg */) {
            int conn = cfm_load_plugin_file(path, name, sizeof name, err, sizeof err);
            gaddr main = conn >= 0 ? cfm_library_main(conn) : 0;
            gaddr table = main ? ppc_call(main, NULL, 0) : 0;
            int before = nplugins;
            add_plugin(table);
            if (nplugins > before)
                LOGF(LOG_SEG, "Text Encoding Converter: plug-in %s, %u conversions\n", names[k],
                     plugins[nplugins - 1].npairs);
            else
                LOGF(LOG_UNIMPL, "Text Encoding Converter: plug-in %s not used: %s\n", names[k],
                     conn < 0 ? err : "no dispatch table of a version we know");
        }
        bb_free(names[k]);
    }
}

static bool same_encoding(uint32_t a, uint32_t b)
{
    return a == b || (te_base(a) == te_base(b) && te_format(a) == te_format(b) && (!te_variant(a) || !te_variant(b)));
}

/* The plug-in that converts from to to, or -1. */
static int plugin_for_pair(uint32_t from, uint32_t to)
{
    scan_plugins();
    for (int i = 0; i < nplugins; i++)
        for (uint32_t k = 0; k < plugins[i].npairs; k++)
            if (same_encoding(plugins[i].pairs[k][0], from) && same_encoding(plugins[i].pairs[k][1], to))
                return i;
    return -1;
}

/* The encodings the plug-ins list by one of their counting routines,
 * those not in out[0, n) added (up to max); the new count. */
static uint32_t plugin_encodings(unsigned slot, uint32_t *out, uint32_t n, uint32_t max)
{
    scan_plugins();
    gaddr buf = nplugins ? tb_NewPtr(4 * MAX_PAIRS + 4, false, true) : 0;
    for (int i = 0; buf && i < nplugins; i++) {
        gaddr count = buf + 4 * MAX_PAIRS;
        wr32(count, 0);
        int32_t r = plugin_call(i, slot, (uint32_t[]){ buf, MAX_PAIRS, count }, 3);
        uint32_t c = rd32(count) < MAX_PAIRS ? rd32(count) : MAX_PAIRS;
        for (uint32_t k = 0; (r == noErr || r == kTECArrayFullErr) && k < c && n < max; k++) {
            uint32_t e = rd32(buf + 4 * k), j = 0;
            while (j < n && out[j] != e)
                j++;
            if (j == n)
                out[n++] = e;
        }
    }
    if (buf)
        tb_DisposePtr(buf);
    return n;
}

/* A plug-in's converter: its context record, made and filled by the
 * plug-in's NewEncodingConverter; 0 if it refused. */
static gaddr plugin_new_converter(int i, gaddr o, uint32_t from, uint32_t to, int32_t *err)
{
    gaddr ctx = tb_NewPtr(CC_SIZE + 4, false, true);
    if (!ctx) {
        *err = memFullErr;
        return 0;
    }
    gaddr ref = ctx + CC_SIZE;
    wr32(ref, o);
    wr32(ctx + CC_PLUGIN, plugins[i].table);
    wr32(ctx + CC_SRC, from);
    wr32(ctx + CC_DST, to);
    *err = plugin_call(i, PT_NEW_CONVERTER, (uint32_t[]){ ref, ctx, from, to }, 4);
    if (*err) {
        tb_DisposePtr(ctx);
        return 0;
    }
    return ctx;
}

/* The plug-in an object converts through (its index), or -1. */
static int obj_plugin(gaddr o, gaddr *ctx)
{
    gaddr x = obj_extra(o);
    if (!x || !rd32(x + EXTRA_PLUGIN_CTX))
        return -1;
    int i = (int)rd32(x + EXTRA_PLUGIN) - 1;
    if (i < 0 || i >= nplugins)
        return -1;
    *ctx = rd32(x + EXTRA_PLUGIN_CTX);
    return i;
}

/* A conversion (or with in 0, a flush) by a plug-in: the buffer pointers
 * set, its routine called, and how far they moved. */
static int32_t plugin_convert(int i, gaddr o, gaddr ctx, unsigned slot, gaddr in, uint32_t len, gaddr out,
                              uint32_t cap, uint32_t *took, uint32_t *made)
{
    wr32(ctx + CC_IN, in);
    wr32(ctx + CC_IN_END, in + len);
    wr32(ctx + CC_OUT, out);
    wr32(ctx + CC_OUT_END, out + cap);
    for (unsigned k = 36; k < 52; k += 4)
        wr32(ctx + k, 0); /* no encoding runs */
    int32_t r = plugin_call(i, slot, (uint32_t[]){ o, ctx }, 2);
    uint32_t ip = rd32(ctx + CC_IN), op = rd32(ctx + CC_OUT);
    *took = ip >= in && ip <= in + len ? ip - in : 0;
    *made = op >= out && op <= out + cap ? op - out : 0;
    return r;
}

/* A plug-in's sniffer for an encoding, run over the text: its errors and
 * features; false if no plug-in sniffs it. */
static bool plugin_sniff(uint32_t e, gaddr text, uint32_t len, uint32_t max_errs, uint32_t max_features,
                         uint32_t *errs, uint32_t *features)
{
    scan_plugins();
    for (int i = 0; i < nplugins; i++) {
        uint32_t list[MAX_PAIRS];
        gaddr t = plugins[i].table;
        uint32_t n = 0;
        gaddr buf = tb_NewPtr(4 * MAX_PAIRS + 4, false, true);
        if (buf) {
            wr32(buf + 4 * MAX_PAIRS, 0);
            int32_t r = plugin_call(i, PT_SNIFFERS, (uint32_t[]){ buf, MAX_PAIRS, buf + 4 * MAX_PAIRS }, 3);
            n = r == noErr || r == kTECArrayFullErr ? rd32(buf + 4 * MAX_PAIRS) : 0;
            for (uint32_t k = 0; k < n && k < MAX_PAIRS; k++)
                list[k] = rd32(buf + 4 * k);
            tb_DisposePtr(buf);
        }
        bool has = false;
        for (uint32_t k = 0; k < n && k < MAX_PAIRS && !has; k++)
            has = same_encoding(list[k], e);
        if (!has)
            continue;
        gaddr ctx = tb_NewPtr(SC_SIZE + 4, false, true);
        if (!ctx)
            return false;
        gaddr ref = ctx + SC_SIZE;
        wr32(ctx + SC_PLUGIN, t);
        wr32(ctx + SC_ENCODING, e);
        wr32(ctx + SC_MAX_ERRS, max_errs);
        wr32(ctx + SC_MAX_FEATURES, max_features);
        bool ok = plugin_call(i, PT_NEW_SNIFFER, (uint32_t[]){ ref, ctx, e }, 3) == noErr;
        if (ok) {
            wr32(ctx + SC_IN, text);
            wr32(ctx + SC_IN_END, text + len);
            ok = plugin_call(i, PT_SNIFF, (uint32_t[]){ rd32(ref), ctx }, 2) == noErr;
            *errs = rd32(ctx + SC_ERRS);
            *features = rd32(ctx + SC_FEATURES);
            plugin_call(i, PT_DISPOSE_SNIFFER, (uint32_t[]){ rd32(ref), ctx }, 2);
        }
        tb_DisposePtr(ctx);
        return ok;
    }
    return false;
}

/* ---------------------------------------------------------------------- */
/* TextEncodingConverter */

/* The Internet's names: the preferred one first for each encoding. */
static const struct {
    uint32_t encoding;
    const char *name;
} internet_names[] = {
    { 0x0600, "US-ASCII" }, { 0x0600, "ascii" }, { 0x0600, "us" }, { 0x0600, "ANSI_X3.4-1968" },
    { 0x0600, "ISO646-US" },
    { 0x0201, "ISO-8859-1" }, { 0x0201, "ISO_8859-1" }, { 0x0201, "latin1" }, { 0x0201, "l1" },
    { 0x0201, "ISO8859-1" }, { 0x0202, "ISO-8859-2" }, { 0x0202, "latin2" }, { 0x0203, "ISO-8859-3" },
    { 0x0204, "ISO-8859-4" }, { 0x0205, "ISO-8859-5" }, { 0x0206, "ISO-8859-6" }, { 0x0207, "ISO-8859-7" },
    { 0x0208, "ISO-8859-8" }, { 0x0209, "ISO-8859-9" }, { 0x0209, "latin5" }, { 0x020A, "ISO-8859-10" },
    { 0x020D, "ISO-8859-13" }, { 0x020E, "ISO-8859-14" }, { 0x020F, "ISO-8859-15" }, { 0x0210, "ISO-8859-16" },
    { 0x0500, "windows-1252" }, { 0x0500, "x-cp1252" }, { 0x0500, "cp1252" }, { 0x0501, "windows-1250" },
    { 0x0501, "x-cp1250" }, { 0x0502, "windows-1251" }, { 0x0502, "x-cp1251" }, { 0x0503, "windows-1253" },
    { 0x0504, "windows-1254" }, { 0x0505, "windows-1255" }, { 0x0506, "windows-1256" },
    { 0x0507, "windows-1257" }, { 0x0508, "windows-1258" },
    { 0x0000, "macintosh" }, { 0x0000, "x-mac-roman" }, { 0x0000, "mac" }, { 0x0000, "csMacintosh" },
    { 0x0001, "x-mac-japanese" }, { 0x0002, "x-mac-trad-chinese" }, { 0x0002, "x-mac-chinesetrad" },
    { 0x0003, "x-mac-korean" }, { 0x0004, "x-mac-arabic" }, { 0x0005, "x-mac-hebrew" },
    { 0x0006, "x-mac-greek" }, { 0x0007, "x-mac-cyrillic" }, { 0x0015, "x-mac-thai" },
    { 0x0019, "x-mac-simp-chinese" }, { 0x0019, "x-mac-chinesesimp" }, { 0x001D, "x-mac-centraleurroman" },
    { 0x001D, "x-mac-ce" }, { 0x0023, "x-mac-turkish" }, { 0x0024, "x-mac-croatian" },
    { 0x0025, "x-mac-icelandic" }, { 0x0026, "x-mac-romanian" }, { 0x0098, "x-mac-ukrainian" },
    { 0x0A01, "Shift_JIS" }, { 0x0A01, "x-sjis" }, { 0x0A01, "sjis" }, { 0x0A01, "shift-jis" },
    { 0x0A01, "MS_Kanji" }, { 0x0A01, "csShiftJIS" }, { 0x0420, "Windows-31J" }, { 0x0420, "cp932" },
    { 0x0920, "EUC-JP" }, { 0x0920, "x-euc-jp" }, { 0x0920, "euc_jp" }, { 0x0920, "x-euc" },
    { 0x0820, "ISO-2022-JP" }, { 0x0820, "csISO2022JP" }, { 0x0820, "jis" }, { 0x0821, "ISO-2022-JP-2" },
    { 0x0823, "ISO-2022-JP-3" }, { 0x0831, "ISO-2022-CN-EXT" },
    { 0x0840, "ISO-2022-KR" }, { 0x0830, "ISO-2022-CN" },
    { 0x0A03, "Big5" }, { 0x0A03, "x-x-big5" }, { 0x0A03, "cn-big5" }, { 0x0A03, "csBig5" },
    { 0x0A06, "Big5-HKSCS" }, { 0x0423, "cp950" },
    { 0x0930, "GB2312" }, { 0x0930, "EUC-CN" }, { 0x0930, "x-euc-cn" }, { 0x0930, "csGB2312" },
    { 0x0930, "GB_2312-80" }, { 0x0930, "chinese" }, { 0x0421, "GBK" }, { 0x0421, "cp936" },
    { 0x0632, "GB18030" }, { 0x0A05, "HZ-GB-2312" }, { 0x0931, "EUC-TW" },
    { 0x0940, "EUC-KR" }, { 0x0940, "csEUCKR" }, { 0x0422, "ks_c_5601-1987" }, { 0x0422, "cp949" },
    { 0x0940, "korean" },
    { 0x0A02, "KOI8-R" }, { 0x0A02, "csKOI8R" }, { 0x0A08, "KOI8-U" }, { 0x0A07, "VISCII" },
    { 0x0400, "IBM437" }, { 0x0400, "cp437" }, { 0x0410, "IBM850" }, { 0x0410, "cp850" }, { 0x0412, "IBM852" },
    { 0x041B, "IBM866" }, { 0x041B, "cp866" },
    { 0x08000100, "UTF-8" }, { 0x08000100, "utf8" }, { 0x08000100, "x-unicode-2-0-utf-8" },
    { 0x00000100, "UTF-16" }, { 0x00000100, "ISO-10646-UCS-2" }, { 0x00000100, "csUnicode" },
    { 0x10000100, "UTF-16BE" }, { 0x14000100, "UTF-16LE" }, { 0x04000100, "UTF-7" },
    { 0x0C000100, "UTF-32" }, { 0x18000100, "UTF-32BE" }, { 0x1C000100, "UTF-32LE" },
};

/* TECGetTextEncodingInternetName(encoding, name) */
static void tec_TECGetTextEncodingInternetName(ppc_cpu *c)
{
    uint32_t e = R(0);
    uint32_t key = is_unicode(e) ? (e & 0xFC000000u) | 0x100 : te_base(e);
    for (unsigned i = 0; i < sizeof internet_names / sizeof internet_names[0]; i++)
        if (internet_names[i].encoding == key) {
            if (R(1))
                pstr_put(R(1), internet_names[i].name);
            RETURN(noErr);
        }
    scan_plugins();
    gaddr name = R(1) ? R(1) : tb_NewPtr(256, false, true);
    int32_t r = kTextUnsupportedEncodingErr;
    for (int i = 0; i < nplugins && name && r; i++)
        if (plugin_routine(i, PT_INTERNET_NAME) && plugin_call(i, PT_INTERNET_NAME, (uint32_t[]){ e, name }, 2) == noErr)
            r = noErr;
    if (name && !R(1))
        tb_DisposePtr(name);
    RETURN(r);
}

/* TECGetTextEncodingFromInternetName(*encoding, name) */
static void tec_TECGetTextEncodingFromInternetName(ppc_cpu *c)
{
    gaddr name = R(1);
    if (!R(0) || !name)
        RETURN(paramErr);
    for (unsigned i = 0; i < sizeof internet_names / sizeof internet_names[0]; i++)
        if (pstr_is(name, internet_names[i].name)) {
            wr32(R(0), internet_names[i].encoding);
            RETURN(noErr);
        }
    scan_plugins();
    for (int i = 0; i < nplugins; i++)
        if (plugin_routine(i, PT_FROM_INTERNET_NAME) &&
            plugin_call(i, PT_FROM_INTERNET_NAME, (uint32_t[]){ R(0), name }, 2) == noErr)
            RETURN(noErr);
    RETURN(kTextUnsupportedEncodingErr);
}

/* What there is: these, where the host has them. */
static const uint32_t candidates[] = {
    0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007, 0x0015, 0x0019, 0x001D, 0x0021, 0x0022,
    0x0023, 0x0024, 0x0025, 0x0026, 0x008C, 0x0098,
    0x0100, 0x08000100, 0x04000100,
    0x0201, 0x0202, 0x0203, 0x0204, 0x0205, 0x0206, 0x0207, 0x0208, 0x0209, 0x020A, 0x020D, 0x020E, 0x020F,
    0x0400, 0x0405, 0x0406, 0x0410, 0x0412, 0x0413, 0x0414, 0x0417, 0x0419, 0x041B, 0x041D, 0x0420, 0x0421,
    0x0422, 0x0423, 0x0500, 0x0501, 0x0502, 0x0503, 0x0504, 0x0505, 0x0506, 0x0507, 0x0508,
    0x0600, 0x0631, 0x0632, 0x0820, 0x0821, 0x0823, 0x0830, 0x0831, 0x0840, 0x0920, 0x0930, 0x0931, 0x0940,
    0x0A01, 0x0A02, 0x0A03, 0x0A05, 0x0A06, 0x0A08,
};
static const uint32_t web_encodings[] = {
    0x0201, 0x0000, 0x08000100, 0x0500, 0x0A01, 0x0920, 0x0820, 0x0A03, 0x0930, 0x0A05, 0x0940, 0x0840,
    0x0A02, 0x0202, 0x0501, 0x0205, 0x0502, 0x0207, 0x0503, 0x0209, 0x0208, 0x0505, 0x0206, 0x0506,
};
static const uint32_t mail_encodings[] = {
    0x0600, 0x0201, 0x08000100, 0x0820, 0x0A03, 0x0930, 0x0A05, 0x0940, 0x0A02, 0x0202, 0x0205, 0x0207, 0x0209,
    0x0208,
};

/* Count and list (*count, or encodings[max] and *actual) the supported
 * ones of a set, then the plug-ins' that its routine at slot lists. */
static void list_supported(ppc_cpu *c, const uint32_t *set, unsigned n, gaddr list, uint32_t max, gaddr count,
                           unsigned slot)
{
    uint32_t all[256], total = 0;
    for (unsigned i = 0; i < n && total < 256; i++)
        if (supported(set[i]))
            all[total++] = set[i];
    total = plugin_encodings(slot, all, total, 256);
    uint32_t k = 0;
    for (uint32_t i = 0; list && i < total && k < max; i++)
        wr32(list + 4 * k++, all[i]);
    if (count)
        wr32(count, list ? k : total);
    RETURN(list && total > max ? kTECArrayFullErr : noErr);
}

#define NELEM(a) (unsigned)(sizeof a / sizeof a[0])
static void tec_TECCountAvailableTextEncodings(ppc_cpu *c)
{
    list_supported(c, candidates, NELEM(candidates), 0, 0, R(0), PT_ENCODINGS);
}
static void tec_TECGetAvailableTextEncodings(ppc_cpu *c)
{
    list_supported(c, candidates, NELEM(candidates), R(0), R(1), R(2), PT_ENCODINGS);
}
static void tec_TECCountWebTextEncodings(ppc_cpu *c)
{
    list_supported(c, web_encodings, NELEM(web_encodings), 0, 0, R(1), PT_WEB);
}
static void tec_TECGetWebTextEncodings(ppc_cpu *c)
{
    list_supported(c, web_encodings, NELEM(web_encodings), R(1), R(2), R(3), PT_WEB);
}
static void tec_TECCountMailTextEncodings(ppc_cpu *c)
{
    list_supported(c, mail_encodings, NELEM(mail_encodings), 0, 0, R(1), PT_MAIL);
}
static void tec_TECGetMailTextEncodings(ppc_cpu *c)
{
    list_supported(c, mail_encodings, NELEM(mail_encodings), R(1), R(2), R(3), PT_MAIL);
}
/* The Unicode Converter's mappings: Unicode to each encoding there is
 * (but Unicode's own forms), at the latest mapping version, those whose
 * parts the filter names matching the one sought (iFilter's bits: Unicode
 * base, variant and format, then the other encoding's). */
static bool mapping_matches(uint32_t filter, gaddr find, uint32_t other)
{
    if (!find)
        return true;
    uint32_t want[2] = { rd32(find), rd32(find + 4) }, have[2] = { kTextEncodingUnicodeDefault, other };
    for (int i = 0; i < 2; i++) {
        if ((filter >> (3 * i)) & 1 && te_base(want[i]) != te_base(have[i]))
            return false;
        if ((filter >> (3 * i + 1)) & 1 && te_variant(want[i]) != te_variant(have[i]))
            return false;
        if ((filter >> (3 * i + 2)) & 1 && te_format(want[i]) != te_format(have[i]))
            return false;
    }
    return true;
}

static uint32_t list_mappings(uint32_t filter, gaddr find, gaddr out, uint32_t max)
{
    uint32_t n = 0;
    for (unsigned i = 0; i < NELEM(candidates); i++) {
        uint32_t e = candidates[i];
        if (is_unicode(e) || !supported(e) || !mapping_matches(filter, find, e))
            continue;
        if (out && n < max) {
            gaddr m = out + 12 * n;
            wr32(m, kTextEncodingUnicodeDefault);
            wr32(m + 4, e);
            wr32(m + 8, 0xFFFFFFFFu); /* kUnicodeUseLatestMapping */
        }
        n++;
    }
    return n;
}

/* CountUnicodeMappings(iFilter, iFindMapping, *oActualCount) */
static void tec_CountUnicodeMappings(ppc_cpu *c)
{
    uint32_t n = list_mappings(R(0), R(1), 0, 0);
    if (R(2))
        wr32(R(2), n);
    RETURN(noErr);
}

/* QueryUnicodeMappings(iFilter, iFindMapping, iMaxCount, *oActualCount, oReturnedMappings[]) */
static void tec_QueryUnicodeMappings(ppc_cpu *c)
{
    uint32_t n = list_mappings(R(0), R(1), R(4), R(2));
    if (R(3))
        wr32(R(3), n < R(2) ? n : R(2));
    RETURN(noErr);
}

static void tec_TECCountAvailableSniffers(ppc_cpu *c)
{
    list_supported(c, candidates, NELEM(candidates), 0, 0, R(0), PT_SNIFFERS);
}
static void tec_TECGetAvailableSniffers(ppc_cpu *c)
{
    list_supported(c, candidates, NELEM(candidates), R(0), R(1), R(2), PT_SNIFFERS);
}

/* Direct conversions: each encoding to and from Unicode (TECConversionInfo:
 * source, destination, two reserved words). */
static void direct_conversions(ppc_cpu *c, gaddr list, uint32_t max, gaddr count)
{
    uint32_t k = 0, total = 0;
    for (unsigned i = 0; i < NELEM(candidates); i++) {
        if (is_unicode(candidates[i]) || !supported(candidates[i]))
            continue;
        for (int dir = 0; dir < 2; dir++) {
            if (list && k < max) {
                gaddr r = list + 12 * k++;
                wr32(r, dir ? utf16() : candidates[i]);
                wr32(r + 4, dir ? candidates[i] : utf16());
                wr32(r + 8, 0);
            }
            total++;
        }
    }
    scan_plugins();
    for (int i = 0; i < nplugins; i++)
        for (uint32_t p = 0; p < plugins[i].npairs; p++) {
            if (list && k < max) {
                gaddr r = list + 12 * k++;
                wr32(r, plugins[i].pairs[p][0]);
                wr32(r + 4, plugins[i].pairs[p][1]);
                wr32(r + 8, 0);
            }
            total++;
        }
    if (count)
        wr32(count, list ? k : total);
    RETURN(list && total > max ? kTECArrayFullErr : noErr);
}

static void tec_TECCountDirectTextEncodingConversions(ppc_cpu *c) { direct_conversions(c, 0, 0, R(0)); }
static void tec_TECGetDirectTextEncodingConversions(ppc_cpu *c) { direct_conversions(c, R(0), R(1), R(2)); }

/* Destinations from an encoding: Unicode from any, any from Unicode. */
static void destinations(ppc_cpu *c, uint32_t from, gaddr list, uint32_t max, gaddr count)
{
    uint32_t all[256], total = 0;
    if (supported(from)) {
        if (!is_unicode(from))
            all[total++] = utf16();
        else
            for (unsigned i = 0; i < NELEM(candidates); i++)
                if (!is_unicode(candidates[i]) && supported(candidates[i]))
                    all[total++] = candidates[i];
    }
    scan_plugins();
    for (int i = 0; i < nplugins; i++)
        for (uint32_t p = 0; p < plugins[i].npairs && total < 256; p++)
            if (same_encoding(plugins[i].pairs[p][0], from))
                all[total++] = plugins[i].pairs[p][1];
    if (!total)
        RETURN(kTextUnsupportedEncodingErr);
    uint32_t k = 0;
    for (uint32_t i = 0; list && i < total && k < max; i++)
        wr32(list + 4 * k++, all[i]);
    if (count)
        wr32(count, list ? k : total);
    RETURN(list && total > max ? kTECArrayFullErr : noErr);
}

static void tec_TECCountDestinationTextEncodings(ppc_cpu *c) { destinations(c, R(0), 0, 0, R(1)); }
static void tec_TECGetDestinationTextEncodings(ppc_cpu *c) { destinations(c, R(0), R(1), R(2), R(3)); }

/* Sub-encodings: the character sets an ISO-2022 encoding or HZ switches
 * between (ASCII, JIS X 0201 and 0208, ...), or a plug-in's. */
static uint32_t sub_encodings(uint32_t e, uint32_t *out, uint32_t max)
{
    static const uint32_t jp[] = { 0x0600, 0x0620, 0x0622 }, jp1[] = { 0x0600, 0x0620, 0x0622, 0x0623 },
                          jp2[] = { 0x0600, 0x0620, 0x0622, 0x0623, 0x0630, 0x0640, 0x0201, 0x0207 },
                          jp3[] = { 0x0600, 0x0620, 0x0622, 0x0628 },
                          kr[] = { 0x0600, 0x0640 }, cn[] = { 0x0600, 0x0630, 0x0651, 0x0652 },
                          cnext[] = { 0x0600, 0x0630, 0x0651, 0x0652, 0x0653, 0x0654, 0x0655, 0x0656, 0x0657 },
                          hz[] = { 0x0600, 0x0630 };
    const uint32_t *set = NULL;
    uint32_t n = 0;
    switch (stateful(e)) {
    case SF_JP: set = jp, n = NELEM(jp); break;
    case SF_JP1: set = jp1, n = NELEM(jp1); break;
    case SF_JP2: set = jp2, n = NELEM(jp2); break;
    case SF_JP3: set = jp3, n = NELEM(jp3); break;
    case SF_KR: set = kr, n = NELEM(kr); break;
    case SF_CN: set = cn, n = NELEM(cn); break;
    case SF_CNEXT: set = cnext, n = NELEM(cnext); break;
    case SF_HZ: set = hz, n = NELEM(hz); break;
    default: break;
    }
    uint32_t k = 0;
    for (; k < n && k < max; k++)
        out[k] = set[k];
    if (k)
        return k;
    scan_plugins();
    gaddr buf = nplugins ? tb_NewPtr(4 * MAX_PAIRS + 4, false, true) : 0;
    for (int i = 0; buf && i < nplugins && !k; i++) {
        wr32(buf + 4 * MAX_PAIRS, 0);
        int32_t r = plugin_call(i, PT_SUBS, (uint32_t[]){ e, buf, MAX_PAIRS, buf + 4 * MAX_PAIRS }, 4);
        uint32_t c = rd32(buf + 4 * MAX_PAIRS);
        for (uint32_t j = 0; (r == noErr || r == kTECArrayFullErr) && j < c && j < MAX_PAIRS && k < max; j++)
            out[k++] = rd32(buf + 4 * j);
    }
    if (buf)
        tb_DisposePtr(buf);
    return k;
}

/* TECCountSubTextEncodings(inputEncoding, *numberEncodings) */
static void tec_TECCountSubTextEncodings(ppc_cpu *c)
{
    uint32_t subs[MAX_PAIRS];
    if (R(1))
        wr32(R(1), sub_encodings(R(0), subs, MAX_PAIRS));
    RETURN(noErr);
}

/* TECGetSubTextEncodings(inputEncoding, subEncodings[], maxSubEncodings, *actualSubEncodings) */
static void tec_TECGetSubTextEncodings(ppc_cpu *c)
{
    uint32_t subs[MAX_PAIRS], n = sub_encodings(R(0), subs, MAX_PAIRS), k = 0;
    for (; R(1) && k < n && k < R(2); k++)
        wr32(R(1) + 4 * k, subs[k]);
    if (R(3))
        wr32(R(3), k);
    RETURN(R(1) && n > R(2) ? kTECArrayFullErr : noErr);
}

/* A converter object and everything it owns (a plug-in's context, a
 * chain's two children) let go. */
static void dispose_converter(gaddr o)
{
    gaddr x = obj_extra(o), chain = x ? rd32(x + EXTRA_CHAIN) : 0;
    if (chain) {
        if (rd32(chain + CH_A))
            dispose_converter(rd32(chain + CH_A));
        if (rd32(chain + CH_B))
            dispose_converter(rd32(chain + CH_B));
        tb_DisposePtr(chain);
    }
    gaddr ctx;
    int pi = obj_plugin(o, &ctx);
    if (pi >= 0) {
        plugin_call(pi, PT_DISPOSE, (uint32_t[]){ o, ctx }, 2);
        tb_DisposePtr(ctx);
    }
    obj_dispose(o);
}

/* A converter back to the start of a text (its children too, for a chain). */
static int32_t clear_converter(gaddr o)
{
    gaddr x = obj_extra(o), chain = x ? rd32(x + EXTRA_CHAIN) : 0;
    if (chain) {
        wr32(chain + CH_NPEND, 0);
        int32_t r1 = rd32(chain + CH_A) ? clear_converter(rd32(chain + CH_A)) : noErr;
        int32_t r2 = rd32(chain + CH_B) ? clear_converter(rd32(chain + CH_B)) : noErr;
        return r1 ? r1 : r2;
    }
    gaddr ctx;
    int pi = obj_plugin(o, &ctx);
    if (pi >= 0)
        return plugin_call(pi, PT_CLEAR, (uint32_t[]){ o, ctx }, 2);
    wr8(o + OBJ_NPEND, 0);
    reset_states(o);
    return noErr;
}

/* The converter object for from -> to (nto destinations), or 0 with *err:
 * our own engine when it has every encoding, else a plug-in's for a direct
 * pair, else two children chained through Unicode (at least one a
 * plug-in's, since otherwise we would have the path ourselves). */
static gaddr make_converter(uint32_t from, const uint32_t *to, uint32_t nto, int32_t *err)
{
    *err = noErr;
    bool ours = supported(from);
    for (uint32_t i = 0; i < nto; i++)
        ours = ours && supported(to[i]);
    if (ours) {
        gaddr o = obj_new(TAG_TEC, from, to[0], nto);
        if (!o) {
            *err = memFullErr;
            return 0;
        }
        for (uint32_t i = 0; i < nto && i < MAX_ENC; i++)
            wr32(o + OBJ_ENC + 4 * i, to[i]);
        return o;
    }
    if (nto != 1) {
        *err = kTECNoConversionPathErr;
        return 0;
    }
    int pi = plugin_for_pair(from, to[0]);
    if (pi >= 0) {
        gaddr o = obj_new(TAG_TEC, from, to[0], 1), x = o ? obj_extra(o) : 0;
        if (!x) {
            if (o)
                obj_dispose(o);
            *err = memFullErr;
            return 0;
        }
        wr32(o + OBJ_ENC, to[0]);
        gaddr ctx = plugin_new_converter(pi, o, from, to[0], err);
        if (!ctx) {
            obj_dispose(o);
            return 0;
        }
        wr32(x + EXTRA_PLUGIN_CTX, ctx);
        wr32(x + EXTRA_PLUGIN, (uint32_t)pi + 1);
        return o;
    }
    /* Chain from -> UTF-16 -> to. */
    uint32_t mid = utf16();
    if (is_unicode(from) || is_unicode(to[0])) {
        *err = kTECNoConversionPathErr;
        return 0;
    }
    int a_pi = plugin_for_pair(from, mid), b_pi = plugin_for_pair(mid, to[0]);
    if ((!supported(from) && a_pi < 0) || (!supported(to[0]) && b_pi < 0)) {
        *err = kTECNoConversionPathErr;
        return 0;
    }
    int32_t e1 = noErr, e2 = noErr;
    gaddr A = make_converter(from, &mid, 1, &e1);
    gaddr B = A ? make_converter(mid, to, 1, &e2) : 0;
    gaddr o = B ? obj_new(TAG_TEC, from, to[0], 1) : 0;
    gaddr x = o ? obj_extra(o) : 0;
    gaddr chain = x ? tb_NewPtr(CH_SIZE, false, true) : 0;
    if (!chain) {
        if (A)
            dispose_converter(A);
        if (B)
            dispose_converter(B);
        if (o)
            obj_dispose(o);
        *err = !A ? e1 : !B ? e2 : memFullErr;
        return 0;
    }
    wr32(o + OBJ_ENC, to[0]);
    wr32(chain + CH_A, A);
    wr32(chain + CH_B, B);
    wr32(x + EXTRA_CHAIN, chain);
    return o;
}

static void new_converter(ppc_cpu *c, gaddr out, uint32_t from, const uint32_t *to, uint32_t nto)
{
    if (!out || !nto)
        RETURN(paramErr);
    wr32(out, 0);
    int32_t err;
    gaddr o = make_converter(from, to, nto, &err);
    if (o)
        wr32(out, o);
    RETURN(o ? noErr : err);
}

/* TECCreateConverter(*converter, inputEncoding, outputEncoding) */
static void tec_TECCreateConverter(ppc_cpu *c)
{
    uint32_t to = R(2);
    new_converter(c, R(0), R(1), &to, 1);
}

/* TECCreateConverterFromPath(*converter, path[], count): its ends. */
static void tec_TECCreateConverterFromPath(ppc_cpu *c)
{
    gaddr path = R(1);
    uint32_t n = R(2);
    if (!path || n < 2)
        RETURN(paramErr);
    uint32_t to = rd32(path + 4 * (n - 1));
    new_converter(c, R(0), rd32(path), &to, 1);
}

/* TECCreateOneToManyConverter(*converter, inputEncoding, count, outputEncodings[]) */
static void tec_TECCreateOneToManyConverter(ppc_cpu *c)
{
    uint32_t n = R(2) > MAX_ENC ? MAX_ENC : R(2), to[MAX_ENC];
    if (!R(3))
        RETURN(paramErr);
    for (uint32_t i = 0; i < n; i++)
        to[i] = rd32(R(3) + 4 * i);
    new_converter(c, R(0), R(1), to, n);
}

static void tec_TECDisposeConverter(ppc_cpu *c)
{
    if (!obj_is(R(0), TAG_TEC))
        RETURN(kTECCorruptConverterErr);
    dispose_converter(R(0));
    RETURN(noErr);
}

static void tec_TECClearConverterContextInfo(ppc_cpu *c)
{
    if (!obj_is(R(0), TAG_TEC))
        RETURN(kTECCorruptConverterErr);
    RETURN(clear_converter(R(0)));
}

static void set_basic_options(gaddr o, uint32_t flags)
{
    wr32(o + OBJ_OPTIONS, flags);
    gaddr x = obj_extra(o), chain = x ? rd32(x + EXTRA_CHAIN) : 0;
    if (chain) {
        if (rd32(chain + CH_A))
            set_basic_options(rd32(chain + CH_A), flags);
        if (rd32(chain + CH_B))
            set_basic_options(rd32(chain + CH_B), flags);
        return;
    }
    gaddr ctx;
    if (obj_plugin(o, &ctx) >= 0)
        wr32(ctx + CC_OPTIONS1, flags);
}

/* TECSetBasicOptions(converter, controlFlags) */
static void tec_TECSetBasicOptions(ppc_cpu *c)
{
    if (!obj_is(R(0), TAG_TEC))
        RETURN(kTECCorruptConverterErr);
    set_basic_options(R(0), R(1));
    RETURN(noErr);
}

/* TECGetEncodingList(converter, *count, *handle): the path, a new handle. */
static void tec_TECGetEncodingList(ppc_cpu *c)
{
    gaddr o = R(0);
    if (!obj_is(o, TAG_TEC))
        RETURN(kTECCorruptConverterErr);
    gaddr h = tb_NewHandle(8, false, true);
    if (!h)
        RETURN(memFullErr);
    wr32(rd32(h), rd32(o + OBJ_SRC));
    wr32(rd32(h) + 4, rd32(o + OBJ_DST));
    if (R(1))
        wr32(R(1), 2);
    if (R(2))
        wr32(R(2), h);
    RETURN(noErr);
}

static int32_t tec_status(int r, const conversion *j)
{
    switch (r) {
    case CV_FULL: return kTECOutputBufferFullStatus;
    case CV_MALFORMED: return kTextMalformedInputErr;
    case CV_UNMAPPABLE: return kTECUnmappableElementErr;
    case CV_UNSUPPORTED: return kTECNoConversionPathErr;
    default: return j->fell_back ? kTECUsedFallbacksStatus : noErr; /* a partial character kept */
    }
}

/* After a converter's call: what of the input it took (the pending bytes it
 * started with aren't the caller's), and the cut-short character kept. */
static uint32_t settle_pending(gaddr o, const uint8_t *pend, size_t npend, gaddr in, uint32_t len, size_t used,
                               int r)
{
    size_t total = npend + len, taken = used;
    if (r == CV_PARTIAL && total - used <= MAX_PEND) {
        uint8_t keep[MAX_PEND];
        for (size_t i = used; i < total; i++)
            keep[i - used] = i < npend ? pend[i] : rd8(in + (gaddr)(i - npend));
        gput(o + OBJ_PEND, keep, (uint32_t)(total - used));
        wr8(o + OBJ_NPEND, (uint8_t)(total - used));
        taken = total;
    } else if (used < npend) {
        /* Stopped inside what was kept: keep the rest of it. */
        gput(o + OBJ_PEND, pend + used, (uint32_t)(npend - used));
        wr8(o + OBJ_NPEND, (uint8_t)(npend - used));
        return 0;
    } else {
        wr8(o + OBJ_NPEND, 0);
    }
    return (uint32_t)(taken - npend);
}

static conversion converter_job(gaddr o, bool final)
{
    return (conversion){ .src = rd32(o + OBJ_SRC), .dst = rd32(o + OBJ_DST),
                         .fallbacks = !(rd32(o + OBJ_OPTIONS) & kTECDisableFallbacksMask), .final = final };
}

static int32_t chain_convert(gaddr chain, gaddr in, uint32_t len, gaddr out, uint32_t cap, uint32_t *took,
                             uint32_t *made, bool flush);

/* One converter's text converted (its plug-in's, a chain's, or ours): how
 * much input it took and output it made, and the status. */
static int32_t convert_obj(gaddr o, gaddr in, uint32_t len, gaddr out, uint32_t cap, uint32_t *took, uint32_t *made)
{
    *took = *made = 0;
    gaddr x = obj_extra(o), chain = x ? rd32(x + EXTRA_CHAIN) : 0;
    if (chain)
        return chain_convert(chain, in, len, out, cap, took, made, false);
    gaddr ctx;
    int pi = obj_plugin(o, &ctx);
    if (pi >= 0)
        return plugin_convert(pi, o, ctx, PT_CONVERT, in, len, out, cap, took, made);
    uint8_t pend[MAX_PEND];
    size_t npend = rd8(o + OBJ_NPEND);
    if (npend > MAX_PEND)
        npend = 0;
    gget(pend, o + OBJ_PEND, (uint32_t)npend);
    conversion j = converter_job(o, false);
    codec_state ss, ds;
    load_state(o, EXTRA_SRC_STATE, &ss);
    load_state(o, EXTRA_DST_STATE, &ds);
    j.sst = &ss;
    j.dst_st = &ds;
    int r = convert_guest(&j, in, len, out, cap, pend, npend, false);
    save_state(o, EXTRA_SRC_STATE, &ss);
    save_state(o, EXTRA_DST_STATE, &ds);
    *took = settle_pending(o, pend, npend, in, len, j.used, r);
    *made = (uint32_t)j.produced;
    return tec_status(r, &j);
}

/* One converter's text ended (its kept bytes as fallbacks and the end of
 * the output encoding); the converter starts again. */
static int32_t flush_obj(gaddr o, gaddr out, uint32_t cap, uint32_t *made)
{
    *made = 0;
    gaddr x = obj_extra(o), chain = x ? rd32(x + EXTRA_CHAIN) : 0;
    if (chain) {
        uint32_t took;
        return chain_convert(chain, 0, 0, out, cap, &took, made, true);
    }
    gaddr ctx;
    int pi = obj_plugin(o, &ctx);
    if (pi >= 0) {
        uint32_t took;
        return plugin_convert(pi, o, ctx, PT_FLUSH, 0, 0, out, cap, &took, made);
    }
    uint8_t pend[MAX_PEND];
    size_t npend = rd8(o + OBJ_NPEND);
    if (npend > MAX_PEND)
        npend = 0;
    gget(pend, o + OBJ_PEND, (uint32_t)npend);
    conversion j = converter_job(o, true);
    codec_state ss, ds;
    load_state(o, EXTRA_SRC_STATE, &ss);
    load_state(o, EXTRA_DST_STATE, &ds);
    j.sst = &ss;
    j.dst_st = &ds;
    int r = convert_guest(&j, 0, 0, out, cap, pend, npend, true);
    if (r == CV_OK)
        reset_states(o);
    else
        save_state(o, EXTRA_DST_STATE, &ds);
    settle_pending(o, pend, npend, 0, 0, j.used, r);
    *made = (uint32_t)j.produced;
    return tec_status(r, &j);
}

/* A chained conversion: the input through child A into Unicode, that
 * Unicode through child B into the output.  Intermediate Unicode that a
 * full output buffer leaves behind waits (CH_PEND) for the next call. */
static int32_t chain_convert(gaddr chain, gaddr in, uint32_t len, gaddr out, uint32_t cap, uint32_t *took,
                             uint32_t *made, bool flush)
{
    gaddr A = rd32(chain + CH_A), B = rd32(chain + CH_B);
    *took = *made = 0;
    gaddr mid = tb_NewPtr(CH_MAXPEND, false, true);
    if (!mid)
        return memFullErr;
    uint32_t outpos = 0, inpos = 0;
    int32_t result = noErr;
    /* Drain intermediate left over from a full output last time. */
    uint32_t mp = rd32(chain + CH_NPEND);
    if (mp > CH_MAXPEND)
        mp = 0;
    for (uint32_t bp = 0; bp < mp;) {
        uint32_t tB, mB;
        convert_obj(B, chain + CH_PEND + bp, mp - bp, out + outpos, cap - outpos, &tB, &mB);
        bp += tB;
        outpos += mB;
        if (!tB) { /* output still full: keep what is left */
            for (uint32_t k = 0; k + bp < mp; k++)
                wr8(chain + CH_PEND + k, rd8(chain + CH_PEND + bp + k));
            wr32(chain + CH_NPEND, mp - bp);
            tb_DisposePtr(mid);
            *made = outpos;
            return kTECOutputBufferFullStatus;
        }
    }
    wr32(chain + CH_NPEND, 0);
    for (;;) {
        uint32_t tookA = 0, madeA = 0;
        int32_t ra = noErr;
        if (inpos < len) {
            ra = convert_obj(A, in + inpos, len - inpos, mid, CH_MAXPEND, &tookA, &madeA);
            inpos += tookA;
            *took += tookA;
        } else if (flush) {
            ra = flush_obj(A, mid, CH_MAXPEND, &madeA);
        }
        bool full = false;
        for (uint32_t bp = 0; bp < madeA;) {
            uint32_t tB, mB;
            convert_obj(B, mid + bp, madeA - bp, out + outpos, cap - outpos, &tB, &mB);
            bp += tB;
            outpos += mB;
            if (!tB) {
                for (uint32_t k = 0; k + bp < madeA; k++)
                    wr8(chain + CH_PEND + k, rd8(mid + bp + k));
                wr32(chain + CH_NPEND, madeA - bp);
                result = kTECOutputBufferFullStatus;
                full = true;
                break;
            }
        }
        if (full)
            break;
        if (ra < 0 && ra != kTECUsedFallbacksStatus) { /* child A could not go on */
            result = ra;
            break;
        }
        if (inpos < len && ra == kTECOutputBufferFullStatus)
            continue; /* more input; the intermediate buffer was full */
        if (inpos >= len && (!flush || madeA == 0))
            break;
        if (tookA == 0 && madeA == 0)
            break; /* no progress (input kept, or nothing more to flush) */
    }
    if (flush && result == noErr) { /* end child B's text too */
        uint32_t mB;
        int32_t rb = flush_obj(B, out + outpos, cap - outpos, &mB);
        outpos += mB;
        if (rb == kTECOutputBufferFullStatus)
            result = rb;
    }
    tb_DisposePtr(mid);
    *made = outpos;
    return result;
}

/* TECConvertText(converter, input, inputLength, *actualInputLength, output, outputLength,
 *                *actualOutputLength) */
static void tec_TECConvertText(ppc_cpu *c)
{
    gaddr o = R(0);
    if (!obj_is(o, TAG_TEC))
        RETURN(kTECCorruptConverterErr);
    uint32_t took, made;
    int32_t r = convert_obj(o, R(1), R(2), R(4), R(5), &took, &made);
    if (R(3))
        wr32(R(3), took);
    if (R(6))
        wr32(R(6), made);
    RETURN(r);
}

/* TECFlushText(converter, output, outputLength, *actualOutputLength): the
 * kept bytes, as fallbacks, and the end of the text in the output
 * encoding (back to ASCII, shifted in); the converter starts again. */
static void tec_TECFlushText(ppc_cpu *c)
{
    gaddr o = R(0), out = R(1), actual_out = R(3);
    if (!obj_is(o, TAG_TEC))
        RETURN(kTECCorruptConverterErr);
    uint32_t made;
    int32_t r = flush_obj(o, out, R(2), &made);
    if (actual_out)
        wr32(actual_out, made);
    RETURN(r);
}

/* TECConvertTextToMultipleEncodings(converter, input, inputLength, *actualInputLength,
 *     output, outputLength, *actualOutputLength, runs[], maxRuns, *actualRuns) */
static void multiple(ppc_cpu *c, bool flush)
{
    gaddr o = arg(c, 0);
    gaddr in = flush ? 0 : arg(c, 1), actual_in = flush ? 0 : arg(c, 3);
    uint32_t len = flush ? 0 : arg(c, 2);
    unsigned a = flush ? 1 : 4; /* where output starts */
    gaddr out = arg(c, a), actual_out = arg(c, a + 2), runs = arg(c, a + 3), actual_runs = arg(c, a + 5);
    uint32_t cap = arg(c, a + 1), max_runs = arg(c, a + 4);
    if (!obj_is(o, TAG_TEC))
        RETURN(kTECCorruptConverterErr);
    uint32_t encs[MAX_ENC], n = obj_nenc(o);
    for (uint32_t i = 0; i < n; i++)
        encs[i] = rd32(o + OBJ_ENC + 4 * i);
    uint8_t pend[MAX_PEND];
    size_t npend = rd8(o + OBJ_NPEND);
    if (npend > MAX_PEND)
        npend = 0;
    gget(pend, o + OBJ_PEND, (uint32_t)npend);
    run_conversion rc = { .j = converter_job(o, flush), .encs = encs, .nencs = n, .keep_same = true,
                          .current = ~0u, .runs = runs, .max_runs = max_runs };
    codec_state ss;
    load_state(o, EXTRA_SRC_STATE, &ss);
    rc.j.sst = &ss;
    uint8_t *s = bb_malloc(npend + len + 1, BB_BYTES), *d = bb_malloc((size_t)cap + 1, BB_BYTES);
    int r = CV_FULL;
    if (s && d) {
        memcpy(s, pend, npend);
        if (len)
            gget(s + npend, in, len);
        r = convert_runs(&rc, s, npend + len, d, cap);
        if (rc.j.produced)
            gput(out, d, (uint32_t)rc.j.produced);
    }
    bb_free(s);
    bb_free(d);
    if (flush && r == CV_OK)
        memset(&ss, 0, sizeof ss);
    save_state(o, EXTRA_SRC_STATE, &ss);
    uint32_t took = settle_pending(o, pend, npend, in, len, rc.j.used, r);
    if (actual_in)
        wr32(actual_in, took);
    if (actual_out)
        wr32(actual_out, (uint32_t)rc.j.produced);
    if (actual_runs)
        wr32(actual_runs, rc.nruns);
    RETURN(r < 0 ? kTECArrayFullErr : tec_status(r, &rc.j));
}

static void tec_TECConvertTextToMultipleEncodings(ppc_cpu *c) { multiple(c, false); }

/* TECFlushMultipleEncodings(converter, output, outputLength, *actualOutputLength,
 *                           runs[], maxRuns, *actualRuns) */
static void tec_TECFlushMultipleEncodings(ppc_cpu *c) { multiple(c, true); }

/* ---- The sniffer ---- */

/* TECCreateSniffer(*sniffer, encodings[], count) */
static void tec_TECCreateSniffer(ppc_cpu *c)
{
    gaddr out = R(0), list = R(1);
    uint32_t n = R(2) > MAX_ENC ? MAX_ENC : R(2);
    if (!out)
        RETURN(paramErr);
    wr32(out, 0);
    gaddr o = obj_new(TAG_SNIFF, 0, 0, n);
    if (!o)
        RETURN(memFullErr);
    uint32_t theirs[MAX_PAIRS + 1], ntheirs = plugin_encodings(PT_SNIFFERS, theirs, 0, MAX_PAIRS);
    for (uint32_t i = 0; i < n && list; i++) {
        uint32_t e = rd32(list + 4 * i), k = 0;
        while (k < ntheirs && !same_encoding(theirs[k], e))
            k++;
        if (!supported(e) && k == ntheirs) {
            obj_dispose(o);
            RETURN(kTextUnsupportedEncodingErr);
        }
        wr32(o + OBJ_ENC + 4 * i, e);
    }
    wr32(out, o);
    RETURN(noErr);
}

static void tec_TECDisposeSniffer(ppc_cpu *c)
{
    if (!obj_is(R(0), TAG_SNIFF))
        RETURN(paramErr);
    obj_dispose(R(0));
    RETURN(noErr);
}

/* The sniffer's kept context (its per-encoding counts and states) back to
 * the start, so the next call begins a fresh text. */
static void tec_TECClearSnifferContextInfo(ppc_cpu *c)
{
    if (!obj_is(R(0), TAG_SNIFF))
        RETURN(paramErr);
    gaddr base = sniff_ctx_base(R(0));
    if (base) {
        sniff_state z;
        memset(&z, 0, sizeof z);
        for (uint32_t i = 0; i < obj_nenc(R(0)); i++)
            save_sniff(R(0), i, &z);
    }
    RETURN(noErr);
}

/* Unicode's general categories (unicode_props_gen.c), in TextCommon's
 * numbering: 0 unassigned, 1 control, 4 private use, 14-18 letters. */
typedef struct { uint32_t start; uint8_t value; } uc_run;
extern const uc_run uc_general_runs[];
extern const size_t uc_general_count;

static int general_category(uint32_t cp)
{
    size_t lo = 0, hi = uc_general_count;
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if (uc_general_runs[mid].start <= cp)
            lo = mid;
        else
            hi = mid;
    }
    return uc_general_runs[lo].value;
}

static bool ascii_letter(uint32_t u) { return (u | 0x20) >= 'a' && (u | 0x20) <= 'z'; }

/* How well text reads as an encoding.  Errors: bytes that aren't
 * characters in it, and characters text doesn't hold (controls other than
 * white space and, in ISO-2022, escape; unassigned code points; the
 * replacement character).  Features: what only text in it would have:
 * multibyte characters and shifts (the bytes beyond the units they made);
 * in a 1-byte encoding, a Latin, Greek or Cyrillic letter beyond ASCII
 * next to an ASCII letter (as in "café"); in UTF-16 and UTF-32, a byte
 * order mark or a Latin letter.  Each counted up to its limit. */
static void sniff_feed(uint32_t e, sniff_state *s, const uint8_t *in, size_t n, uint32_t max_errs,
                       uint32_t max_features)
{
    size_t np = s->npend <= MAX_PEND ? s->npend : 0, total = np + n, cap = total + 8, pos = 0;
    uint8_t *b = bb_malloc(total + 1, BB_BYTES);
    uint16_t *u = b ? bb_malloc(cap * sizeof *u, BB_BYTES) : NULL;
    if (!b || !u) {
        bb_free(b);
        bb_free(u);
        return;
    }
    memcpy(b, s->pend, np);
    if (n)
        memcpy(b + np, in, n);
    bool wide = is_unicode(e) && te_format(e) != kUnicodeUTF8Format && te_format(e) != kUnicodeUTF7Format;
    bool escapes = stateful(e) != SF_NONE && stateful(e) != SF_UTF7 && stateful(e) != SF_HZ;
    while (pos < total && s->errs < max_errs) {
        size_t used, k;
        int st = decode(e, &s->state, b + pos, total - pos, &used, u, cap, &k);
        if (used > k && !wide)
            s->features += (uint32_t)(used - k);
        bool single = used == k; /* a byte a character: a 1-byte encoding's text */
        for (size_t i = 0; i < k; i++) {
            uint32_t cp = u[i];
            if (is_high(cp) && i + 1 < k && is_low(u[i + 1]))
                cp = 0x10000 + ((cp - 0xD800) << 10) + (u[i + 1] - 0xDC00u);
            int cat = general_category(cp);
            bool white = cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f';
            if (cp == 0xFFFD || cat == 0 || (cat == 1 && !white && !(cp == 0x1B && escapes)))
                s->errs++;
            else if (wide && (cp == 0xFEFF || (cp < 0x80 && ascii_letter(cp))))
                s->features++;
            else if (single && cp >= 0x80 && cp < 0x0530 && cat >= 14 && cat <= 18 &&
                     ((i > 0 && ascii_letter(u[i - 1])) || (i + 1 < k && ascii_letter(u[i + 1]))))
                s->features++;
            if (cp >= 0x10000)
                i++;
        }
        pos += used;
        if (st == HT_INVALID) {
            s->errs++;
            pos++;
        } else if (st != HT_FULL) {
            if (st == HT_UNSUPPORTED)
                s->errs = max_errs;
            break; /* HT_OK or a character cut short at the chunk's end */
        }
    }
    /* The bytes of a character cut short wait for the next chunk. */
    size_t left = total - pos;
    s->npend = (uint8_t)(left <= MAX_PEND ? left : 0);
    if (s->npend)
        memcpy(s->pend, b + pos, s->npend);
    bb_free(b);
    bb_free(u);
    if (s->errs > max_errs)
        s->errs = max_errs;
    if (s->features > max_features)
        s->features = max_features;
}

/* A whole text in one call (no kept context). */
static void sniff(uint32_t e, const uint8_t *b, size_t n, uint32_t max_errs, uint32_t max_features, uint32_t *errs,
                  uint32_t *features)
{
    sniff_state s;
    memset(&s, 0, sizeof s);
    sniff_feed(e, &s, b, n, max_errs, max_features);
    *errs = s.errs;
    *features = s.features;
}

/* TECSniffTextEncoding(sniffer, input, length, encodings[], count, numErrs[], maxErrs,
 *                      numFeatures[], maxFeatures): the encodings put in order, the likeliest
 * (fewest errors, then most features) first. */
static void tec_TECSniffTextEncoding(ppc_cpu *c)
{
    gaddr o = arg(c, 0), in = arg(c, 1), encs = arg(c, 3), errs = arg(c, 5), feats = arg(c, 7);
    uint32_t len = arg(c, 2), n = arg(c, 4), max_errs = arg(c, 6), max_feats = arg(c, 8);
    if (!obj_is(o, TAG_SNIFF) || !encs)
        RETURN(paramErr);
    if (n > MAX_ENC)
        n = MAX_ENC;
    uint8_t *b = bb_malloc((size_t)len + 1, BB_BYTES);
    if (!b)
        RETURN(memFullErr);
    if (len)
        gget(b, in, len);
    uint32_t e[MAX_ENC], ne[MAX_ENC], nf[MAX_ENC], mx = max_errs ? max_errs : 1;
    gaddr ctx = sniff_ctx_base(o);
    uint32_t ns = obj_nenc(o);
    for (uint32_t i = 0; i < n; i++) {
        e[i] = rd32(encs + 4 * i);
        /* The slot that keeps this encoding's context across calls (its
         * place in the list the sniffer was made with), if any. */
        int slot = -1;
        for (uint32_t j = 0; ctx && j < ns && slot < 0; j++)
            if (same_encoding(rd32(o + OBJ_ENC + 4 * j), e[i]))
                slot = (int)j;
        sniff_state s;
        if (slot >= 0)
            load_sniff(o, (uint32_t)slot, &s);
        else
            memset(&s, 0, sizeof s);
        uint32_t pe, pf;
        if (!supported(e[i]) && plugin_sniff(e[i], in, len, mx, max_feats, &pe, &pf)) {
            /* A plug-in's sniffer has no state we keep; add this chunk's
             * counts to the running ones. */
            s.errs = s.errs + pe > mx ? mx : s.errs + pe;
            s.features = s.features + pf > max_feats ? max_feats : s.features + pf;
        } else {
            sniff_feed(e[i], &s, b, len, mx, max_feats);
        }
        ne[i] = s.errs;
        nf[i] = s.features;
        if (slot >= 0)
            save_sniff(o, (uint32_t)slot, &s);
    }
    bb_free(b);
    /* A stable insertion sort. */
    for (uint32_t i = 1; i < n; i++)
        for (uint32_t k = i; k > 0 && (ne[k] < ne[k - 1] || (ne[k] == ne[k - 1] && nf[k] > nf[k - 1])); k--) {
            uint32_t t;
            t = e[k], e[k] = e[k - 1], e[k - 1] = t;
            t = ne[k], ne[k] = ne[k - 1], ne[k - 1] = t;
            t = nf[k], nf[k] = nf[k - 1], nf[k - 1] = t;
        }
    for (uint32_t i = 0; i < n; i++) {
        wr32(encs + 4 * i, e[i]);
        if (errs)
            wr32(errs + 4 * i, ne[i]);
        if (feats)
            wr32(feats + 4 * i, nf[i]);
    }
    RETURN(noErr);
}

/* ---------------------------------------------------------------------- */

/* ---------------------------------------------------------------------- */
/* For Core Foundation's strings (carbon_cfstring.c) */

bool tec_encoding_available(uint32_t e) { return supported(e); }

int tec_decode(uint32_t e, const uint8_t *in, size_t n, size_t *used, uint16_t *out, size_t cap, size_t *produced)
{
    return decode(e, NULL, in, n, used, out, cap, produced);
}

int tec_encode(uint32_t e, const uint16_t *in, size_t n, size_t *used, uint8_t *out, size_t cap, size_t *produced)
{
    return encode(e, NULL, in, n, used, out, cap, produced);
}

/* An encoding's name as GetTextEncodingName gives it, or NULL. */
const char *tec_encoding_name(uint32_t e)
{
    uint32_t base = is_unicode(e) ? 0x100 : te_base(e);
    for (unsigned i = 0; i < NELEM(encoding_names); i++)
        if (encoding_names[i].base == base)
            return encoding_names[i].name;
    return NULL;
}

/* The Internet's preferred name for an encoding, or NULL. */
const char *tec_internet_name(uint32_t e)
{
    uint32_t key = is_unicode(e) ? (e & 0xFC000000u) | 0x100 : te_base(e);
    for (unsigned i = 0; i < NELEM(internet_names); i++)
        if (internet_names[i].encoding == key)
            return internet_names[i].name;
    return NULL;
}

/* An encoding from any of its Internet names, ignoring case. */
bool tec_encoding_of_internet_name(const char *name, uint32_t *e)
{
    for (unsigned i = 0; i < NELEM(internet_names); i++) {
        const char *a = internet_names[i].name, *b = name;
        while (*a && *b && (*a | 0x20) == (*b | 0x20))
            a++, b++;
        if (!*a && !*b) {
            *e = internet_names[i].encoding;
            return true;
        }
    }
    return false;
}

/* The encodings there are (up to max of them); how many. */
unsigned tec_available_encodings(uint32_t *out, unsigned max)
{
    unsigned k = 0;
    for (unsigned i = 0; i < NELEM(candidates); i++)
        if (supported(candidates[i]) && k < max)
            out[k++] = candidates[i];
    return k;
}

const ppc_export tec_exports[] = {
    /* TextCommon */
    { "CreateTextEncoding", tc_CreateTextEncoding },
    { "GetScriptInfoFromTextEncoding", tc_GetScriptInfoFromTextEncoding },
    { "GetTextEncodingBase", tc_GetTextEncodingBase },
    { "GetTextEncodingFormat", tc_GetTextEncodingFormat },
    { "GetTextEncodingFromScriptInfo", tc_GetTextEncodingFromScriptInfo },
    { "GetTextEncodingName", tc_GetTextEncodingName },
    { "GetTextEncodingVariant", tc_GetTextEncodingVariant },
    { "NearestMacTextEncodings", tc_NearestMacTextEncodings },
    { "ResolveDefaultTextEncoding", tc_ResolveDefaultTextEncoding },
    { "RevertTextEncodingToScriptInfo", tc_RevertTextEncodingToScriptInfo },
    { "TECGetInfo", tc_TECGetInfo },
    { "UpgradeScriptInfoToTextEncoding", tc_UpgradeScriptInfoToTextEncoding },
    /* UnicodeConverter */
    { "ChangeTextToUnicodeInfo", uc_ChangeTextToUnicodeInfo },
    { "ChangeUnicodeToTextInfo", uc_ChangeUnicodeToTextInfo },
    { "ConvertFromPStringToUnicode", uc_ConvertFromPStringToUnicode },
    { "ConvertFromTextToUnicode", uc_ConvertFromTextToUnicode },
    { "ConvertFromUnicodeToPString", uc_ConvertFromUnicodeToPString },
    { "ConvertFromUnicodeToScriptCodeRun", uc_ConvertFromUnicodeToScriptCodeRun },
    { "ConvertFromUnicodeToText", uc_ConvertFromUnicodeToText },
    { "ConvertFromUnicodeToTextRun", uc_ConvertFromUnicodeToTextRun },
    { "CreateTextToUnicodeInfo", uc_CreateTextToUnicodeInfo },
    { "CreateTextToUnicodeInfoByEncoding", uc_CreateTextToUnicodeInfoByEncoding },
    { "CreateUnicodeToTextInfo", uc_CreateUnicodeToTextInfo },
    { "CreateUnicodeToTextInfoByEncoding", uc_CreateUnicodeToTextInfoByEncoding },
    { "CreateUnicodeToTextRunInfo", uc_CreateUnicodeToTextRunInfo },
    { "CreateUnicodeToTextRunInfoByEncoding", uc_CreateUnicodeToTextRunInfoByEncoding },
    { "CreateUnicodeToTextRunInfoByScriptCode", uc_CreateUnicodeToTextRunInfoByScriptCode },
    { "DisposeTextToUnicodeInfo", uc_DisposeTextToUnicodeInfo },
    { "DisposeUnicodeToTextInfo", uc_DisposeUnicodeToTextInfo },
    { "DisposeUnicodeToTextRunInfo", uc_DisposeUnicodeToTextRunInfo },
    { "ResetTextToUnicodeInfo", uc_ResetInfo },
    { "ResetUnicodeToTextInfo", uc_ResetInfo },
    { "ResetUnicodeToTextRunInfo", uc_ResetInfo },
    { "SetFallbackUnicodeToText", uc_SetFallback },
    { "SetFallbackUnicodeToTextRun", uc_SetFallbackRun },
    { "TruncateForTextToUnicode", uc_TruncateForTextToUnicode },
    { "TruncateForUnicodeToText", uc_TruncateForUnicodeToText },
    /* TextEncodingConverter */
    { "TECClearConverterContextInfo", tec_TECClearConverterContextInfo },
    { "TECClearSnifferContextInfo", tec_TECClearSnifferContextInfo },
    { "TECConvertText", tec_TECConvertText },
    { "TECConvertTextToMultipleEncodings", tec_TECConvertTextToMultipleEncodings },
    { "TECCountAvailableSniffers", tec_TECCountAvailableSniffers },
    { "TECCountAvailableTextEncodings", tec_TECCountAvailableTextEncodings },
    { "CountUnicodeMappings", tec_CountUnicodeMappings },
    { "QueryUnicodeMappings", tec_QueryUnicodeMappings },
    { "TECCountDestinationTextEncodings", tec_TECCountDestinationTextEncodings },
    { "TECCountDirectTextEncodingConversions", tec_TECCountDirectTextEncodingConversions },
    { "TECCountMailTextEncodings", tec_TECCountMailTextEncodings },
    { "TECCountSubTextEncodings", tec_TECCountSubTextEncodings },
    { "TECCountWebTextEncodings", tec_TECCountWebTextEncodings },
    { "TECCreateConverter", tec_TECCreateConverter },
    { "TECCreateConverterFromPath", tec_TECCreateConverterFromPath },
    { "TECCreateOneToManyConverter", tec_TECCreateOneToManyConverter },
    { "TECCreateSniffer", tec_TECCreateSniffer },
    { "TECDisposeConverter", tec_TECDisposeConverter },
    { "TECDisposeSniffer", tec_TECDisposeSniffer },
    { "TECFlushMultipleEncodings", tec_TECFlushMultipleEncodings },
    { "TECFlushText", tec_TECFlushText },
    { "TECGetAvailableSniffers", tec_TECGetAvailableSniffers },
    { "TECGetAvailableTextEncodings", tec_TECGetAvailableTextEncodings },
    { "TECGetDestinationTextEncodings", tec_TECGetDestinationTextEncodings },
    { "TECGetDirectTextEncodingConversions", tec_TECGetDirectTextEncodingConversions },
    { "TECGetEncodingList", tec_TECGetEncodingList },
    { "TECGetMailTextEncodings", tec_TECGetMailTextEncodings },
    { "TECGetSubTextEncodings", tec_TECGetSubTextEncodings },
    { "TECGetTextEncodingFromInternetName", tec_TECGetTextEncodingFromInternetName },
    { "TECGetTextEncodingInternetName", tec_TECGetTextEncodingInternetName },
    { "TECGetWebTextEncodings", tec_TECGetWebTextEncodings },
    { "TECSetBasicOptions", tec_TECSetBasicOptions },
    { "TECSniffTextEncoding", tec_TECSniffTextEncoding },
};
const unsigned tec_export_count = sizeof tec_exports / sizeof tec_exports[0];
