/*
 * AppleScript, our own runtime (M14): shared declarations between the
 * loader and interpreter (applescript.c), the scripting additions and
 * Apple Events a script sends (as_osax.c) and the Open Scripting
 * Architecture's components and the applet shell (osa.c).
 *
 * Nothing here runs on the host's AppleScript: compiled scripts are read
 * and run by our own code, and what they do goes no further than the
 * guest (its Toolbox, its file system, other Blue Box runs).
 */
#ifndef AS_INTERNAL_H
#define AS_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "applescript.h"

/* Values.  Every value is a heap object, collected by a mark and sweep
 * between bytecode instructions (never during one), so native code may
 * hold values in C variables while it works. */
typedef enum {
    V_UNDEF,   /* no value (a statement's result with none) */
    V_NULL,    /* the loader's nil */
    V_MISSING, /* missing value */
    V_BOOL,
    V_INT,
    V_REAL,
    V_TEXT,    /* MacRoman */
    V_LIST,
    V_RECORD,  /* keys: V_CONST (a property's code) or V_IDENT (a user label) */
    V_CONST,   /* a class, property or type (code < 2^32) or an enumerator (type << 32 | value) */
    V_IDENT,   /* a user identifier (a variable's or handler's name) */
    V_VECTOR,  /* the loader's value and pointer blocks (btype: the block type, -1 for a pointer block) */
    V_EVENT,   /* a command's event identifier */
    V_BYTES,   /* untyped data (handler bytecode) */
    V_DESC,    /* a descriptor kept as it is: type and data (an alias, a date's raw form ...) */
    V_APP,     /* an application: its name and signature */
    V_SCRIPT,  /* a script object: properties, handlers, globals */
    V_HANDLER,
    V_REF,     /* an object specifier */
    V_DATE,    /* seconds since 1904 */
} as_kind;

/* Object specifier forms.  The MakeObjectAlias instructions (0x2C-0x37)
 * make: a property (2C), every (2D), some (2E), an index or a name by the
 * key's kind (2F), a key form (30: ID, name or index), a filter (31: whose),
 * a range (32), before and after (33, 34: an element relative to one, or
 * a location when the class is 'insl'), beginning (35), end (36), middle
 * (37).  A filter's test is made of comparisons and logical terms (the
 * MakeComp instructions 38-44) on the examined object. */
enum {
    REF_PROPERTY, REF_EVERY, REF_SOME, REF_INDEX, REF_KEY, REF_NAME, REF_RANGE, REF_RELATIVE, REF_FILTER,
    REF_BEGINNING, REF_END, REF_MIDDLE,
    REF_COMPARE = 20, /* i: the instruction (38-40, 44); a, b: the sides */
    REF_LOGICAL,      /* i: 41 and, 42 or, 43 not; a, b: the terms */
};

typedef struct as_obj as_obj;
struct as_obj {
    uint8_t kind;
    uint8_t mark;
    int16_t btype;     /* V_VECTOR: the block type; V_REF: the form */
    as_obj *gc_next;
    int32_t i;         /* V_BOOL, V_INT */
    double r;          /* V_REAL, V_DATE */
    uint64_t code;     /* V_CONST; V_DESC and V_APP: the type or signature */
    uint32_t n, cap;   /* V_TEXT, V_IDENT, V_BYTES, V_DESC: bytes; V_LIST, V_VECTOR, V_RECORD: items */
    uint8_t *bytes;
    as_obj **items;    /* V_LIST, V_VECTOR, V_RECORD (values) */
    as_obj **keys;     /* V_RECORD */
    as_obj *a, *b, *c, *d; /* V_REF: container, class, key, key 2; V_SCRIPT, V_HANDLER: see below */
    uint32_t ev[6];    /* V_EVENT: class, ID, result type, flags, direct type, its flags */
    as_obj *e;         /* V_SCRIPT: the script it was made in (or, for one made
                        * in a handler, an AS_CLOSURE of the handler's locals) */
    as_obj *nm;        /* V_SCRIPT: its name (V_IDENT), or NULL */
};

/* A script object (V_SCRIPT): a = its property names (a V_VECTOR of
 * V_IDENT, V_EVENT for event handlers, V_CONST for a property such as
 * its parent), b = their values (V_LIST), c = globals (a V_RECORD), d =
 * the compiled script it was loaded from (V_BYTES; `load script`), e =
 * the script it was made in (a `script` block's or a handler's: its
 * parent unless it names one), i = 1 for a script of its own (a loaded
 * one: its parent is AppleScript), nm = its name.  btype AS_CLOSURE: a
 * handler's locals as a script object made in it has them (its e). */
#define AS_CLOSURE 1
/* A handler (V_HANDLER): a = name (V_IDENT or V_EVENT), b = parameters
 * (V_LIST of V_IDENT; NULL for an event handler without a direct
 * parameter), c = literals (V_VECTOR), d = bytecode (V_BYTES); n = the
 * number of local variables, items = their names (V_IDENT); i: 1 when the
 * parameters are positional, 2 for a direct parameter (an event handler's,
 * or `on h of x`); e = labelled parameters (a V_RECORD: each key, a
 * preposition, an event's parameter or a `given` label, to the name it
 * takes), or NULL. */

/* The examined object a filter's test is built on: the compiler's literal
 * for it (a value block of type 19, empty). */
bool as_is_examined(const as_obj *v);

