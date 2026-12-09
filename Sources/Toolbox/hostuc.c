/*
 * The host's Unicode and locale services (hostuc.h): CoreFoundation's on
 * macOS, ICU's elsewhere (Linux); on its own because CoreFoundation's
 * headers and the Toolbox's both define noErr.  The ICU side answers as
 * CoreFoundation does (which is ICU underneath for collation and breaks),
 * but for Japanese words: ICU's dictionary word breaker stands in for
 * macOS's tokenizer, which has a morphological analyser, so some
 * compounds and inflected forms split elsewhere.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hostuc.h"

#if defined(__APPLE__) && !defined(HOSTTEXT_ICONV)
#include <CoreFoundation/CoreFoundation.h>

bool hu_available(void) { return true; }

static CFLocaleRef make_locale(const char *id)
{
    if (!id)
        return CFLocaleCopyCurrent();
    CFStringRef s = CFStringCreateWithCString(NULL, id, kCFStringEncodingUTF8);
    if (!s)
        return NULL;
    CFLocaleRef l = CFLocaleCreate(NULL, s);
    CFRelease(s);
    return l;
}

bool hu_canonical_locale(const char *in, char *out, size_t cap)
{
    CFStringRef s = CFStringCreateWithCString(NULL, in, kCFStringEncodingUTF8);
    if (!s)
        return false;
    CFStringRef c = CFLocaleCreateCanonicalLocaleIdentifierFromString(NULL, s);
    CFRelease(s);
    if (!c)
        return false;
    bool ok = CFStringGetCString(c, out, (CFIndex)cap, kCFStringEncodingUTF8) && out[0];
    CFRelease(c);
    return ok;
}

bool hu_current_locale(char *out, size_t cap)
{
    CFLocaleRef l = CFLocaleCopyCurrent();
    CFStringRef id = CFLocaleGetIdentifier(l);
    bool ok = id && CFStringGetCString(id, out, (CFIndex)cap, kCFStringEncodingUTF8);
    CFRelease(l);
    return ok;
}

static bool copy_units(CFStringRef s, uint16_t *out, size_t cap, size_t *n)
{
    CFIndex len = CFStringGetLength(s);
    *n = (size_t)len;
    if ((size_t)len > cap)
        return false;
    CFStringGetCharacters(s, CFRangeMake(0, len), out);
    return true;
}

bool hu_locale_display_name(const char *locale, const char *display, uint16_t *out, size_t cap, size_t *n)
{
    CFLocaleRef d = make_locale(display);
    CFStringRef id = CFStringCreateWithCString(NULL, locale, kCFStringEncodingUTF8);
    if (!d || !id) {
        if (d)
            CFRelease(d);
        if (id)
            CFRelease(id);
        return false;
    }
    CFStringRef name = CFLocaleCopyDisplayNameForPropertyValue(d, kCFLocaleIdentifier, id);
    CFRelease(d);
    CFRelease(id);
    if (!name)
        return false;
    bool ok = copy_units(name, out, cap, n);
    CFRelease(name);
    return ok;
}

bool hu_language_name(const char *lang, uint16_t *out, size_t cap, size_t *n)
{
    CFLocaleRef d = CFLocaleCreate(NULL, CFSTR("en"));
    CFStringRef id = CFStringCreateWithCString(NULL, lang, kCFStringEncodingUTF8);
    if (!d || !id) {
        if (d)
            CFRelease(d);
        if (id)
            CFRelease(id);
        return false;
    }
    CFStringRef name = CFLocaleCopyDisplayNameForPropertyValue(d, kCFLocaleLanguageCode, id);
    CFRelease(d);
    CFRelease(id);
    if (!name)
        return false;
    bool ok = copy_units(name, out, cap, n);
    CFRelease(name);
    return ok;
}

size_t hu_available_locales(char (*out)[32], size_t max)
{
    CFArrayRef a = CFLocaleCopyAvailableLocaleIdentifiers();
    size_t n = 0;
    for (CFIndex i = 0; a && i < CFArrayGetCount(a) && n < max; i++) {
        char id[64];
        if (CFStringGetCString(CFArrayGetValueAtIndex(a, i), id, sizeof id, kCFStringEncodingUTF8) && strlen(id) < 32)
            strcpy(out[n++], id);
    }
    if (a)
        CFRelease(a);
    return n;
}

static CFStringRef make_string(const uint16_t *t, size_t n)
{
    return CFStringCreateWithCharacters(NULL, t, (CFIndex)n);
}

bool hu_compare_text(const uint16_t *a, size_t an, const uint16_t *b, size_t bn, uint32_t options,
                     const char *locale, bool use_locale, int *order)
{
    CFStringRef sa = make_string(a, an), sb = make_string(b, bn);
    CFLocaleRef loc = use_locale ? make_locale(locale) : NULL;
    if (!sa || !sb || (use_locale && !loc)) {
        if (sa)
            CFRelease(sa);
        if (sb)
            CFRelease(sb);
        if (loc)
            CFRelease(loc);
        return false;
    }
    CFOptionFlags f = 0;
    if (options & (1u << 3))
        f |= kCFCompareCaseInsensitive;
    if (options & (1u << 4))
        f |= kCFCompareDiacriticInsensitive;
    if (options & (1u << 2))
        f |= kCFCompareWidthInsensitive;
    if (options & (1u << 1))
        f |= kCFCompareNonliteral;
    if (options & (1u << 17))
        f |= kCFCompareNumerically;
    CFComparisonResult r = CFStringCompareWithOptionsAndLocale(sa, sb, CFRangeMake(0, (CFIndex)an), f, loc);
    CFRelease(sa);
    CFRelease(sb);
    if (loc)
        CFRelease(loc);
    *order = r < 0 ? -1 : r > 0 ? 1 : 0;
    return true;
}

/* The text as code points, decomposed (and folded as asked). */
static CFMutableStringRef folded(const uint16_t *t, size_t n, bool fold_case, bool strip_marks, bool fold_width)
{
    CFMutableStringRef s = CFStringCreateMutable(NULL, 0);
    CFStringAppendCharacters(s, t, (CFIndex)n);
    CFStringNormalize(s, kCFStringNormalizationFormD);
    if (fold_case || strip_marks || fold_width) {
        CFOptionFlags f = (fold_case ? kCFCompareCaseInsensitive : 0) | (strip_marks ? kCFCompareDiacriticInsensitive : 0) |
                          (fold_width ? kCFCompareWidthInsensitive : 0);
        CFStringFold(s, f, NULL);
        if (strip_marks) {
            CFStringNormalize(s, kCFStringNormalizationFormD);
            CFMutableStringRef out = CFStringCreateMutable(NULL, 0);
            CFCharacterSetRef marks = CFCharacterSetGetPredefined(kCFCharacterSetNonBase);
            for (CFIndex i = 0; i < CFStringGetLength(s); i++) {
                UniChar c = CFStringGetCharacterAtIndex(s, i);
                if (!CFCharacterSetIsCharacterMember(marks, c))
                    CFStringAppendCharacters(out, &c, 1);
            }
            CFRelease(s);
            s = out;
        }
    }
    return s;
}

