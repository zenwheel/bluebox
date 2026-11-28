/* The Flash player's state, shared by its timelines (qt_flash.c), its
 * drawing (qt_flash_draw.c) and its ActionScript (qt_flash_as.c). */
#ifndef QT_FLASH_INTERNAL_H
#define QT_FLASH_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "qt_flash.h"

/* x' = a x + c y + tx, y' = b x + d y + ty (twips) */
typedef struct {
    double a, b, c, d, tx, ty;
} fl_matrix;

/* A colour transform: each channel times its multiplier, plus its add (0-255). */
typedef struct {
    float mul[4], add[4];
} fl_cxform;

typedef struct {
    uint8_t ratio;
    uint8_t rgba[4];
} fl_stop;

/* A fill style; a morph's has its end values too. */
typedef struct {
    uint8_t type;           /* 0 solid, 0x10 linear, 0x12 radial, 0x13 focal, 0x40-0x43 bitmaps */
    uint8_t rgba[4], rgba2[4];
    fl_matrix m, m2;
    uint8_t nstops;
    fl_stop stops[16], stops2[16];
    uint16_t bitmap;
} fl_fill;

typedef struct {
    uint16_t width, width2; /* twips */
    uint8_t rgba[4], rgba2[4];
} fl_line;

/* An edge: a line or a quadratic curve, with the fills either side and
 * its line, in the style set it was drawn with (1-based; 0 none). */
typedef struct {
    float x0, y0, cx, cy, x1, y1;
    bool curve;
    uint16_t fill0, fill1, line;
    uint16_t set;
} fl_edge;

typedef struct {
    fl_fill *fills;
    int nfills;
    fl_line *lines;
    int nlines;
} fl_styles;

/* A shape (glyphs too: one style set, fill 1 the text's colour), or a
 * morph: its edges at the start and the end. */
typedef struct {
    float bounds[4], bounds2[4];    /* xmin, xmax, ymin, ymax */
    fl_styles *sets;
    int nsets;
    fl_edge *edges, *edges2;
    int nedges;
    bool morph;
} fl_shape;

typedef struct {
    int w, h;
    uint8_t *rgba;          /* straight alpha */
} fl_bitmap;

typedef struct {
    int nglyphs;
    fl_shape *glyphs;
    uint16_t *codes;
    int16_t *advance;       /* in the glyphs' units (1024 an em), or NULL */
    int16_t ascent, descent, leading;
    char name[64];
    uint8_t flags;
} fl_font;

typedef struct {
    uint16_t font, index, height;
    float x, y;
    uint8_t rgba[4];
} fl_glyph;

typedef struct {
    float bounds[4];
    fl_matrix m;
    fl_glyph *glyphs;
    int nglyphs;
} fl_text;

enum {
    ET_HAS_TEXT = 0x8000, ET_WORD_WRAP = 0x4000, ET_MULTILINE = 0x2000, ET_PASSWORD = 0x1000,
    ET_READ_ONLY = 0x0800, ET_HAS_COLOR = 0x0400, ET_HAS_MAX = 0x0200, ET_HAS_FONT = 0x0100,
    ET_AUTO_SIZE = 0x0040, ET_HAS_LAYOUT = 0x0020, ET_NO_SELECT = 0x0010, ET_BORDER = 0x0008,
    ET_HTML = 0x0002, ET_OUTLINES = 0x0001,
};

typedef struct {
    float bounds[4];
    uint16_t flags, font, height, maxlen;
    uint8_t rgba[4];
    uint8_t align;
    uint16_t lmargin, rmargin, indent;
    int16_t leading;
    char *var;
    char *text;
} fl_edit;

/* A button's character in its states (1 up, 2 over, 4 down, 8 hit). */
typedef struct {
    uint8_t states;
    uint16_t id;
    int32_t depth;
    fl_matrix m;
    fl_cxform cx;
} fl_brec;

/* Its actions: the transitions they're for (DefineButton2's condition
 * bits: 0x01 idle to over up ... 0x80 idle to over down, 0x100 over down
 * to idle, the key's code above them) and the code's place in the file. */
enum {
    BC_IDLE_TO_OVER_UP = 0x01, BC_OVER_UP_TO_IDLE = 0x02, BC_OVER_UP_TO_OVER_DOWN = 0x04,
    BC_OVER_DOWN_TO_OVER_UP = 0x08, BC_OVER_DOWN_TO_OUT_DOWN = 0x10, BC_OUT_DOWN_TO_OVER_DOWN = 0x20,
    BC_OUT_DOWN_TO_IDLE = 0x40, BC_IDLE_TO_OVER_DOWN = 0x80, BC_OVER_DOWN_TO_IDLE = 0x100,
};
typedef struct {
    uint32_t cond;
    uint32_t off, len;
} fl_bact;

