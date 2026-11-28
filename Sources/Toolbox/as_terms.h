/*
 * AppleScript's terminology (M14, as_terms.c): dictionaries of names for
 * Apple Event codes, read from the 'aete' format, for the compiler and
 * the decompiler.
 */
#ifndef AS_TERMS_H
#define AS_TERMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { TK_EVENT, TK_PARAM, TK_CLASS, TK_PLURAL, TK_PROP, TK_ENUM };
#define TKM(k) (1 << (k))

typedef struct {
    uint8_t kind;
    char name[64];  /* lower case, MacRoman (for matching) */
    char shown[64]; /* as the dictionary writes it (for source) */
    uint32_t code;  /* a class, property or enumerator; an event's class; a parameter's key */
    uint32_t code2; /* an event's ID; an enumerator's enumeration; a property's or parameter's type */
    uint32_t code3, code4; /* a parameter's event (class, ID); a property's class */
    uint32_t ev[4]; /* an event: reply type, reply flags, direct flags, direct type (flags sign-extended) */
    int32_t event;  /* a parameter: its event's index */
} as_term;

typedef struct as_terms as_terms;
struct as_terms {
    as_term *t;
    uint32_t n, cap;
    const as_terms *next; /* the dictionary looked in after this one */
};

as_terms *as_terms_new(void);
bool as_terms_add_aete(as_terms *t, const uint8_t *data, size_t n);
void as_terms_free(as_terms *t);
/* AppleScript's own terms, the Standard Additions and the standard suites. */
const as_terms *as_terms_builtin(void);

const as_term *as_terms_by_code(const as_terms *t, int kinds, uint32_t code, uint32_t code2);
const as_term *as_terms_param(const as_terms *t, uint32_t cls, uint32_t id, uint32_t key);
const as_term *as_terms_by_name(const as_terms *t, int kinds, const char *text, size_t *len, const as_term *event);

#endif