static size_t put_cp(uint32_t *out, size_t max, size_t at, uint32_t v)
{
    if (at < max)
        out[at] = v;
    return at + 1;
}

size_t hu_collation_key(const uint16_t *t, size_t n, uint32_t options, uint32_t *out, size_t max)
{
    bool case_i = options & (1u << 3), dia_i = options & (1u << 4), width_i = options & (1u << 2);
    bool digits = options & (1u << 17);
    size_t at = 0;
    /* Primary: the letters alone, in one case, marks and width folded. */
    CFMutableStringRef p = folded(t, n, true, true, true);
    CFIndex len = CFStringGetLength(p);
    for (CFIndex i = 0; i < len; i++) {
        UniChar c = CFStringGetCharacterAtIndex(p, i);
        if (digits && c >= '0' && c <= '9') {
            CFIndex j = i;
            while (j < len && CFStringGetCharacterAtIndex(p, j) >= '0' && CFStringGetCharacterAtIndex(p, j) <= '9')
                j++;
            CFIndex k = i;
            while (k < j - 1 && CFStringGetCharacterAtIndex(p, k) == '0')
                k++;
            at = put_cp(out, max, at, 0x30000);
            at = put_cp(out, max, at, (uint32_t)(j - k));
            for (; k < j; k++)
                at = put_cp(out, max, at, (uint32_t)CFStringGetCharacterAtIndex(p, k) + 1);
            i = j - 1;
            continue;
        }
        at = put_cp(out, max, at, (uint32_t)c + 1);
    }
    CFRelease(p);
    at = put_cp(out, max, at, 0);
    /* Secondary: the marks, as the text decomposes (case folded). */
    if (!dia_i) {
        CFMutableStringRef s = folded(t, n, true, false, width_i);
        for (CFIndex i = 0; i < CFStringGetLength(s); i++)
            at = put_cp(out, max, at, (uint32_t)CFStringGetCharacterAtIndex(s, i) + 1);
        CFRelease(s);
        at = put_cp(out, max, at, 0);
    }
    /* Tertiary: case, lower before upper. */
    if (!case_i) {
        CFMutableStringRef s = folded(t, n, false, false, width_i);
        CFCharacterSetRef upper = CFCharacterSetGetPredefined(kCFCharacterSetUppercaseLetter);
        for (CFIndex i = 0; i < CFStringGetLength(s); i++)
            at = put_cp(out, max, at, CFCharacterSetIsCharacterMember(upper, CFStringGetCharacterAtIndex(s, i)) ? 2 : 1);
        CFRelease(s);
        at = put_cp(out, max, at, 0);
    }
    return at;
}