typedef struct {
    fl_brec *recs;
    int nrecs;
    fl_bact *acts;
    int nacts;
    bool menu;
    fl_cxform cx;           /* DefineButtonCxform's, for a first button */
} fl_button;

typedef struct {
    char name[48];
    int frame;
} fl_label;

/* A timeline: where each frame's tags start (the main one's or a
 * sprite's), and its labels. */
typedef struct {
    int nframes;
    uint32_t *frame_off;
    fl_label *labels;
    int nlabels;
    uint32_t end;
} fl_timeline;

enum { CH_NONE, CH_SHAPE, CH_MORPH, CH_BITMAP, CH_FONT, CH_TEXT, CH_EDIT, CH_BUTTON, CH_SPRITE, CH_SOUND };

typedef struct {
    uint8_t kind;
    int32_t index;
} fl_char;

/* onClipEvent: the events (Flash 5's bits) and the code. */
enum {
    CE_LOAD = 0x01, CE_ENTER_FRAME = 0x02, CE_UNLOAD = 0x04, CE_MOUSE_MOVE = 0x08, CE_MOUSE_DOWN = 0x10,
    CE_MOUSE_UP = 0x20, CE_KEY_DOWN = 0x40, CE_KEY_UP = 0x80, CE_DATA = 0x100,
};
typedef struct {
    uint32_t events;
    uint32_t off, len;
} fl_clipact;

/* What a timeline shows at a depth (timeline depths below 0, those a
 * script made from 0 up). */
typedef struct {
    int32_t depth;
    uint16_t id;
    uint16_t ratio;
    int32_t clip_depth;     /* a mask for depths up to this, 0 none */
    fl_matrix m;
    fl_cxform cx;
    char name[48];
    int32_t clip;           /* a sprite's instance, -1 */
    uint8_t bstate;         /* a button's: 0 up, 1 over, 2 down */
    bool scripted;          /* moved by a script: the timeline no longer moves it */
    bool visible;
    int first, nacts;       /* its clip events, in f->cacts */
    char *text;             /* an edit text's */
} fl_place;

/* A movie clip: the main timeline (0) and each sprite placed. */
typedef struct {
    bool used;
    uint32_t gen;
    int32_t parent;
    uint16_t id;            /* the sprite's character, 0 the main timeline */
    int tl;                 /* its timeline in f->tls */
    fl_place *dl;
    int ndl, capdl;
    int frame;
    bool playing;
    int32_t vars;           /* its ActionScript object */
    char name[48];
} fl_clip;

/* ---- ActionScript ---- */

enum { AV_UNDEF, AV_NULL, AV_BOOL, AV_NUM, AV_STR, AV_OBJ, AV_CLIP };
typedef struct {
    uint8_t t;
    double n;               /* a number or Boolean; a clip's generation */
    int32_t r;              /* a string's, object's or clip's index */
} as_val;

typedef struct {
    bool used, mark;
    uint32_t len;
    char *s;
} as_str;

typedef struct {
    int32_t name;           /* a string */
    as_val v;
    uint8_t flags;          /* 1 don't enumerate, 2 don't delete, 4 read only */
} as_prop;

enum { OB_PLAIN, OB_ARRAY, OB_FUNC, OB_NATIVE, OB_SCOPE, OB_BOXED, OB_DATE, OB_COLOR, OB_SOUND };
typedef struct {
    bool used, mark;
    uint8_t kind;
    int32_t proto;          /* __proto__, -1 none */
    as_prop *props;
    int nprops, cap;
    as_val *el;             /* an array's elements */
    int nel, capel;
    /* a function: its code, parameters, the constant pool and scope it was made in */
    uint32_t off, len;
    int32_t *params;
    int nparams;
    int32_t pool;           /* an array of the constant pool's strings, -1 */
    int32_t scope;          /* the activation it was made in, -1 */
    int32_t clip;           /* the timeline it was made on, and its generation */
    uint32_t clip_gen;
    int native;
    as_val prim;            /* a boxed value, a Date's time, a Color's clip */
} as_obj;

/* An action list to run, after the frame's placements. */
typedef struct {
    int32_t clip;
    uint32_t gen;
    uint32_t off, len;
} fl_queued;

