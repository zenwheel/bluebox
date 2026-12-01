/*
 * AppleScript's compiler (M14): source to a script object (as_parse.c,
 * as_codegen.c) and a script object to source (as_source.c).
 */
#ifndef AS_PARSE_H
#define AS_PARSE_H

#include "as_internal.h"
#include "as_terms.h"

typedef struct {
    int32_t number;     /* AppleScript's error: -2741 expected ..., -2740 can't go here ... */
    char message[256];
    uint32_t start, end; /* the source range */
} as_parse_error;

/* MacRoman source compiled into a script of its own (V_SCRIPT); NULL with
 * the error. */
as_obj *as_compile(const uint8_t *src, size_t n, as_parse_error *err);
/* The same, the bytecode as AppleScript 1.0 wrote it (as10): its scripts'
 * round trip. */
as_obj *as_compile_as(const uint8_t *src, size_t n, as_parse_error *err, bool as10);
/* A script (or a value) as source (bb_host_malloc'd, CR line ends); NULL
 * with why (or, partial, what could be written, with why set). */
char *as_source_of(as_obj *v, size_t *len, char *why, size_t whylen, bool partial);

/* An application named in a script (application "X"): its file found on
 * the guest's disks, as AppleScript keeps it; just its name when there's
 * none.  NULL name: the current application. */
as_obj *as_application_named(as_obj *name);
/* The terminology inside a tell block to an application: its 'aete' over
 * the built-in terms (cached). */
const as_terms *as_terms_for_app(as_obj *app);

/* A recorded event as a statement (bb_host_malloc'd source). */
char *as_source_of_command(uint32_t cls, uint32_t id, as_obj *direct, as_obj *params, const as_terms *terms,
                           size_t *len);
/* Apple Event recording (as_record.c): a copy of an event a program sends
 * itself, to the recorders; a recording started and stopped (what was
 * recorded, as source). */
int32_t as_start_recording(void);
char *as_stop_recording(size_t *len);
bool as_recording(void);

#endif