size_t hu_text_breaks(const uint16_t *t, size_t n, int unit, const char *locale, uint32_t *offs, size_t max)
{
    size_t k = 0;
    CFStringRef s = make_string(t, n);
    if (!s)
        return 0;
    if (unit <= 1) {
        for (CFIndex i = 0; i < (CFIndex)n;) {
            if (k < max)
                offs[k] = (uint32_t)i;
            k++;
            CFRange r = unit == 0 ? CFRangeMake(i, 1) : CFStringGetRangeOfComposedCharactersAtIndex(s, i);
            if (unit == 0 && CFStringGetCharacterAtIndex(s, i) >= 0xD800 && CFStringGetCharacterAtIndex(s, i) < 0xDC00 &&
                i + 1 < (CFIndex)n)
                r.length = 2;
            i += r.length > 0 ? r.length : 1;
        }
    } else {
        CFLocaleRef loc = locale ? make_locale(locale) : NULL;
        CFStringTokenizerRef tok = CFStringTokenizerCreate(
            NULL, s, CFRangeMake(0, (CFIndex)n), unit == 2 ? kCFStringTokenizerUnitWordBoundary : kCFStringTokenizerUnitLineBreak, loc);
        CFIndex end = 0;
        if (n && tok) {
            while (CFStringTokenizerAdvanceToNextToken(tok) != kCFStringTokenizerTokenNone) {
                CFRange r = CFStringTokenizerGetCurrentTokenRange(tok);
                if (r.location > end) { /* a gap the tokenizer skipped is a piece of its own */
                    if (k < max)
                        offs[k] = (uint32_t)end;
                    k++;
                }
                if (k < max)
                    offs[k] = (uint32_t)r.location;
                k++;
                end = r.location + r.length;
            }
        }
        if (tok)
            CFRelease(tok);
        if (loc)
            CFRelease(loc);
        if (n && end < (CFIndex)n) {
            if (k < max)
                offs[k] = (uint32_t)end;
            k++;
        }
        /* collapse repeats */
        size_t m = 0;
        for (size_t i = 0; i < k && i < max; i++)
            if (m == 0 || offs[m - 1] != offs[i])
                offs[m++] = offs[i];
        k = k < max ? m : k;
    }
    if (k < max)
        offs[k] = (uint32_t)n;
    k++;
    CFRelease(s);
    return k;
}