as_obj *as_new(as_kind k);
as_obj *as_undef(void);
as_obj *as_null(void);
as_obj *as_missing(void);
as_obj *as_bool(bool b);
as_obj *as_int(int32_t v);
as_obj *as_real(double v);
as_obj *as_number(double v); /* an integer when it is one and fits */
as_obj *as_text(const void *s, size_t n);
as_obj *as_cstr(const char *s);
as_obj *as_ident(const char *s);
as_obj *as_const(uint64_t code);
as_obj *as_list(uint32_t n);
as_obj *as_record(void);
as_obj *as_desc(uint32_t type, const void *data, size_t n);
void as_list_push(as_obj *l, as_obj *v);
void as_list_insert(as_obj *l, uint32_t at, as_obj *v);
as_obj *as_record_get(as_obj *r, as_obj *key);
as_obj *as_record_get_code(as_obj *r, uint32_t code);
void as_record_set(as_obj *r, as_obj *key, as_obj *v);
as_obj *as_clone(as_obj *v);
void as_text_append(as_obj *t, const void *s, size_t n);

/* Errors: a script error (number, message, the offending object).  Natives
 * raise one and return NULL; the interpreter then unwinds to the nearest
 * try. */
as_obj *as_raise(int32_t num, as_obj *offending, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
bool as_error_pending(void);

/* Coercions and the language's operations (applescript.c). */
as_obj *as_deref(as_obj *v);                 /* an object specifier's value; NULL with an error raised */
as_obj *as_coerce(as_obj *v, uint32_t type); /* NULL with an error raised */
bool as_to_number(as_obj *v, double *out, bool *is_int);
bool as_truth(as_obj *v, bool *out);
as_obj *as_to_text(as_obj *v);               /* NULL with an error raised */
bool as_equal(as_obj *a, as_obj *b);
/* The value as AppleScript source shows it (OSADisplay, error messages). */
void as_show(as_obj *v, char *out, size_t cap);
const char *as_code_name(uint32_t code);     /* "button returned" ... or NULL */
/* The text item delimiters (the AppleScript object's property). */
as_obj *as_delimiters(void);
/* Random numbers (from the guest's clock, so headless runs repeat). */
uint32_t as_random(void);

/* Commands a script sends (as_osax.c): an event with its direct parameter
 * (NULL: none), its other parameters (a V_RECORD keyed by V_CONST) and its
 * target (the tell target).  Returns the result, or NULL with an error
 * raised (errAEEventNotHandled when it isn't one of ours). */
as_obj *as_command(as_obj *event, as_obj *direct, as_obj *params, as_obj *target);
/* A property of an application or an object in it (an object specifier
 * rooted at an application), got or set through an Apple Event to it. */
as_obj *as_app_get(as_obj *ref);
as_obj *as_app_set(as_obj *ref, as_obj *value);
bool as_app_rooted(as_obj *v);
/* A file's path (an alias or FSSpec value): "Disk:Folder:File", from the
 * guest's Alias Manager, else as the alias recorded it; NULL if neither. */
as_obj *as_file_path(as_obj *file);
/* A descriptor in guest memory as a value (lists and records too), and
 * a value as one (into a new descriptor at out; false if it can't be). */
as_obj *as_from_desc(uint32_t desc);
bool as_to_desc(as_obj *v, uint32_t out);
/* A dialog shown by the host (display dialog, the applet's startup
 * screen and errors); answered at once without one (as_osax.c). */
#include "machine.h"
int as_ask(machine_script_dialog *d);
bool as_dialogs_native(void);
/* The applet's own events while a script runs (quit). */
extern bool as_quit_requested;

/* Calls into a script (applescript.c): a handler of the script for the
 * event (class, ID), with an optional direct parameter; NULL when the
 * script has no such handler (*found false) or with an error raised. */
as_obj *as_call_event(as_obj *script, uint32_t cls, uint32_t id, as_obj *direct, bool *found);
as_obj *as_call_named(as_obj *script, const char *name, as_obj *args, bool *found);

/* The loader (applescript.c). */
as_obj *as_fasload(const uint8_t *data, size_t len, char *err, size_t errlen);
/* A compiled script's data as a script object of its own (`load script`),
 * keeping the data for writing it again; NULL with an error raised. */
as_obj *as_script_from_data(const uint8_t *data, size_t len);
/* A script object, or a value, as compiled script data (`store script`):
 * bb_malloc'd, NULL with an error raised. */
uint8_t *as_script_to_data(as_obj *v, size_t *len);
/* A script object's parent: a script object, AppleScript (V_CONST
 * 'ascr') or an application. */
as_obj *as_script_parent(as_obj *s);
/* A file named in a script (file "Disk:Folder:Name", alias "...") as a
 * file specification or an alias (as_osax.c); NULL with an error raised. */
as_obj *as_file_value(uint32_t cls, as_obj *path);
/* A file's compiled script: its 'scpt' 128, else its data fork
 * (as_osax.c); NULL with an error raised. */
as_obj *as_load_script_file(as_obj *file);
/* The writer (as_fasdump.c): a script written from the data it was loaded
 * from, with its properties' and globals' values as they are now (the
 * same bytes when none changed); a value of its own (no data) written as
 * the root.  NULL with err set when it can't be. */
uint8_t *as_fasdump(as_obj *v, const uint8_t *orig, size_t orig_len, size_t *out_len, char *err, size_t errlen);

/* The garbage collector's roots beyond the interpreter's own: the OSA
 * component's script IDs (osa.c). */
void as_pin(as_obj *v);
void as_unpin(as_obj *v);
void as_collect(void);

/* The last error, for OSAScriptError. */
typedef struct {
    int32_t number;
    char message[512];
    as_obj *offending;
    as_obj *partial;
} as_error_info;
extern as_error_info as_last_error;
void as_clear_error(void);

#endif