struct qt_flash {
    uint8_t *swf;
    uint32_t len;
    int version;
    float stage[4];         /* xmin, xmax, ymin, ymax */
    double rate;
    uint8_t bg[4];
    uint32_t jpeg_tables, jpeg_tables_len;
    fl_char *dict;
    int ndict;
    fl_shape *shapes;
    int nshapes;
    fl_bitmap *bitmaps;
    int nbitmaps;
    fl_font *fonts;
    int nfonts;
    fl_text *texts;
    int ntexts;
    fl_edit *edits;
    int nedits;
    fl_button *buttons;
    int nbuttons;
    fl_timeline *tls;       /* 0 the main timeline, then each sprite's */
    int ntls;
    fl_clipact *cacts;
    int ncacts;
    fl_label *exports;      /* ExportAssets' names, the frame the character's ID */
    int nexports;
    fl_clip *clips;
    int nclips;
    uint32_t next_gen;
    bool changed;
    bool seeking;           /* placements only: going back rebuilds without actions */
    /* the queue of actions, and what they asked of the movie */
    fl_queued *queue;
    int nqueue, capqueue;
    qt_flash_request *reqs;
    int nreqs;
    /* the mouse */
    double mx, my;
    bool down;
    int32_t over_clip, over_depth, press_clip, press_depth;
    int32_t drag;           /* the clip dragged, -1 none */
    uint32_t drag_gen;
    bool drag_lock, drag_constrain;
    double drag_dx, drag_dy, drag_rect[4];
    int last_key;
    /* ActionScript */
    as_str *strs;
    int nstrs;
    as_obj *objs;
    int nobjs;
    as_val *stack;
    int sp;
    int32_t global, proto_object, proto_array, proto_function, proto_string, proto_number, proto_boolean,
        proto_date, proto_color, proto_sound, proto_clip;
    int allocs;
    uint32_t rand;
    uint32_t start_ticks;
    char *trace;
    uint32_t trace_len;
    int depth;
};

/* qt_flash.c */
fl_place *fl_place_at(qt_flash *f, int32_t clip, int32_t depth);
fl_place *fl_place_of_clip(qt_flash *f, int32_t clip);
int32_t fl_child_named(qt_flash *f, int32_t clip, const char *name);
void fl_clip_goto(qt_flash *f, int32_t clip, int frame, bool play);
int32_t fl_duplicate(qt_flash *f, int32_t clip, const char *name, int32_t depth);
void fl_remove_clip(qt_flash *f, int32_t clip);
int32_t fl_attach(qt_flash *f, int32_t clip, const char *link, const char *name, int32_t depth);
fl_matrix fl_mul(fl_matrix a, fl_matrix b);
fl_matrix fl_invert(fl_matrix m);
fl_matrix fl_clip_world(qt_flash *f, int32_t clip);
bool fl_clip_bounds(qt_flash *f, int32_t clip, fl_matrix m, float out[4]);
void fl_request(qt_flash *f, int kind, int frame, const char *url, const char *target);
void fl_queue(qt_flash *f, int32_t clip, uint32_t off, uint32_t len);
void fl_run_queue(qt_flash *f);
void fl_clip_event(qt_flash *f, int32_t clip, uint32_t event);
bool fl_hit_clip(qt_flash *f, int32_t clip, double x, double y, bool shape);
int fl_frame_of_label(qt_flash *f, int tl, const char *label);

/* qt_flash_draw.c */
typedef struct {
    uint8_t *rgba;
    int w, h;
    uint8_t *mask;          /* coverage limiting the drawing, NULL none */
} fl_canvas;
void fl_draw_shape(qt_flash *f, fl_canvas *cv, const fl_shape *s, fl_matrix m, const fl_cxform *cx, double ratio,
                   const uint8_t *glyph_rgba);
bool fl_shape_hit(const fl_shape *s, double x, double y);
void fl_draw_device_text(fl_canvas *cv, const char *text, const char *font, double height, const uint8_t rgba[4],
                         fl_matrix m, const float box[4], int align);

/* qt_flash_as.c */
void fla_init(qt_flash *f);
void fla_free(qt_flash *f);
void fla_run(qt_flash *f, int32_t clip, uint32_t off, uint32_t len);
int32_t fla_new_object(qt_flash *f, int32_t proto);
as_val fla_get_path_var(qt_flash *f, int32_t clip, const char *name);
void fla_set_path_var(qt_flash *f, int32_t clip, const char *name, as_val v);
as_val fla_string(qt_flash *f, const char *s);
char *fla_to_cstr(qt_flash *f, as_val v);   /* bb_malloc'd */
as_val fla_obj_get(qt_flash *f, int32_t obj, const char *name);
void fla_obj_set(qt_flash *f, int32_t obj, const char *name, as_val v);
int32_t fla_clip_of_path(qt_flash *f, int32_t from, const char *path);
void fla_collect(qt_flash *f);

#endif