size_t hu_tokens(const uint16_t *t, size_t n, const char *locale, uint32_t *start, uint32_t *len, size_t max)
{
    CFStringRef s = make_string(t, n);
    if (!s)
        return 0;
    CFLocaleRef loc = locale ? make_locale(locale) : NULL;
    CFStringTokenizerRef tok =
        CFStringTokenizerCreate(NULL, s, CFRangeMake(0, (CFIndex)n), kCFStringTokenizerUnitWordBoundary, loc);
    size_t k = 0;
    CFIndex end = 0;
    while (n && tok && CFStringTokenizerAdvanceToNextToken(tok) != kCFStringTokenizerTokenNone) {
        CFRange r = CFStringTokenizerGetCurrentTokenRange(tok);
        if (r.location > end && k < max) { /* what lies between words: one piece */
            start[k] = (uint32_t)end;
            len[k] = (uint32_t)(r.location - end);
            k++;
        }
        if (k < max) {
            start[k] = (uint32_t)r.location;
            len[k] = (uint32_t)r.length;
            k++;
        }
        end = r.location + r.length;
    }
    if (n && end < (CFIndex)n && k < max) {
        start[k] = (uint32_t)end;
        len[k] = (uint32_t)((CFIndex)n - end);
        k++;
    }
    if (tok)
        CFRelease(tok);
    if (loc)
        CFRelease(loc);
    CFRelease(s);
    return k;
}

#elif __has_include(<unicode/ucol.h>)
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/ucol.h>
#include <unicode/uloc.h>
#include <unicode/unorm2.h>
#include <unicode/ustring.h>
#include <unicode/utf16.h>

bool hu_available(void) { return true; }

/* The user's locale: ICU's default (from LANG and LC_ALL), with the C or
 * POSIX locale of a container or a service taken as en_US, as a Mac left
 * at its settings would say (en_US_POSIX collates by code point, every
 * capital before every small letter). */
static const char *user_locale(void)
{
    const char *d = uloc_getDefault();
    if (!d || !*d || !strncmp(d, "en_US_POSIX", 11) || !strcmp(d, "c") || !strcmp(d, "posix") ||
        !strcmp(d, "root"))
        return "en_US";
    return d;
}

bool hu_canonical_locale(const char *in, char *out, size_t cap)
{
    UErrorCode st = U_ZERO_ERROR;
    int32_t n = uloc_canonicalize(in, out, (int32_t)cap, &st);
    return U_SUCCESS(st) && st != U_STRING_NOT_TERMINATED_WARNING && n > 0;
}

bool hu_current_locale(char *out, size_t cap)
{
    UErrorCode st = U_ZERO_ERROR;
    int32_t n = uloc_getBaseName(user_locale(), out, (int32_t)cap, &st); /* no @keywords, as CFLocale's */
    return U_SUCCESS(st) && st != U_STRING_NOT_TERMINATED_WARNING && n > 0;
}

/* A name ICU gave into the caller's buffer: false if it failed, fell back
 * to the code itself (a warning) or did not fit (*n says how long). */
static bool gave_name(int32_t len, UErrorCode st, size_t cap, size_t *n)
{
    *n = len > 0 ? (size_t)len : 0;
    return U_SUCCESS(st) && st != U_USING_DEFAULT_WARNING && len > 0 && (size_t)len <= cap;
}

bool hu_locale_display_name(const char *locale, const char *display, uint16_t *out, size_t cap, size_t *n)
{
    UErrorCode st = U_ZERO_ERROR;
    int32_t len = uloc_getDisplayName(locale, display ? display : user_locale(), out, (int32_t)cap, &st);
    return gave_name(len, st, cap, n);
}

bool hu_language_name(const char *lang, uint16_t *out, size_t cap, size_t *n)
{
    UErrorCode st = U_ZERO_ERROR;
    int32_t len = uloc_getDisplayLanguage(lang, "en", out, (int32_t)cap, &st);
    return gave_name(len, st, cap, n);
}

size_t hu_available_locales(char (*out)[32], size_t max)
{
    size_t n = 0;
    for (int32_t i = 0; i < uloc_countAvailable() && n < max; i++) {
        const char *id = uloc_getAvailable(i);
        if (id && strlen(id) < 32)
            strcpy(out[n++], id);
    }
    return n;
}

/* ---- Folding, as CFStringFold does it ---- */

typedef struct {
    UChar *u;
    size_t n, cap;
} ubuf;

static void ub_put(ubuf *b, const UChar *u, size_t n)
{
    if (b->n + n > b->cap) {
        size_t c = (b->n + n) * 2 + 16;
        UChar *g = bb_realloc(b->u, c * sizeof *g, BB_BYTES);
        if (!g)
            return;
        b->u = g;
        b->cap = c;
    }
    memcpy(b->u + b->n, u, n * sizeof *u);
    b->n += n;
}

/* The text through one of ICU's normalizers. */
static ubuf normalized(const UNormalizer2 *norm, const UChar *t, size_t n)
{
    ubuf b = { 0 };
    UErrorCode st = U_ZERO_ERROR;
    int32_t len = n ? unorm2_normalize(norm, t, (int32_t)n, NULL, 0, &st) : 0;
    if (len <= 0)
        return b;
    b.cap = (size_t)len + 1;
    b.u = bb_malloc(b.cap * sizeof *b.u, BB_BYTES);
    st = U_ZERO_ERROR;
    if (b.u && unorm2_normalize(norm, t, (int32_t)n, b.u, (int32_t)b.cap, &st) == len && U_SUCCESS(st))
        b.n = (size_t)len;
    return b;
}

/* The text decomposed (NFD) and folded as asked: case (full case folding),
 * width (the compatibility forms that are only wide or narrow) and marks
 * (dropped: CoreFoundation's non-base set, Mn, Mc and Me). */
static ubuf folded(const UChar *t, size_t n, bool fold_case, bool strip_marks, bool fold_width)
{
    UErrorCode st = U_ZERO_ERROR;
    const UNormalizer2 *nfd = unorm2_getNFDInstance(&st), *nfkd = unorm2_getNFKDInstance(&st);
    if (U_FAILURE(st))
        return (ubuf){ 0 };
    ubuf s = normalized(nfd, t, n);
    if (fold_width) {
        ubuf w = { 0 };
        for (size_t i = 0; i < s.n;) {
            size_t at = i;
            UChar32 c;
            U16_NEXT(s.u, i, s.n, c);
            int dt = u_getIntPropertyValue(c, UCHAR_DECOMPOSITION_TYPE);
            if (dt == U_DT_WIDE || dt == U_DT_NARROW) {
                ubuf d = normalized(nfkd, s.u + at, i - at);
                ub_put(&w, d.u, d.n);
                bb_free(d.u);
            } else {
                ub_put(&w, s.u + at, i - at);
            }
        }
        bb_free(s.u);
        s = w;
    }
    if (fold_case && s.n) {
        st = U_ZERO_ERROR;
        int32_t len = u_strFoldCase(NULL, 0, s.u, (int32_t)s.n, U_FOLD_CASE_DEFAULT, &st);
        UChar *f = len > 0 ? bb_malloc(((size_t)len + 1) * sizeof *f, BB_BYTES) : NULL;
        st = U_ZERO_ERROR;
        if (f && u_strFoldCase(f, len + 1, s.u, (int32_t)s.n, U_FOLD_CASE_DEFAULT, &st) == len && U_SUCCESS(st)) {
            bb_free(s.u);
            s = (ubuf){ f, (size_t)len, (size_t)len + 1 };
        } else {
            bb_free(f);
        }
    }
    if (strip_marks) {
        ubuf d = normalized(nfd, s.u, s.n); /* folding may have composed */
        bb_free(s.u);
        s = (ubuf){ 0 };
        for (size_t i = 0; i < d.n;) {
            size_t at = i;
            UChar32 c;
            U16_NEXT(d.u, i, d.n, c);
            int8_t gc = u_charType(c);
            if (gc != U_NON_SPACING_MARK && gc != U_COMBINING_SPACING_MARK && gc != U_ENCLOSING_MARK)
                ub_put(&s, d.u + at, i - at);
        }
        bb_free(d.u);
    }
    return s;
}

/* ---- Comparing ---- */

static bool is_digit(UChar c) { return c >= '0' && c <= '9'; }

/* Without a locale CoreFoundation compares the (folded) texts unit by
 * unit, not by a collation ("Zebra" before "apple"), and runs of digits
 * by their value when asked. */
static int compare_literal(const UChar *a, size_t an, const UChar *b, size_t bn, bool numeric)
{
    size_t i = 0, j = 0;
    while (i < an && j < bn) {
        if (numeric && is_digit(a[i]) && is_digit(b[j])) {
            size_t ie = i, je = j;
            while (ie < an && is_digit(a[ie]))
                ie++;
            while (je < bn && is_digit(b[je]))
                je++;
            while (i < ie - 1 && a[i] == '0')
                i++;
            while (j < je - 1 && b[j] == '0')
                j++;
            if (ie - i != je - j)
                return ie - i < je - j ? -1 : 1;
            for (; i < ie; i++, j++)
                if (a[i] != b[j])
                    return a[i] < b[j] ? -1 : 1;
            continue;
        }
        if (a[i] != b[j])
            return a[i] < b[j] ? -1 : 1;
        i++, j++;
    }
    return i < an ? 1 : j < bn ? -1 : 0;
}

/* The last collator made, kept for the next comparison with the same
 * locale and options (a sort compares many times). */
BB_HOST static UCollator *kept_coll;
BB_HOST static char kept_locale[64];
BB_HOST static uint32_t kept_options;

static UCollator *collator_for(const char *locale, uint32_t options)
{
    if (kept_coll && kept_options == options && !strcmp(kept_locale, locale))
        return kept_coll;
    UErrorCode st = U_ZERO_ERROR;
    UCollator *c = ucol_open(locale, &st);
    if (U_FAILURE(st))
        return NULL;
    bool case_i = options & (1u << 3), dia_i = options & (1u << 4);
    /* As CoreFoundation sets up its collators: case-insensitive is the
     * secondary strength, diacritic-insensitive the primary (with case a
     * level of its own while it still counts). */
    ucol_setStrength(c, dia_i ? UCOL_PRIMARY : case_i ? UCOL_SECONDARY : UCOL_TERTIARY);
    st = U_ZERO_ERROR;
    if (dia_i && !case_i)
        ucol_setAttribute(c, UCOL_CASE_LEVEL, UCOL_ON, &st);
    if (options & (1u << 17))
        ucol_setAttribute(c, UCOL_NUMERIC_COLLATION, UCOL_ON, &st);
    if (options & (1u << 1))
        ucol_setAttribute(c, UCOL_NORMALIZATION_MODE, UCOL_ON, &st);
    if (kept_coll)
        ucol_close(kept_coll);
    kept_coll = c;
    kept_options = options;
    snprintf(kept_locale, sizeof kept_locale, "%s", locale);
    return c;
}

bool hu_compare_text(const uint16_t *a, size_t an, const uint16_t *b, size_t bn, uint32_t options,
                     const char *locale, bool use_locale, int *order)
{
    if (use_locale) {
        UCollator *c = collator_for(locale ? locale : user_locale(), options);
        if (!c)
            return false;
        UCollationResult r = ucol_strcoll(c, a, (int32_t)an, b, (int32_t)bn);
        *order = r == UCOL_LESS ? -1 : r == UCOL_GREATER ? 1 : 0;
        return true;
    }
    bool case_i = options & (1u << 3), dia_i = options & (1u << 4), width_i = options & (1u << 2);
    bool numeric = options & (1u << 17);
    if (!case_i && !dia_i && !width_i && !(options & (1u << 1))) {
        *order = compare_literal(a, an, b, bn, numeric);
        return true;
    }
    ubuf fa = folded(a, an, case_i, dia_i, width_i), fb = folded(b, bn, case_i, dia_i, width_i);
    *order = compare_literal(fa.u, fa.n, fb.u, fb.n, numeric);
    bb_free(fa.u);
    bb_free(fb.u);
    return true;
}

static size_t put_cp(uint32_t *out, size_t max, size_t at, uint32_t v)
{
    if (at < max)
        out[at] = v;
    return at + 1;
}

/* The key CoreFoundation's side makes (above), unit for unit. */
size_t hu_collation_key(const uint16_t *t, size_t n, uint32_t options, uint32_t *out, size_t max)
{
    bool case_i = options & (1u << 3), dia_i = options & (1u << 4), width_i = options & (1u << 2);
    bool digits = options & (1u << 17);
    size_t at = 0;
    /* Primary: the letters alone, in one case, marks and width folded. */
    ubuf p = folded(t, n, true, true, true);
    for (size_t i = 0; i < p.n; i++) {
        UChar c = p.u[i];
        if (digits && is_digit(c)) {
            size_t j = i;
            while (j < p.n && is_digit(p.u[j]))
                j++;
            size_t k = i;
            while (k < j - 1 && p.u[k] == '0')
                k++;
            at = put_cp(out, max, at, 0x30000);
            at = put_cp(out, max, at, (uint32_t)(j - k));
            for (; k < j; k++)
                at = put_cp(out, max, at, (uint32_t)p.u[k] + 1);
            i = j - 1;
            continue;
        }
        at = put_cp(out, max, at, (uint32_t)c + 1);
    }
    bb_free(p.u);
    at = put_cp(out, max, at, 0);
    /* Secondary: the marks, as the text decomposes (case folded). */
    if (!dia_i) {
        ubuf s = folded(t, n, true, false, width_i);
        for (size_t i = 0; i < s.n; i++)
            at = put_cp(out, max, at, (uint32_t)s.u[i] + 1);
        bb_free(s.u);
        at = put_cp(out, max, at, 0);
    }
    /* Tertiary: case, lower before upper. */
    if (!case_i) {
        ubuf s = folded(t, n, false, false, width_i);
        for (size_t i = 0; i < s.n; i++) {
            int8_t gc = u_charType(s.u[i]);
            at = put_cp(out, max, at, gc == U_UPPERCASE_LETTER || gc == U_TITLECASE_LETTER ? 2 : 1);
        }
        bb_free(s.u);
        at = put_cp(out, max, at, 0);
    }
    return at;
}

/* ---- Breaks ---- */

/* The boundaries before n that ICU's iterator of a kind finds; their
 * count (up to max stored).  No locale is the root's rules. */
static size_t icu_breaks(UBreakIteratorType kind, const uint16_t *t, size_t n, const char *locale, uint32_t *offs,
                         size_t max)
{
    UErrorCode st = U_ZERO_ERROR;
    UBreakIterator *bi = ubrk_open(kind, locale ? locale : "", t, (int32_t)n, &st);
    if (U_FAILURE(st))
        return 0;
    size_t k = 0;
    for (int32_t b = ubrk_first(bi); b != UBRK_DONE && (size_t)b < n; b = ubrk_next(bi)) {
        if (k < max)
            offs[k] = (uint32_t)b;
        k++;
    }
    ubrk_close(bi);
    return k;
}

size_t hu_text_breaks(const uint16_t *t, size_t n, int unit, const char *locale, uint32_t *offs, size_t max)
{
    size_t k = 0;
    if (unit == 0) {
        for (size_t i = 0; i < n;) {
            if (k < max)
                offs[k] = (uint32_t)i;
            k++;
            i += U16_IS_LEAD(t[i]) && i + 1 < n ? 2 : 1;
        }
    } else if (n) {
        k = icu_breaks(unit == 1 ? UBRK_CHARACTER : unit == 2 ? UBRK_WORD : UBRK_LINE, t, n, locale, offs, max);
    }
    if (k < max)
        offs[k] = (uint32_t)n;
    k++;
    return k;
}

/* ICU's word breaker, which has a dictionary for Japanese and Chinese:
 * the pieces between its boundaries, spaces and punctuation too. */
size_t hu_tokens(const uint16_t *t, size_t n, const char *locale, uint32_t *start, uint32_t *len, size_t max)
{
    if (!n)
        return 0;
    size_t k = icu_breaks(UBRK_WORD, t, n, locale, start, max);
    if (k > max)
        k = max;
    for (size_t i = 0; i < k; i++)
        len[i] = (i + 1 < k ? start[i + 1] : (uint32_t)n) - start[i];
    return k;
}

#else /* no host service */

bool hu_available(void) { return false; }
bool hu_canonical_locale(const char *in, char *out, size_t cap) { return false; }
bool hu_current_locale(char *out, size_t cap) { return false; }
bool hu_locale_display_name(const char *l, const char *d, uint16_t *o, size_t c, size_t *n) { return false; }
bool hu_language_name(const char *l, uint16_t *o, size_t c, size_t *n) { return false; }
size_t hu_available_locales(char (*out)[32], size_t max) { return 0; }
bool hu_compare_text(const uint16_t *a, size_t an, const uint16_t *b, size_t bn, uint32_t o, const char *l, bool u,
                     int *order)
{
    return false;
}
size_t hu_collation_key(const uint16_t *t, size_t n, uint32_t o, uint32_t *out, size_t max) { return 0; }
size_t hu_text_breaks(const uint16_t *t, size_t n, int unit, const char *l, uint32_t *offs, size_t max) { return 0; }
size_t hu_tokens(const uint16_t *t, size_t n, const char *l, uint32_t *s, uint32_t *len, size_t max) { return 0; }

#endif
