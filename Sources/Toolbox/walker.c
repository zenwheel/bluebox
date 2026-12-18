/*
 * The menu walker (--walk-menus): a headless run that chooses every menu
 * item it can, to find what breaks beyond a program's first screen.
 *
 * Whenever the program waits for input and a few million instructions
 * have passed since the last step, the walker takes one: a dialog in
 * front is dismissed (Escape, Command-period, Return, Enter; the default
 * button first before anything has been chosen; then a click on each of
 * its buttons; at the program's start, a field it left empty first has a
 * name typed in), otherwise the next enabled item of the menu bar is
 * chosen, as the user would.  What a choice opened is put away as a
 * person would: a dialog's OK, Done, Close or Continue clicked, Return
 * and Enter only in one with no button to click; a window of the
 * program's own the choice brought in front that keeps the menus
 * disabled (an About box) clicked in, then Escape, its close box or
 * corner and Command-period, Return last.  Items and buttons that would end the run
 * or touch the host's disks (Quit, Restart, Shut Down, Erase, Format) are
 * passed over, as are submenus and the Apple menu's desk accessories.
 * Each step is printed, so a run that ends in a crash, an error or damaged heap (with
 * BLUEBOX_HEAPCHECK) says which item it came from.
 *
 * A program with no menu bar is nudged with keys and clicks, then has the
 * buttons of its window pressed (a program that is one window), or with
 * none, the pictures drawn in it clicked; one that draws on meanwhile (a
 * game) is walked too.  Else, half a minute from its start, its screen is
 * walked (see "The screen walk" below): what it tests the mouse against
 * and draws is clicked, screen by screen, and keys are given, ending
 * "screen walk finished" if any of it did something; if none did, the
 * walk ends "found no menu bar", or "no menu bar or window" for one with
 * nothing on the screen (a background program).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "carbon_hi.h"
#include "machine.h"
#include "qd_internal.h"
#include "tb_internal.h"

/* The walk is the run's own harness, not the program's state: all of it is
 * the host's, so a resumed program is walked by the run resuming it (and
 * its buffers are the host's memory, which a restore leaves alone). */
#if defined(__APPLE__)
#pragma clang section bss = "__DATA,__bbhostz,zerofill" data = "__DATA,__bbhost"
#else
#pragma clang section bss = "bbhostz" data = "bbhost"
#endif

/* Time between steps (the program's own work), and from the menu bar's
 * first appearance to the first choice (a program's opening, while it
 * keeps its menus disabled: Glider's title), in the machine's time, which
 * drawing moves on as well as instructions (Diamonds draws a screenful
 * between polls of the keyboard). */
enum { WAITS = 18, BUTTON_WAITS = 100 };
static const uint64_t SETTLE = 300000000, WARM_UP = 3000000000; /* ns */
/* The least time from the start before a program is found to have no
 * menu bar: one still starting behind a window of its own (MegaSeg's
 * launch after its notice, a map generated behind a progress bar) may
 * take longer than its nudging. */
static const uint64_t PATIENCE = 30000000000; /* ns */

static bool walking;
static int menu_i, item_n;  /* the next item to try */
/* The items chosen, by menu and text: one that comes round again because
 * items were put in above it (a Windows menu whose stationery choice
 * opens a window listed first: CS ChemDraw Net's) is passed over, or the
 * walk would choose it for ever. */
enum { NCHOSEN = 1024 };
static uint32_t chosen_items[NCHOSEN];
static int nchosen_items;
static int waits;           /* steps with every item left disabled */
static gaddr put_away_front; /* the window in front at the last of them */
static bool to_form;         /* a nag at the start (Register, Enter Code) seen: a code's form may follow */
static int put_away_anew;    /* times another came in front (see nudge) */
static gaddr front_at_choice; /* the window in front as the last item was chosen */
static bool chose_about;      /* and that item was an About */
static uint32_t left_open;  /* one that stayed (its signature): a modeless window, walked past */

/* The dialogs being dismissed and how far each has got, told apart by
 * their items, from one menu choice to the next: one a program puts up
 * again (a registration notice after a wrong code, an installer's
 * "Stopping now" after its Resume, a program that is all one dialog after
 * each of its buttons) goes on from where the last left off. */
enum { NDIALOGS = 16 };
static struct {
    uint32_t sig;
    int tries;        /* keys pressed */
    uint64_t clicked; /* buttons clicked, by item */
    int waited;       /* steps waiting for a dimmed button */
    int typed;        /* steps filling in its empty fields */
    unsigned seen;    /* the step it was last in front at */
    bool again;       /* it went and came back: the program asks again */
    bool quits;       /* a button passed over as Quit */
    int rearmed;      /* times its buttons were all clicked and it came back */
    bool cancelled;   /* its Cancel pressed as the last resort */
    int poked;        /* clicks in one with no buttons */
    uint32_t polls;   /* ev_queue_polls when it came up */
} open_dialogs[NDIALOGS];
static int nopen;
static uint64_t next_at, menus_at, started_at;
static unsigned steps;   /* the walk's steps taken, counted for open_dialogs' seen */
static unsigned dialogs_shown; /* dialogs come to the front, new or again */
/* A dialog window of the program's own with a field left empty (see
 * fill_in_window): the window, the dialogs shown when it was first
 * seen, and the names typed into it. */
static gaddr field_window;
static unsigned field_dialogs;
static int field_x, field_y; /* the field's middle on the screen */
static int window_typed;
static bool return_next; /* a name typed: Return at the next step, as the user would */
static unsigned chosen, dialogs, left;
static unsigned targets_clicked; /* by the screen walk (below) */
static char last[128];

/* With no menu bar, the buttons of the window in front pressed in turn
 * (a program that is one window: Disinfectant 1.6, an Installer, a
 * licence to agree to), told apart by their titles and places. */
enum { NWINDOWS = 8 };
static struct {
    uint32_t sig;
    uint64_t clicked;
} pressed_in[NWINDOWS];
static int npressed_in;
static unsigned pressed;  /* buttons pressed so */
static unsigned pictured; /* pictures clicked so */
static int picture_waits; /* steps since the last, for what it opens */
static int button_waits;  /* steps waiting for a dimmed one */
/* The screen of a program with no menu bar at the last step, from halfway
 * through its first nudging on, and whether it changed from one step to
 * the next since: to tell one that goes on drawing (a game, or one
 * answering its keys and clicks on a screen of its own) from one stuck on
 * a still screen. */
static uint8_t *screen_then;
static int screen_w, screen_h;
static bool screen_moved;
static gaddr front_then; /* the window in front at the last step */
/* The pictures drawn into windows (DrawPicture, CopyBits from a picture
 * drawn off screen), by port and local rectangle: a window with no
 * buttons whose buttons are pictures (AutoEye's "Manual" and "Automatic")
 * has them clicked in turn. */
enum { NSPOTS = 128 };
static struct {
    gaddr port;
    qrect r;
    bool clicked;
} spots[NSPOTS];
static int nspots;
/* Which spots have moved: sprites (see walker_note_drawn). */
static bool spot_moved[NSPOTS];

static void screen_walk_reset(void);

/* The instruction count and the machine's time at the walk's last turn,
 * for walker_slice. */
static uint64_t turn_icount, turn_ns;

bool walker_walking(void) { return walking; }

void machine_set_menu_walk(bool on)
{
    walking = on;
    menu_i = 0;
    item_n = 1;
    nchosen_items = 0;
    waits = nopen = window_typed = put_away_anew = 0;
    put_away_front = front_at_choice = 0;
    chose_about = false;
    steps = field_dialogs = dialogs_shown = 0;
    field_window = 0;
    return_next = false;
    next_at = menus_at = started_at = 0;
    turn_icount = g_cpu ? g_cpu->icount : 0; /* the walk's turns counted from now */
    turn_ns = machine_time_ns();
    chosen = dialogs = left = pressed = pictured = 0;
    to_form = false;
    left_open = 0;
    npressed_in = 0;
    nspots = picture_waits = 0;
    button_waits = 0;
    bb_free(screen_then);
    screen_then = NULL;
    screen_moved = false;
    front_then = 0;
    screen_walk_reset();
    snprintf(last, sizeof last, "the start");
}

static bool passed_over(const char *text)
{
    /* (Citgo's "ReBoot" restarts the Mac as Restart does.) */
    static const char *const words[] = { "quit", "exit", "restart", "reboot", "re-boot", "shut down", "shutdown",
                                         "log out", "erase", "format", "initialize" };
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (strcasestr(text, words[i]))
            return true;
    return false;
}

/* Whether text holds one of words, each a word of its own ("ok", not the
 * "ok" in "Book"), or with a '*' at its end the start of one ("regist*":
 * Register, Registration). */
static bool has_word(const char *text, const char *const *words, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(words[i]);
        bool prefix = len && words[i][len - 1] == '*';
        char w[32];
        snprintf(w, sizeof w, "%.*s", (int)(prefix ? len - 1 : len), words[i]);
        size_t wl = strlen(w);
        for (const char *p = text; (p = strcasestr(p, w)); p++) {
            bool starts = p == text || !isalnum((unsigned char)p[-1]);
            bool ends = prefix || !isalnum((unsigned char)p[wl]);
            if (starts && ends)
                return true;
        }
    }
    return false;
}
#define HAS_WORD(text, ...) has_word(text, (const char *const[]){ __VA_ARGS__ }, \
                                     sizeof (const char *const[]){ __VA_ARGS__ } / sizeof(const char *))

/* What a dialog at the start the walk can't get past asks for, from its
 * text: what a person would need to have (a serial number, the program's
 * floppy), or NULL. */
static const char *asks_for(const char *text)
{
    if (HAS_WORD(text, "password*", "authoriz*", "protected"))
        return "a password";
    if (HAS_WORD(text, "serial*", "unlock*", "personaliz*", "activation", "key code") ||
        (HAS_WORD(text, "regist*", "licen*") && HAS_WORD(text, "code*", "number*", "key")))
        return "a serial number";
    if (HAS_WORD(text, "insert*", "diskette*", "floppy", "master disk", "original disk", "key disk"))
        return "its disk";
    if (HAS_WORD(text, "where is", "can't find", "cannot find", "could not find", "couldn't find", "unable to find"))
        return "a file it can't find";
    return NULL;
}

/* Whether a dialog's text asks whether to delete or overwrite something
 * (RemoveOldEMPs' "Delete all old copies?", a question): its Yes is
 * passed over for its No, as Erase is. */
static bool destroys(const char *text)
{
    return strchr(text, '?') && HAS_WORD(text, "delete*", "erase*", "remove*", "trash*", "throw away", "overwrite*",
                                         "replace*", "discard*", "destroy*", "wipe*");
}

/* How well a button of a dialog at the program's start goes on with the
 * program, the walk's order among them: 0, a nag's "Not Yet", "Later",
 * "Continue", "Try It", an OK; 1, any other; 2, one that goes off to a
 * form or a page of its own (Register, Buy, Print), tried last.  A
 * dialog asking for a disk or a file, or asking whether to delete
 * something (prompt), goes on at Cancel, Eject or No. */
static int button_rank(const char *text, bool prompt)
{
    if (prompt && HAS_WORD(text, "cancel", "eject", "skip", "ignore", "no", "don't", "keep"))
        return 0;
    if (HAS_WORD(text, "not yet", "later", "continue", "try*", "demo*", "evaluat*", "skip", "remind*", "not now",
                 "unregistered", "no thanks", "ok", "okay", "yes", "start", "play", "begin", "agree", "accept",
                 "done", "close", "proceed", "go", "run", "use"))
        return 0;
    if (HAS_WORD(text, "regist*", "buy", "order*", "purchase", "pay*", "print*", "info*", "help", "read*", "more",
                 "web", "e-mail", "email", "mail", "fax", "visit", "about"))
        return 2;
    return 1;
}

/* Whether the walk has done anything yet (a menu item chosen, a button
 * pressed): a dialog before is the program's own start. */
static bool begun(void) { return chosen || pressed || pictured || targets_clicked; }

/* A button that would turn the program down at its start (a licence's
 * Decline), as Cancel would, or cut short what it is doing (KQKR
 * Generator's Abort). */
static bool declines(const char *text)
{
    return strcasestr(text, "cancel") || strcasestr(text, "decline") || strcasestr(text, "disagree") ||
           strcasestr(text, "abort");
}

/* Whether dialog d is a licence (a button of its own Disagrees or
 * Declines): its Escape and Command-period are that button, and its
 * Return may do nothing (Apple's licence, Disk Copy's), so the walk at
 * the start clicks its other buttons instead. */
static bool licence(gaddr d)
{
    char text[64];
    int x, y, b;
    for (int i = 1; i <= 64 && (b = dialog_button(d, i, text, sizeof text, &x, &y)) >= 0; i++)
        if (b && (strcasestr(text, "decline") || strcasestr(text, "disagree")))
            return true;
    return false;
}

/* Whether window w has a button of its own that quits (dimmed or not):
 * its Cancel then only cancels (HDBackup's, while it asks for a disk with
 * its Quit dimmed), and is pressed at the start as any other. */
static bool has_quit(gaddr w, bool dialog)
{
    char text[64];
    int x, y, b;
    for (int i = 1; i <= 64 && (b = dialog ? dialog_button(w, i, text, sizeof text, &x, &y)
                                           : window_button(w, i, text, sizeof text, &x, &y)) >= 0; i++)
        if (b && (strcasestr(text, "quit") || strcasestr(text, "exit")))
            return true;
    return false;
}

static void key(int ch, int code, unsigned modifiers)
{
    machine_post_key(ch, code, modifiers, 1, 0);
    machine_post_key(ch, code, modifiers, 0, 0);
}

/* A click on the screen, let go a while later as scripted input, which a
 * Toolbox loop tracking the press (LClick, TrackControl) sees too. */
static void click(int x, int y)
{
    machine_post_mouse(x, y, 1);
    machine_script_add(g_cpu->icount + 1000000, 1, x, y, 0); /* scripts go by instructions */
    /* The next step no sooner than a double click's time (and a tenth of a
     * second) after: a click on one place, then another the next step,
     * would be a double click to a program that times only the clicks
     * (Cuboids ignores its title's New Game so). */
    uint64_t gap = (uint64_t)rd32(LM_DoubleTime) * 1000000000 / 60 + 100000000;
    if (next_at < machine_time_ns() + gap)
        next_at = machine_time_ns() + gap;
}

/* The user's own answers to the program's registration (machine_walk_answer),
 * by label, and how their serials file names the program.  In the host's
 * section: a snapshot never holds them. */
enum { NANSWERS = 16 };
BB_HOST static struct {
    char label[48];
    char text[128];
} answers[NANSWERS];
BB_HOST static int nanswers;
BB_HOST static char program_key[300];

/* What the walk says, with any of the user's answers in it (a program
 * showing the serial typed, in a dialog's text) left out: never logged. */
static void redact(char *text)
{
    for (int i = 0; i < nanswers; i++) {
        size_t len = strlen(answers[i].text);
        if (len < 3) /* (an initial, not a secret) */
            continue;
        static const char mark[] = "(the user's)";
        for (char *from = text, *p; (p = strcasestr(from, answers[i].text)); from = p + sizeof mark - 1) {
            memmove(p + sizeof mark - 1, p + len, strlen(p + len) + 1);
            memcpy(p, mark, sizeof mark - 1);
            if (strlen(text) >= 1000) /* (room in say's line) */
                break;
        }
    }
}

/* Each step said; with BLUEBOX_WALK_SNAPS=dir, the screen a moment after
 * it saved there (dir/step-N.png), to see what each step did. */
static void say(const char *what)
{
    static unsigned said;
    char line[1100];
    snprintf(line, 1000, "%s", what); /* (room for redact's marks) */
    redact(line);
    printf("walk: %s\n", line);
    fflush(stdout);
    const char *dir = getenv("BLUEBOX_WALK_SNAPS");
    if (dir && *dir && g_cpu) {
        char path[1024];
        snprintf(path, sizeof path, "%s/step-%03u.png", dir, ++said);
        machine_script_add_snap(g_cpu->icount + 2500000, path);
    }
}

/* ---- The screen walk ----
 * A program with no menu bar that is neither a window of buttons nor a
 * game drawing on, and still stuck on its screen after its nudging (a
 * game's title of its own, with buttons it draws and tests the mouse
 * against itself: Bugs!'s, Ultris's), is walked by what is on its screen.
 * Its click targets are the rectangles and regions it tests the mouse
 * against (PtInRect, PtInRgn, as it handles a click or follows the
 * mouse), the controls and items of its window, and the pictures, icons
 * and short texts it draws on the screen.  Its screens are told apart by a
 * coarse picture of the screen, each with targets of its own, clicked in
 * turn (those labelled Quit or Exit passed over, as the menus' are), then
 * a few keys.  A step is productive when the screen changes or the
 * program runs code it had not run (a Toolbox call from a new place).  The
 * walk ends when the screen it is on has nothing left to try, or after
 * its time. */
enum { THUMB_W = 32, THUMB_H = 24, THUMB_SIZE = THUMB_W * THUMB_H * 3, NSCREENS = 48, NTARGETS = 1024 };
enum { NHASH = 4096, NCALLS = 1 << 16, SCREEN_STEPS = 300 };
static const uint64_t SCREEN_TIME = 90000000000; /* ns */
/* Kinds of target, in the order they are tried. */
enum { T_CONTROL, T_HIT, T_HOVER, T_SHAPE, T_DRAWN, T_TEXT, T_PATCH, T_KINDS };
static const char *const target_kinds[T_KINDS] = { "control", "hit test", "hover",  "button",
                                                   "picture", "text",     "patch" };
static struct {
    qrect r;        /* on the screen */
    int16_t x, y;   /* where a click goes */
    int16_t screen; /* the screen it was seen on; -1: drawn since the last step, -2: none (a duplicate) */
    uint8_t kind;
    bool tried;
    char label[32];
} targets[NTARGETS];
static int ntargets;
static int nnotes, last_note = -1; /* what is drawn off the screen (below) */
static int16_t target_hash[NHASH]; /* hit tests by rectangle and screen: index + 1, 0 empty */
static uint8_t (*thumbs)[THUMB_SIZE]; /* each screen's picture */
static uint8_t keys_tried[NSCREENS];
/* Targets clicked on each screen by kind: no more than PER_KIND pictures
 * or texts (a game's pieces, its score). */
enum { PER_KIND = 16 };
static uint8_t clicked_on[NSCREENS][T_KINDS];
static uint8_t thumb_then[THUMB_SIZE];
static int nscreens, on_screen = -1, acted_on = -1, settling, screen_steps;
static bool screening;
/* The screen watched a few steps before the walk's first, untouched: one
 * that changes by itself (a box blinking, a title's animation) is not
 * moved on by a step for changing; only code run tells. */
enum { WATCH_STEPS = 8 };
static int watched;
static bool self_moving;
static unsigned keys_given, productive;
static uint64_t screening_since;
/* The places Toolbox calls came from, a set: a new one is new code run. */
static uint32_t *call_sites;
static unsigned ncall_sites, calls_then;

/* The keys given on each screen, after its targets; the letters only on
 * a screen nothing has moved on yet (a title asking "Mouse or keyboard?
 * M/K", a game polling the keyboard for its own keys).  Not Q. */
static const struct {
    int ch, code;
    const char *name;
} screen_keys[] = { { 0x0D, 0x24, "Return" },    { ' ', 0x31, "space" }, { 0x1B, 0x35, "Escape" },
                    { 0x1F, 0x7D, "down arrow" }, { '1', 0x12, "1" },     { 'a', 0x00, "a" },
                    { 'b', 0x0B, "b" },           { 'c', 0x08, "c" },     { 'd', 0x02, "d" },
                    { 'e', 0x0E, "e" },           { 'f', 0x03, "f" },     { 'g', 0x05, "g" },
                    { 'h', 0x04, "h" },           { 'i', 0x22, "i" },     { 'j', 0x26, "j" },
                    { 'k', 0x28, "k" },           { 'l', 0x25, "l" },     { 'm', 0x2E, "m" },
                    { 'n', 0x2D, "n" },           { 'o', 0x1F, "o" },     { 'p', 0x23, "p" },
                    { 'r', 0x0F, "r" },           { 's', 0x01, "s" },     { 't', 0x11, "t" },
                    { 'u', 0x20, "u" },           { 'v', 0x09, "v" },     { 'w', 0x0D, "w" },
                    { 'x', 0x07, "x" },           { 'y', 0x10, "y" },     { 'z', 0x06, "z" } };
enum { NKEYS = sizeof screen_keys / sizeof screen_keys[0], NAMED_KEYS = 5 };
static bool moved_from[NSCREENS]; /* a step on the screen was productive */
/* The mouse swept over a screen once its targets are tried, for what it
 * does there: a picture drawn as it passes (a button lit), the cursor
 * changed, code run that had not run: targets at where it is (a program
 * that tests the mouse itself: Evolutionary War's planets). */
enum { SWEEP_W = 16, SWEEP_H = 12, SWEEP_GAP = 200000 /* instructions */ };
static bool swept[NSCREENS], dragged[NSCREENS], patched[NSCREENS];
static int sweep_steps; /* steps the sweep under way has left */
static uint32_t usual_cursor;

/* Steps not to take (--walk-avoid), as "X,Y" or "key NAME": kept from one
 * walk to the next. */
enum { NAVOID = 16 };
static char avoided[NAVOID][40];
static int navoided;

void machine_walk_avoid(const char *step)
{
    if (!step)
        navoided = 0;
    else if (navoided < NAVOID)
        snprintf(avoided[navoided++], sizeof avoided[0], "%s", step);
}

static bool avoid(const char *step)
{
    for (int i = 0; i < navoided; i++)
        if (!strcmp(avoided[i], step))
            return true;
    return false;
}

static void screen_walk_reset(void)
{
    ntargets = nscreens = screen_steps = settling = nnotes = sweep_steps = 0;
    usual_cursor = 0;
    last_note = -1;
    on_screen = acted_on = -1;
    screening = self_moving = false;
    watched = 0;
    targets_clicked = keys_given = productive = 0;
    screening_since = 0;
    memset(target_hash, 0, sizeof target_hash);
    bb_free(thumbs);
    thumbs = NULL;
    bb_free(call_sites);
    call_sites = NULL;
    ncall_sites = calls_then = 0;
}

/* Whether what the program tests and draws is looked at: walking, with
 * no menu bar (from the start, before the walk's first step). */
static bool watching(void) { return walking && !menu_bar_count(); }

static void add_target(int kind, qrect r, int x, int y, int screen, const char *label);
static bool screen_moved_on(void);

/* Something the program did as the mouse was swept over it. */
static void hover_here(void)
{
    if (!sweep_steps || on_screen < 0)
        return;
    uint32_t g = ev_mouse_global();
    int x = pt_h(g), y = pt_v(g);
    add_target(T_HOVER, (qrect){ (int16_t)(y - 8), (int16_t)(x - 8), (int16_t)(y + 8), (int16_t)(x + 8) }, x, y,
               on_screen, NULL);
}

void walker_note_cursor(gaddr data)
{
    if (!watching() || !data)
        return;
    uint32_t h = 2166136261u;
    for (int i = 0; i < 32; i++)
        h = (h ^ rd8(data + (gaddr)i)) * 16777619u;
    if (!sweep_steps)
        usual_cursor = h;
    else if (h != usual_cursor)
        hover_here();
}

void walker_note_call(uint32_t pc, uint32_t what)
{
    /* The routine called with the place it was called from: PowerPC
     * code may call all of them through one routine of its own. */
    pc ^= what * 2654435761u;
    if (!walking || !pc)
        return;
    if (!call_sites && !(call_sites = bb_host_calloc(NCALLS, sizeof *call_sites)))
        return;
    if (ncall_sites >= NCALLS / 2)
        return;
    for (uint32_t h = (pc * 2654435761u) >> 16;; h = (h + 1) & (NCALLS - 1)) {
        if (call_sites[h] == pc)
            return;
        if (!call_sites[h]) {
            call_sites[h] = pc;
            ncall_sites++;
            hover_here();
            return;
        }
    }
}

/* Local coordinates in a port that draws on the screen, to the screen's:
 * the amounts to add. */
static bool port_on_screen(gaddr port, int *dh, int *dv)
{
    if (!port)
        return false;
    pixdst d = qd_port_pixels(port);
    if (d.base != rd32(LM_ScrnBase))
        return false;
    *dh = -d.bounds.left;
    *dv = -d.bounds.top;
    return true;
}

static uint32_t rect_key(qrect r, int screen)
{
    uint32_t h = 2166136261u;
    int16_t v[5] = { r.top, r.left, r.bottom, r.right, (int16_t)screen };
    for (int k = 0; k < 5; k++)
        h = (h ^ (uint16_t)v[k]) * 16777619u;
    return h;
}

static bool same_rect(qrect a, qrect b)
{
    return a.top == b.top && a.left == b.left && a.bottom == b.bottom && a.right == b.right;
}

static int find_target(qrect r, int screen)
{
    for (uint32_t h = rect_key(r, screen) & (NHASH - 1);; h = (h + 1) & (NHASH - 1)) {
        int i = target_hash[h] - 1;
        if (i < 0)
            return -1;
        if (targets[i].screen == screen && same_rect(targets[i].r, r))
            return i;
    }
}

static void hash_target(int i)
{
    uint32_t h = rect_key(targets[i].r, targets[i].screen) & (NHASH - 1);
    while (target_hash[h])
        h = (h + 1) & (NHASH - 1);
    target_hash[h] = (int16_t)(i + 1);
}

/* A target seen, on the screen at r (its click at x, y), unless it is one
 * already, off the screen, too small or too big to be a button (a whole
 * window, the screen's background). */
static void add_target(int kind, qrect r, int x, int y, int screen, const char *label)
{
    int w = 0, h = 0;
    machine_screen_size(&w, &h);
    if (r.bottom - r.top < 4 || r.right - r.left < 4 || x < 0 || y < 0 || x >= w || y >= h ||
        4L * (r.bottom - r.top) * (r.right - r.left) > (long)w * h)
        return;
    int i = find_target(r, screen);
    if (i >= 0) {
        if (label && *label && !targets[i].label[0])
            snprintf(targets[i].label, sizeof targets[i].label, "%s", label);
        return;
    }
    if (ntargets == NTARGETS || ntargets >= NHASH / 2)
        return;
    i = ntargets++;
    targets[i].r = r;
    targets[i].x = (int16_t)x;
    targets[i].y = (int16_t)y;
    targets[i].screen = (int16_t)screen;
    targets[i].kind = (uint8_t)kind;
    targets[i].tried = false;
    snprintf(targets[i].label, sizeof targets[i].label, "%s", label ? label : "");
    hash_target(i);
}

void walker_note_hit(gaddr port, int top, int left, int bottom, int right, int x, int y, uint32_t pt)
{
    if (!watching())
        return;
    /* Only tests of where the mouse is (as GetMouse gives it in the
     * port, or on the screen): what the program's buttons are, not where
     * its sprites meet. */
    uint32_t g = ev_mouse_global();
    int dh = 0, dv = 0;
    if (pt != g) {
        if (!port)
            return;
        pixdst d = qd_port_pixels(port);
        if (pt_h(pt) != pt_h(g) + d.bounds.left || pt_v(pt) != pt_v(g) + d.bounds.top)
            return;
        dh = -d.bounds.left;
        dv = -d.bounds.top;
    }
    qrect r = { (int16_t)(top + dv), (int16_t)(left + dh), (int16_t)(bottom + dv), (int16_t)(right + dh) };
    add_target(T_HIT, r, x + dh, y + dv, screening ? on_screen : -1, NULL);
}

/* What is drawn off the screen (into a GWorld, a buffer of the program's
 * own), by the address of the pixels and the place among them: found on
 * the screen when copied there (CopyBits, through one buffer to another
 * too), where most games draw their screens. */
enum { NNOTES = 512 };
static struct {
    gaddr base;
    qrect r;
    uint8_t kind;
    char label[32];
} notes[NNOTES];

/* Text drawn on from the last (a letter at a time, a word at a time, as
 * DrawChar and DrawString go): one label, *r and label grown by it. */
static bool runs_on(qrect *r, char *label, size_t size, qrect s, const char *more)
{
    if (r->top != s.top || r->bottom != s.bottom || s.left < r->right || s.left - r->right > 12 ||
        strlen(label) + strlen(more) + 2 > size)
        return false;
    if (s.left > r->right)
        strcat(label, " ");
    strcat(label, more);
    r->right = s.right;
    return true;
}

/* Something drawn at r among the pixels at base (r relative to their top
 * left), a picture or text (a label): a target if those are the screen's,
 * else noted. */
static void note_at(gaddr base, qrect r, int kind, const char *label)
{
    if (base == rd32(LM_ScrnBase)) {
        int last_i = ntargets - 1;
        if (kind == T_TEXT && last_i >= 0 && targets[last_i].kind == T_TEXT && targets[last_i].screen == -1 &&
            runs_on(&targets[last_i].r, targets[last_i].label, sizeof targets[last_i].label, r, label)) {
            /* Not hashed by its new rectangle: found again at the step. */
            targets[last_i].x = (int16_t)((targets[last_i].r.left + targets[last_i].r.right) / 2);
            return;
        }
        add_target(kind, r, (r.left + r.right) / 2, (r.top + r.bottom) / 2, -1, label);
        return;
    }
    if (kind == T_TEXT && last_note >= 0 && notes[last_note].base == base && notes[last_note].kind == T_TEXT &&
        runs_on(&notes[last_note].r, notes[last_note].label, sizeof notes[last_note].label, r, label))
        return;
    for (int i = 0; i < nnotes; i++)
        if (notes[i].base == base && same_rect(notes[i].r, r)) {
            snprintf(notes[i].label, sizeof notes[i].label, "%s", label ? label : "");
            notes[i].kind = (uint8_t)kind;
            last_note = i;
            return;
        }
    int i = nnotes < NNOTES ? nnotes++ : (last_note + 1) % NNOTES;
    notes[i].base = base;
    notes[i].r = r;
    notes[i].kind = (uint8_t)kind;
    snprintf(notes[i].label, sizeof notes[i].label, "%s", label ? label : "");
    last_note = i;
}

/* Notes among the pixels at base drawn over by something bigger at r
 * (a new screen drawn into the buffer): forgotten. */
static void drawn_over(gaddr base, qrect r)
{
    int k = 0;
    for (int i = 0; i < nnotes; i++) {
        qrect n = notes[i].r;
        bool over = notes[i].base == base && n.top >= r.top && n.left >= r.left && n.bottom <= r.bottom &&
                    n.right <= r.right && !same_rect(n, r);
        if (!over)
            notes[k++] = notes[i];
    }
    if (k != nnotes)
        last_note = -1;
    nnotes = k;
}

/* r in the port's local coordinates, to its pixels'. */
static void note_in_port(gaddr port, qrect r, int kind, const char *label)
{
    if (!port)
        return;
    pixdst d = qd_port_pixels(port);
    if (!d.base)
        return;
    note_at(d.base,
            (qrect){ (int16_t)(r.top - d.bounds.top), (int16_t)(r.left - d.bounds.left),
                     (int16_t)(r.bottom - d.bounds.top), (int16_t)(r.right - d.bounds.left) },
            kind, label);
}

bool walker_watching(void) { return watching(); }

void walker_note_copy(gaddr src, qrect src_bounds, qrect src_r, gaddr dst, qrect dst_bounds, qrect dst_r)
{
    if (!watching() || !nnotes || !src || src == dst)
        return;
    int sl = src_r.left - src_bounds.left, st = src_r.top - src_bounds.top;
    int sw = src_r.right - src_r.left, sh = src_r.bottom - src_r.top;
    int dl = dst_r.left - dst_bounds.left, dt = dst_r.top - dst_bounds.top;
    int dw = dst_r.right - dst_r.left, dh = dst_r.bottom - dst_r.top;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return;
    if (dst != rd32(LM_ScrnBase))
        drawn_over(dst, (qrect){ (int16_t)dt, (int16_t)dl, (int16_t)(dt + dh), (int16_t)(dl + dw) });
    for (int i = 0, n = nnotes; i < n; i++) {
        if (notes[i].base != src)
            continue;
        qrect r = notes[i].r;
        int cx = (r.left + r.right) / 2 - sl, cy = (r.top + r.bottom) / 2 - st;
        if (cx < 0 || cy < 0 || cx >= sw || cy >= sh)
            continue;
        qrect m = { (int16_t)(dt + (r.top - st) * dh / sh), (int16_t)(dl + (r.left - sl) * dw / sw),
                    (int16_t)(dt + (r.bottom - st) * dh / sh), (int16_t)(dl + (r.right - sl) * dw / sw) };
        char label[32];
        snprintf(label, sizeof label, "%s", notes[i].label);
        note_at(dst, m, notes[i].kind, label);
    }
}

void walker_note_text(gaddr port, int top, int left, int bottom, int right, const uint8_t *text, int len)
{
    if (!watching() || len <= 0 || len > 31)
        return;
    char label[32];
    int n = 0;
    bool any = false;
    for (int i = 0; i < len; i++) {
        label[n++] = text[i] >= ' ' && text[i] < 0x7F ? (char)text[i] : '?';
        any |= text[i] > ' ';
    }
    label[n] = 0;
    if (any)
        note_in_port(port, (qrect){ (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right }, T_TEXT, label);
}

/* The screen, as the average colour of each of a grid of cells. */
static void thumb_now(uint8_t *t)
{
    int w = 0, h = 0;
    machine_screen_size(&w, &h);
    memset(t, 0, THUMB_SIZE);
    uint8_t *px = w > 0 && h > 0 ? bb_host_malloc((size_t)w * (size_t)h * 4) : NULL;
    if (!px)
        return;
    machine_screen_rgba(0, 0, w, h, px);
    for (int cy = 0; cy < THUMB_H; cy++)
        for (int cx = 0; cx < THUMB_W; cx++) {
            unsigned sum[3] = { 0, 0, 0 }, n = 0;
            for (int y = cy * h / THUMB_H; y < (cy + 1) * h / THUMB_H; y += 2)
                for (int x = cx * w / THUMB_W; x < (cx + 1) * w / THUMB_W; x += 2, n++)
                    for (int c = 0; c < 3; c++)
                        sum[c] += px[((size_t)y * (size_t)w + (size_t)x) * 4 + (size_t)c];
            for (int c = 0; c < 3; c++)
                t[(cy * THUMB_W + cx) * 3 + c] = (uint8_t)(n ? sum[c] / n : 0);
        }
    bb_free(px);
}

/* How many cells differ between two pictures of the screen. */
static int thumb_diff(const uint8_t *a, const uint8_t *b)
{
    int n = 0;
    for (int i = 0; i < THUMB_W * THUMB_H; i++)
        for (int c = 0; c < 3; c++)
            if (abs((int)a[i * 3 + c] - (int)b[i * 3 + c]) > 24) {
                n++;
                break;
            }
    return n;
}

/* The same screen: a button lit as the mouse passes, a caret, a clock
 * changing, but no more than a sixteenth of it. */
static bool same_screen(const uint8_t *a, const uint8_t *b)
{
    return thumb_diff(a, b) * 16 <= THUMB_W * THUMB_H;
}

/* Which screen a picture is, one of those seen or a new one. */
static int screen_of(const uint8_t *t)
{
    if (!thumbs && !(thumbs = bb_host_malloc(NSCREENS * sizeof *thumbs)))
        return 0;
    int best = -1, best_diff = 0;
    for (int i = 0; i < nscreens; i++) {
        int d = thumb_diff(thumbs[i], t);
        if (best < 0 || d < best_diff)
            best = i, best_diff = d;
    }
    if (best >= 0 && (best_diff * 16 <= THUMB_W * THUMB_H || nscreens == NSCREENS))
        return best;
    memcpy(thumbs[nscreens], t, THUMB_SIZE);
    keys_tried[nscreens] = 0;
    moved_from[nscreens] = false;
    swept[nscreens] = dragged[nscreens] = patched[nscreens] = false;
    memset(clicked_on[nscreens], 0, sizeof clicked_on[nscreens]);
    return nscreens++;
}

/* What was drawn since the last step, on the screen it was drawn for
 * (s): a duplicate of one there is dropped. */
static void place_drawn(int s)
{
    memset(target_hash, 0, sizeof target_hash);
    for (int i = 0; i < ntargets; i++)
        if (targets[i].screen >= 0)
            hash_target(i);
    for (int i = 0; i < ntargets; i++)
        if (targets[i].screen == -1) {
            bool dup = find_target(targets[i].r, s) >= 0;
            targets[i].screen = (int16_t)(dup ? -2 : s);
            if (!dup)
                hash_target(i);
        }
}

/* The front window's controls and items (a dialog's, the push buttons
 * too), targets of the screen s. */
static void add_window_targets(int s)
{
    gaddr w = tb_FrontWindow();
    if (!w || !WindowRecord_visible(w))
        return;
    bool dialog = dialog_in_front() == w;
    char text[64];
    qrect r;
    int b;
    for (int i = 1; i <= 64 && (b = dialog ? dialog_target(w, i, text, sizeof text, &r)
                                           : window_control(w, i, text, sizeof text, &r)) >= 0; i++)
        if (b == 2)
            add_target(T_CONTROL, r, (r.left + r.right) / 2, (r.top + r.bottom) / 2, s, text);
    for (int i = 1; dialog && i <= 64; i++) {
        int x, y;
        if ((b = dialog_button(w, i, text, sizeof text, &x, &y)) < 0)
            break;
        if (b == 2)
            add_target(T_CONTROL, (qrect){ (int16_t)(y - 4), (int16_t)(x - 4), (int16_t)(y + 4), (int16_t)(x + 4) }, x,
                       y, s, text);
    }
}

static bool inside(int x, int y, qrect r) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static long area(qrect r) { return (long)(r.bottom - r.top) * (r.right - r.left); }

/* Target i's label: its own, or the text drawn inside it. */
static const char *target_label(int i)
{
    if (targets[i].label[0])
        return targets[i].label;
    for (int j = 0; j < ntargets; j++)
        if (targets[j].kind == T_TEXT && targets[j].screen == targets[i].screen &&
            inside(targets[j].x, targets[j].y, targets[i].r))
            return targets[j].label;
    return "";
}

/* The next target of screen s to click: none labelled to quit, nor one
 * inside another already clicked there (a picture's text, a hit test's
 * picture), nor one avoided.  One labelled Cancel or Decline (a licence's)
 * only as a last resort, after the keys. */
static int next_target(int s, bool last_resort)
{
    for (int k = 0; k < T_KINDS; k++)
        for (int i = 0; i < ntargets; i++) {
            if (targets[i].screen != s || targets[i].kind != k || targets[i].tried ||
                ((k == T_HOVER || k >= T_DRAWN) && clicked_on[s][k] >= (k == T_PATCH ? 48 : PER_KIND)))
                continue;
            char at[24];
            snprintf(at, sizeof at, "%d,%d", targets[i].x, targets[i].y);
            if (!last_resort && declines(target_label(i)))
                continue;
            bool skip = passed_over(target_label(i)) || avoid(at);
            /* (Not inside one much bigger: a hit test of a whole panel.) */
            for (int j = 0; !skip && j < ntargets; j++)
                skip = j != i && targets[j].tried && targets[j].screen == s &&
                       inside(targets[i].x, targets[i].y, targets[j].r) && area(targets[j].r) <= 4 * area(targets[i].r);
            if (skip) {
                targets[i].tried = true;
                continue;
            }
            return i;
        }
    return -1;
}

/* The mouse moved over the front window (the screen, with none) in
 * steps a little apart, scripted to come as the program runs. */
static qrect walked_area(int *w, int *h)
{
    machine_screen_size(w, h);
    qrect a = { 20, 0, (int16_t)*h, (int16_t)*w };
    gaddr fw = tb_FrontWindow();
    if (fw && WindowRecord_visible(fw)) {
        pixdst px = qd_port_pixels(fw);
        qrect pr = qrect_get(fw + GrafPort_portRect_off);
        a = (qrect){ (int16_t)(pr.top - px.bounds.top), (int16_t)(pr.left - px.bounds.left),
                     (int16_t)(pr.bottom - px.bounds.top), (int16_t)(pr.right - px.bounds.left) };
    }
    return a;
}

/* A drag across the front window (the screen, with none), pressed in its
 * left quarter, moved right and down, let go: a paint program's stroke
 * (Saw, Streaky Brush), a slider, a piece moved. */
static void drag(void)
{
    int w = 0, h = 0;
    qrect a = walked_area(&w, &h);
    uint64_t at = g_cpu->icount + 100000;
    int x0 = a.left + (a.right - a.left) / 4, y0 = a.top + (a.bottom - a.top) / 3;
    int x1 = a.right - (a.right - a.left) / 4, y1 = a.bottom - (a.bottom - a.top) / 3;
    enum { MOVES = 16 };
    for (int k = 0; k <= MOVES + 1; k++, at += 100000) {
        int m = k > MOVES ? MOVES : k;
        int x = x0 + (x1 - x0) * m / MOVES, y = y0 + (y1 - y0) * m / MOVES;
        x = x < 0 ? 0 : x >= w ? w - 1 : x;
        y = y < 0 ? 0 : y >= h ? h - 1 : y;
        machine_script_add(at, 1, x, y, k == 0 ? 1 : k > MOVES ? 0 : -1);
    }
}

static void sweep(void)
{
    int w = 0, h = 0;
    qrect a = walked_area(&w, &h);
    uint64_t at = g_cpu->icount + SWEEP_GAP;
    for (int row = 0; row < SWEEP_H; row++)
        for (int col = 0; col < SWEEP_W; col++, at += SWEEP_GAP) {
            int c = row & 1 ? SWEEP_W - 1 - col : col;
            int x = a.left + (2 * c + 1) * (a.right - a.left) / (2 * SWEEP_W);
            int y = a.top + (2 * row + 1) * (a.bottom - a.top) / (2 * SWEEP_H);
            machine_script_add(at, 1, x < 0 ? 0 : x >= w ? w - 1 : x, y < 0 ? 0 : y >= h ? h - 1 : y, -1);
        }
    /* Steps of the machine's time, at 100 ns an instruction. */
    sweep_steps = (int)((at - g_cpu->icount) * 100 / SETTLE) + 2;
}

/* A step taken on screen s: what is on the screen and the code run so
 * far, to tell what it did at the next. */
static void acting(int s)
{
    acted_on = s;
    calls_then = ncall_sites;
    screen_moved_on();
}

/* The last resort on a screen nothing else moved on: what stands out on it
 * (a word, a bar, a shape on a plain background, as a button of the
 * program's own drawing that nothing told of: Slabbers' Play, Space
 * Junkie's bars), found in the pixels of the front window (the screen, with
 * none) cut into cells: patches of cells unlike the most common one, then
 * (for a picture behind them) patches of cells of one colour, each bigger
 * than a speck and smaller than a sixteenth of the whole; the biggest
 * PATCHES of them become targets of screen s. */
enum { CELL = 8, PATCHES = 24 };
typedef struct {
    qrect r;
    int cells;
} patch;

/* The patches of cells of the same class[] (-1: none) into found[], the
 * biggest kept; class[] is used up. */
static void patches_of(int16_t *class, int gw, int gh, int *queue, qrect a, patch *found, int *nfound)
{
    for (int start = 0; start < gw * gh; start++) {
        int16_t k = class[start];
        if (k < 0)
            continue;
        int n = 0, head = 0, top = gh, left = gw, bottom = 0, right = 0;
        queue[n++] = start;
        class[start] = -1;
        while (head < n) {
            int c = queue[head++], cx = c % gw, cy = c / gw;
            top = cy < top ? cy : top, bottom = cy + 1 > bottom ? cy + 1 : bottom;
            left = cx < left ? cx : left, right = cx + 1 > right ? cx + 1 : right;
            int next[4] = { cx > 0 ? c - 1 : -1, cx < gw - 1 ? c + 1 : -1, cy > 0 ? c - gw : -1,
                            cy < gh - 1 ? c + gw : -1 };
            for (int i = 0; i < 4; i++)
                if (next[i] >= 0 && class[next[i]] == k) {
                    class[next[i]] = -1;
                    queue[n++] = next[i];
                }
        }
        if (n < 2 || 16 * (bottom - top) * (right - left) > gw * gh)
            continue;
        int at = *nfound < PATCHES ? (*nfound)++ : -1;
        if (at < 0) { /* full: the smallest goes */
            at = 0;
            for (int i = 1; i < PATCHES; i++)
                if (found[i].cells < found[at].cells)
                    at = i;
            if (found[at].cells >= n)
                continue;
        }
        found[at].cells = n;
        found[at].r = (qrect){ (int16_t)(a.top + top * CELL), (int16_t)(a.left + left * CELL),
                               (int16_t)(a.top + bottom * CELL), (int16_t)(a.left + right * CELL) };
    }
}

static void add_patches(patch *found, int nfound, int s)
{
    for (int i = 0; i < nfound; i++) /* the biggest first */
        for (int j = i + 1; j < nfound; j++)
            if (found[j].cells > found[i].cells) {
                patch t = found[i];
                found[i] = found[j];
                found[j] = t;
            }
    for (int i = 0; i < nfound; i++) {
        qrect r = found[i].r;
        add_target(T_PATCH, r, (r.left + r.right) / 2, (r.top + r.bottom) / 2, s, NULL);
    }
}

static void find_patches(int s)
{
    int w = 0, h = 0;
    qrect a = walked_area(&w, &h);
    a.top = a.top < 0 ? 0 : a.top, a.left = a.left < 0 ? 0 : a.left;
    a.bottom = a.bottom > h ? (int16_t)h : a.bottom, a.right = a.right > w ? (int16_t)w : a.right;
    int gw = (a.right - a.left) / CELL, gh = (a.bottom - a.top) / CELL;
    if (gw < 4 || gh < 4)
        return;
    uint8_t *px = bb_host_malloc((size_t)w * (size_t)h * 4);
    uint8_t *avg = bb_host_malloc((size_t)gw * (size_t)gh * 3);
    int16_t *class = bb_host_malloc((size_t)gw * (size_t)gh * sizeof *class);
    int *queue = bb_host_malloc((size_t)gw * (size_t)gh * sizeof *queue);
    if (!px || !avg || !class || !queue) {
        bb_free(px), bb_free(avg), bb_free(class), bb_free(queue);
        return;
    }
    machine_screen_rgba(0, 0, w, h, px);
    static unsigned count[512];
    memset(count, 0, sizeof count);
    for (int c = 0; c < gw * gh; c++) {
        int cx = c % gw, cy = c / gw;
        unsigned sum[3] = { 0, 0, 0 };
        for (int y = 0; y < CELL; y++)
            for (int x = 0; x < CELL; x++)
                for (int k = 0; k < 3; k++)
                    sum[k] += px[((size_t)(a.top + cy * CELL + y) * (size_t)w + (size_t)(a.left + cx * CELL + x)) * 4 +
                                 (size_t)k];
        for (int k = 0; k < 3; k++)
            avg[c * 3 + k] = (uint8_t)(sum[k] / (CELL * CELL));
        class[c] = (int16_t)((avg[c * 3] >> 5) << 6 | (avg[c * 3 + 1] >> 5) << 3 | avg[c * 3 + 2] >> 5);
        count[class[c]]++;
    }
    int background = 0;
    for (int k = 1; k < 512; k++)
        if (count[k] > count[background])
            background = k;
    uint8_t bg[3] = { 0, 0, 0 };
    for (int c = 0; c < gw * gh; c++)
        if (class[c] == background) {
            memcpy(bg, avg + c * 3, 3);
            break;
        }
    patch found[PATCHES];
    int nfound = 0;
    /* First, cells of a strong colour, by its hue whatever its shade: a
     * button of the program's own drawing is most often coloured, where
     * text and frames are black, white or grey (Dragon Clash's green
     * arrow on its dark frame, Cuboids' green New Game on black). */
    int16_t *hue = bb_host_malloc((size_t)gw * (size_t)gh * sizeof *hue);
    if (hue) {
        for (int c = 0; c < gw * gh; c++) {
            int r = avg[c * 3], g = avg[c * 3 + 1], b = avg[c * 3 + 2];
            int hi = r > g ? (r > b ? r : b) : (g > b ? g : b), lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
            hue[c] = -1;
            if (hi - lo < 64 || hi < 64)
                continue;
            int h6 = hi == r ? (g >= b ? 0 : 5) : hi == g ? (b >= r ? 2 : 1) : (r >= g ? 4 : 3);
            hue[c] = (int16_t)h6;
        }
        patches_of(hue, gw, gh, queue, a, found, &nfound);
        add_patches(found, nfound, s);
        bb_free(hue);
        nfound = 0;
    }
    /* Then cells that stand out from the background, whatever their colour. */
    int16_t *fg = bb_host_malloc((size_t)gw * (size_t)gh * sizeof *fg);
    if (fg) {
        for (int c = 0; c < gw * gh; c++) {
            bool out = false;
            for (int k = 0; k < 3; k++)
                out |= abs((int)avg[c * 3 + k] - (int)bg[k]) > 48;
            fg[c] = out ? 0 : -1;
        }
        patches_of(fg, gw, gh, queue, a, found, &nfound);
        bb_free(fg);
    }
    add_patches(found, nfound, s);
    /* Then cells of one colour, not the background's. */
    nfound = 0;
    for (int c = 0; c < gw * gh; c++)
        if (class[c] == background)
            class[c] = -1;
    patches_of(class, gw, gh, queue, a, found, &nfound);
    add_patches(found, nfound, s);
    bb_free(px), bb_free(avg), bb_free(class), bb_free(queue);
}

/* Whether screen s has keys left to give, those avoided passed over. */
static bool keys_left(int s)
{
    char name[40];
    for (; keys_tried[s] < (moved_from[s] ? NAMED_KEYS : NKEYS); keys_tried[s]++) {
        snprintf(name, sizeof name, "key %s", screen_keys[keys_tried[s]].name);
        if (!avoid(name))
            return true;
    }
    return false;
}

/* One step of the screen walk; false when it is over. */
static bool screen_step(uint64_t now)
{
    if (sweep_steps && --sweep_steps)
        return true;
    uint8_t t[THUMB_SIZE];
    thumb_now(t);
    if (!screening) {
        screening = true;
        screening_since = now;
        say("no menu bar: walking the screen");
    }
    if (watched < WATCH_STEPS) {
        bool moved = screen_moved_on();
        if (watched++ && (moved || !same_screen(t, thumb_then)))
            self_moving = true;
        memcpy(thumb_then, t, THUMB_SIZE);
        if (watched == WATCH_STEPS && self_moving)
            say("the screen changes by itself: only new code run tells a step did something");
        return true;
    }
    if (!same_screen(t, thumb_then) && settling < 3) {
        /* Still changing since the last step (a screen drawn in, a
         * transition): given a few steps to settle. */
        memcpy(thumb_then, t, THUMB_SIZE);
        settling++;
        return true;
    }
    /* A screen that never settles (a game's play) is not moved on by the
     * step for changing either. */
    bool restless = settling == 3 || self_moving;
    settling = 0;
    memcpy(thumb_then, t, THUMB_SIZE);
    int s = screen_of(t);
    place_drawn(s);
    /* Changed: another screen, or a part of this one drawn anew (a
     * stroke painted, a piece moved), more than a caret's blink. */
    bool changed = acted_on >= 0 && (screen_moved_on() || s != acted_on);
    if (acted_on >= 0 && ((changed && !restless) || ncall_sites > calls_then)) {
        productive++;
        moved_from[acted_on] = true;
    }
    acted_on = -1;
    on_screen = s;
    add_window_targets(s);
    if (++screen_steps > SCREEN_STEPS || now - screening_since >= SCREEN_TIME)
        return false;
    char what[160];
    int i = next_target(s, false);
    if (i < 0 && !swept[s]) {
        swept[s] = true;
        snprintf(what, sizeof what, "the mouse swept over screen %d", s + 1);
        say(what);
        sweep();
        return true;
    }
    if (i < 0 && !dragged[s]) {
        dragged[s] = true;
        snprintf(last, sizeof last, "drag");
        snprintf(what, sizeof what, "a drag across screen %d", s + 1);
        say(what);
        acting(s);
        drag();
        return true;
    }
    if (i < 0 && !keys_left(s) && !patched[s]) {
        patched[s] = true;
        find_patches(s);
        i = next_target(s, false);
    }
    if (i < 0 && !keys_left(s))
        i = next_target(s, true);
    if (i >= 0) {
        targets[i].tried = true;
        targets_clicked++;
        clicked_on[s][targets[i].kind]++;
        const char *label = target_label(i);
        snprintf(last, sizeof last, "target%s%s%s at %d,%d", *label ? " \"" : "", label, *label ? "\"" : "",
                 targets[i].x, targets[i].y);
        snprintf(what, sizeof what, "%s (%s, screen %d)", last, target_kinds[targets[i].kind], s + 1);
        say(what);
        acting(s);
        click(targets[i].x, targets[i].y);
        return true;
    }
    if (keys_left(s)) {
        int k = keys_tried[s]++;
        keys_given++;
        snprintf(last, sizeof last, "key %s", screen_keys[k].name);
        snprintf(what, sizeof what, "%s (screen %d)", last, s + 1);
        say(what);
        acting(s);
        /* Held a while, as a user's: a program reading the keyboard
         * less often than another part of it (a timer task) takes its
         * picture of it sees it down (Boingo Electro's). */
        machine_post_key(screen_keys[k].ch, screen_keys[k].code, 0, 1, 0);
        machine_script_add(g_cpu->icount + 2000000, 4, screen_keys[k].ch, 0, screen_keys[k].code);
        return true;
    }
    return false;
}

/* The walk done: the run ends there, or with BLUEBOX_WALK_STAY=1 the
 * program goes on, left alone, its clock now the wall clock's as with
 * --realtime (scripts/cpu-idle.sh measures what it uses so). */
static void walk_finished(const char *why)
{
    const char *e = getenv("BLUEBOX_WALK_STAY");
    if (e && e[0] == '1') {
        if (!machine_wall_clock()) {
            uint64_t ns = machine_time_ns();
            machine_set_realtime(true);
            machine_clock_continue(ns);
        }
        printf("walk: %s, the program goes on\n", why);
        fflush(stdout);
        return;
    }
    cpu_halt(g_cpu, "%s", why);
}

/* The end of a screen walk: walked if any of its steps did something;
 * false if none did (the walk ends as it would have without it). */
static bool screen_walk_over(void)
{
    /* With nothing on the screen of its own (no window, not the whole
     * screen), only a target clicked or a screen of its own coming says
     * the program was walked, not code run at a key. */
    bool windowless = !tb_FrontWindow() && !machine_screen_mode_wanted();
    if (!productive || (windowless && !targets_clicked && nscreens < 2))
        return false;
    printf("walk: screen walk finished: %d screens, %u targets clicked, %u keys, %u steps productive\n", nscreens,
           targets_clicked, keys_given, productive);
    fflush(stdout);
    walking = false;
    walk_finished("screen walk finished");
    return true;
}

/* A button that puts away what a window says: an About box's OK, a
 * nag's Not Yet. */
static bool acknowledges(const char *text)
{
    return HAS_WORD(text, "ok", "okay", "done", "close", "continue", "dismiss", "thanks", "thank you", "not yet",
                    "later", "not now", "remind*", "no thanks");
}

/* The button of window w (a dialog with dialog) a person would click to
 * put it away, shown and enabled and not among clicked (by item): one
 * that acknowledges (OK, Done, Close, Continue), else its only button
 * unless that one goes off to a form or a page of its own (Register,
 * More Info).  None (0) in one with a Cancel, whose Escape is the way
 * out, as a person would press it. */
static int put_away_button(gaddr w, bool dialog, uint64_t clicked, char *text, size_t size, int *x, int *y)
{
    int (*button)(gaddr, int, char *, size_t, int *, int *) = dialog ? dialog_button : window_button;
    char t[64];
    int b, tx, ty, n = 0, only = 0, ack = 0;
    for (int i = 1; i <= 64 && (b = button(w, i, t, sizeof t, &tx, &ty)) >= 0; i++) {
        if (b != 2)
            continue;
        if (declines(t))
            return 0;
        n++;
        if (passed_over(t) || (clicked & 1ull << (i - 1)))
            continue;
        if (!only && button_rank(t, false) != 2)
            only = i;
        if (!ack && acknowledges(t))
            ack = i;
    }
    int i = ack ? ack : n == 1 ? only : 0;
    return i && button(w, i, text, size, x, y) == 2 ? i : 0;
}

/* How many push buttons dialog d shows: with to_click, those a click
 * would press now and the walk would (not a Quit); else any, dimmed too. */
static int dialog_buttons(gaddr d, bool to_click)
{
    char text[64];
    int b, x, y, n = 0;
    for (int i = 1; i <= 64 && (b = dialog_button(d, i, text, sizeof text, &x, &y)) >= 0; i++)
        n += to_click ? b == 2 && !passed_over(text) : b != 0;
    return n;
}

/* Whether window w is a box (an About box, a notice), not a document's
 * or a game's: its content half the screen or less. */
static bool a_box(gaddr w)
{
    int sw = 0, sh = 0;
    gaddr c = WindowRecord_contRgn(w);
    if (!c || !rd32(c))
        return false;
    qrect r = qrect_get(rd32(c) + 2);
    machine_screen_size(&sw, &sh);
    return area(r) * 2 <= (long)sw * sh;
}

/* The middle of window w's content, on the screen. */
static void content_middle(gaddr w, int *x, int *y)
{
    gaddr c = WindowRecord_contRgn(w);
    qrect r = c && rd32(c) ? qrect_get(rd32(c) + 2) : qrect_get(w + GrafPort_portRect_off);
    if (!(c && rd32(c))) {
        pixdst px = qd_port_pixels(w);
        r.left -= px.bounds.left, r.right -= px.bounds.left;
        r.top -= px.bounds.top, r.bottom -= px.bounds.top;
    }
    *x = (r.left + r.right) / 2;
    *y = (r.top + r.bottom) / 2;
}

/* The middle of window w's close box on the screen, found along its
 * title bar by what its definition says is there; false with none. */
static bool close_box(gaddr w, int *x, int *y)
{
    gaddr s = WindowRecord_strucRgn(w), c = WindowRecord_contRgn(w);
    if (!WindowRecord_goAwayFlag(w) || !s || !rd32(s) || !c || !rd32(c))
        return false;
    qrect sr = qrect_get(rd32(s) + 2), cr = qrect_get(rd32(c) + 2);
    if (cr.top - sr.top < 8 || sr.right - sr.left > 4096)
        return false; /* no title bar to find it in */
    int v = (sr.top + cr.top) / 2, first = -1, end = -1;
    for (int h = sr.left; h < sr.right; h++) {
        bool in = wm_hit_part(w, (uint32_t)(uint16_t)v << 16 | (uint16_t)h) == 6 /* inGoAway */;
        if (in && first < 0)
            first = h;
        if (!in && first >= 0) {
            end = h;
            break;
        }
    }
    if (first < 0)
        return false;
    *x = (first + (end < 0 ? first + 1 : end)) / 2;
    *y = v;
    return true;
}

/* A key pressed to put something away, said: the walk's log tells what
 * each step did. */
static void press(int ch, int code, unsigned modifiers, const char *name, const char *why)
{
    char what[96];
    snprintf(what, sizeof what, "press %s (%s)", name, why);
    say(what);
    key(ch, code, modifiers);
}

/* With the menus disabled after a choice that brought a box in front
 * (an About box of the program's own window that keeps them so until it
 * goes: PowerPlant's, MacApp's, ChessWorks'), that box put away as a
 * person would: its OK clicked, or with none a click in it (many close at
 * any click), then Escape, its close box (or with none its bottom right
 * corner, where an OK goes), Command-period; Return only after those, as
 * a program's own key handling may do anything with it (ChessWorks' About
 * disposes of itself at Return and goes on to run what was in it). */
static void put_away(int step)
{
    static const char *const why = "the menus disabled";
    gaddr w = tb_FrontWindow();
    bool shown = w && WindowRecord_visible(w);
    char text[64], what[96];
    int x = 0, y = 0;
    switch (step) {
    case 0:
        if (shown && put_away_button(w, dialog_in_front() == w, 0, text, sizeof text, &x, &y)) {
            snprintf(what, sizeof what, "button \"%s\" (%s)", text, why);
            say(what);
        } else {
            if (shown)
                content_middle(w, &x, &y);
            else
                machine_screen_size(&x, &y), x /= 2, y /= 2;
            snprintf(what, sizeof what, "click in %s (%s)", shown ? "the window" : "the screen", why);
            say(what);
        }
        click(x, y);
        break;
    case 1: press(0x1B, 0x35, 0, "Escape", why); break;
    case 2:
        /* Its close box, or with none, the corner where a box's OK goes
         * (Allostris' notices draw theirs there). */
        if (shown && close_box(w, &x, &y)) {
            snprintf(what, sizeof what, "click in the close box (%s)", why);
        } else if (shown && WindowRecord_contRgn(w) && rd32(WindowRecord_contRgn(w))) {
            qrect r = qrect_get(rd32(WindowRecord_contRgn(w)) + 2);
            x = r.right - 16 > r.left ? r.right - 16 : r.left;
            y = r.bottom - 12 > r.top ? r.bottom - 12 : r.top;
            snprintf(what, sizeof what, "click in the window's corner (%s)", why);
        } else
            break;
        say(what);
        click(x, y);
        break;
    case 3: press('.', 0x2F, 0x0100, "Command-period", why); break;
    case 4: press(0x0D, 0x24, 0, "Return", why); break;
    default:
        /* A program polling Button finds it down. */
        machine_screen_size(&x, &y);
        click(x / 2, y / 2);
        break;
    }
}

/* The program nudged on from a screen of its own: Return, a click,
 * Escape, and with no menu bar space, an arrow and a digit between.
 * False when it has been nudged enough. */
static bool nudge(void)
{
    if (waits >= WAITS)
        return false;
    int w = 0, h = 0;
    /* A program with no menus (a game) gets the keys a game takes too:
     * space, the arrows, a digit. */
    bool menuless = !menu_bar_count();
    /* Not into a modal dialog's fields, walked past (the keys would be
     * typed there: ladder's student number). */
    gaddr d = dialog_in_front();
    if (d && dialog_modal(d) && dialog_fields(d)) {
        waits++;
        return true;
    }
    /* A box come in front since the last choice (a notice, a document's
     * cover: eFax Microviewer's, whose Return there runs into nothing),
     * or any window after an About item (Auction Action Tracker's covers
     * the screen), is put away as a person would; not no window at all
     * (FileMaker Pro's Recover), nor the window that was there, nor a
     * game's (Allostris', whose play Return ends and Escape pauses).
     * Another come in front then (a notice after the About box: Priority
     * One's, of an extension not installed) is put away from the start,
     * its OK first, a few times after a choice; so is the window that was
     * there once it shows a button to put it away with (HexaSuper's
     * registration after its About, whose Return is Register: its Not
     * Yet), but not one with none to click (Allostris' nag, drawn in its
     * game window, whose Not Yet is no button), nudged as before. */
    gaddr front = tb_FrontWindow();
    char text[64];
    int x, y;
    if (!menuless && begun() && front && WindowRecord_visible(front) && (chose_about || a_box(front)) &&
        (front != front_at_choice ||
         (put_away_front && put_away_button(front, dialog_in_front() == front, 0, text, sizeof text, &x, &y)))) {
        if (front != put_away_front && waits % 6 && put_away_anew < 8) {
            put_away_anew++;
            waits -= waits % 6;
        }
        put_away_front = front;
        put_away(waits++ % 6);
        return true;
    }
    switch (waits++ % 6) {
    case 0:
        if (menuless)
            key(' ', 0x31, 0);
        break;
    case 2:
        if (menuless)
            key(0x1C + (waits / 6) % 4, (int[]){ 0x7B, 0x7C, 0x7E, 0x7D }[(waits / 6) % 4], 0);
        break;
    case 4:
        if (menuless)
            key('1', 0x12, 0);
        break;
    case 1:
        /* A bare Return into a game's screen (menuless), or any window
         * that is no dismissable box; but at a modeless About box or
         * notice left in front (RecCheck's About window, chosen from the
         * Apple menu and still up as the walk moves on), a click, as a
         * person would, which also makes the box's own controller the
         * target.  A stray Return there can reach a program's default-
         * button key handler running on the wrong, non-dialog target
         * (RecCheck's dispatches Return to a dialog-only method its main
         * document director has no slot for) and crash. */
        if (!menuless && front && WindowRecord_visible(front) && a_box(front) && !(d && dialog_modal(d))) {
            int cx, cy;
            if (!put_away_button(front, dialog_in_front() == front, 0, text, sizeof text, &cx, &cy))
                content_middle(front, &cx, &cy);
            click(cx, cy);
        } else
            key(0x0D, 0x24, 0);
        break;
    case 3:
        /* A program polling Button finds it down. */
        machine_screen_size(&w, &h);
        click(w / 2, h / 2);
        break;
    case 5: key(0x1B, 0x35, 0); break;
    default: break;
    }
    return true;
}

static uint8_t *screen_now(void)
{
    machine_screen_size(&screen_w, &screen_h);
    uint8_t *px = bb_host_malloc((size_t)screen_w * (size_t)screen_h * 4);
    if (px)
        machine_screen_rgba(0, 0, screen_w, screen_h, px);
    return px;
}

/* Whether the screen changed since screen_then over more than a caret's
 * blink or a cursor (a box of 64 by 64 pixels at least); it is then the
 * screen now. */
static bool screen_moved_on(void)
{
    int w = screen_w, h = screen_h;
    uint8_t *now = screen_now();
    bool moved = false;
    if (now && screen_then && w == screen_w && h == screen_h) {
        int top = h, left = w, bottom = -1, right = -1;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                size_t k = ((size_t)y * (size_t)w + (size_t)x) * 4;
                if (memcmp(now + k, screen_then + k, 3)) {
                    if (y < top) top = y;
                    if (y > bottom) bottom = y;
                    if (x < left) left = x;
                    if (x > right) right = x;
                }
            }
        moved = bottom - top >= 64 && right - left >= 64;
    }
    bb_free(screen_then);
    screen_then = now;
    return moved;
}

/* The front window's next button not yet pressed, pressed (true); false
 * when there is none left.  A dialog's are its button items, another
 * window's its push button controls.  Those that would end the run are
 * passed over, and at the start, Cancel and Decline (unless the window
 * has a Quit of its own).  *dimmed says whether one that may be pressed
 * later is dimmed for now. */
static bool press_a_button(bool *dimmed)
{
    gaddr w = tb_FrontWindow();
    if (!w || !WindowRecord_visible(w))
        return false;
    bool dialog = dialog_in_front() == w;
    if (dialog && dialog_modal(w))
        return false; /* ModalDialog's: walked as dialogs are */
    char text[64], what[96];
    int x, y, b;
    uint32_t sig = 2166136261u;
    for (int i = 1; i <= 64 && (b = dialog ? dialog_button(w, i, text, sizeof text, &x, &y)
                                           : window_button(w, i, text, sizeof text, &x, &y)) >= 0; i++)
        if (b) {
            for (const char *t = text; *t; t++)
                sig = (sig ^ (uint8_t)*t) * 16777619u;
            sig = (sig ^ (uint32_t)(x << 16 ^ y)) * 16777619u;
        }
    int at = 0;
    while (at < npressed_in && pressed_in[at].sig != sig)
        at++;
    if (at == npressed_in) {
        if (npressed_in == NWINDOWS)
            memmove(&pressed_in[0], &pressed_in[1], (size_t)--npressed_in * sizeof pressed_in[0]);
        at = npressed_in++;
        pressed_in[at].sig = sig;
        pressed_in[at].clicked = 0;
    }
    bool starting = !begun() && !has_quit(w, dialog);
    for (int i = 1; i <= 64 && (b = dialog ? dialog_button(w, i, text, sizeof text, &x, &y)
                                           : window_button(w, i, text, sizeof text, &x, &y)) >= 0; i++) {
        if (!b || (pressed_in[at].clicked & 1ull << (i - 1)) || passed_over(text) || (starting && declines(text)))
            continue;
        if (b == 1) {
            *dimmed = true;
            continue;
        }
        pressed_in[at].clicked |= 1ull << (i - 1);
        pressed++;
        snprintf(last, sizeof last, "button \"%s\"", text);
        snprintf(what, sizeof what, "%s (no menu bar)", last);
        say(what);
        click(x, y);
        return true;
    }
    return false;
}

/* Something the size of a button drawn wholly inside the port, smaller
 * than a quarter of it: not its background, nor a picture scrolled out of
 * sight. */
static bool button_sized(gaddr port, int top, int left, int bottom, int right)
{
    if (!port || bottom - top < 12 || right - left < 12)
        return false;
    qrect pr = qrect_get(port + GrafPort_portRect_off);
    return top >= pr.top && left >= pr.left && bottom <= pr.bottom && right <= pr.right &&
           4L * (bottom - top) * (right - left) <= (long)(pr.bottom - pr.top) * (pr.right - pr.left);
}

void walker_note_shape(gaddr port, int top, int left, int bottom, int right)
{
    if (watching() && button_sized(port, top, left, bottom, right))
        note_in_port(port, (qrect){ (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right }, T_SHAPE, NULL);
}

void walker_note_drawn(gaddr port, int top, int left, int bottom, int right)
{
    if (port && watching()) {
        pixdst d = qd_port_pixels(port);
        if (d.base && d.base != rd32(LM_ScrnBase))
            drawn_over(d.base, (qrect){ (int16_t)(top - d.bounds.top), (int16_t)(left - d.bounds.left),
                                        (int16_t)(bottom - d.bounds.top), (int16_t)(right - d.bounds.left) });
    }
    if (!walking || !button_sized(port, top, left, bottom, right))
        return;
    if (watching())
        note_in_port(port, (qrect){ (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right }, T_DRAWN, NULL);
    /* One the same size drawn over where one was is that one moved, a
     * sprite; and one the same size as a sprite, anywhere, is a sprite come
     * round again (Aspirin's, a picture a few pixels on at each frame, each
     * clicked in turn for ever as a new one). */
    qrect at = { (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right };
    int sprite = -1;
    for (int i = 0; i < nspots; i++) {
        qrect s = spots[i].r;
        if (spots[i].port != port || s.bottom - s.top != bottom - top || s.right - s.left != right - left)
            continue;
        if (s.top == top && s.left == left)
            return;
        if (top < s.bottom && s.top < bottom && left < s.right && s.left < right) {
            spots[i].r = at;
            spot_moved[i] = true;
            return;
        }
        if (spot_moved[i] && sprite < 0)
            sprite = i;
    }
    if (sprite >= 0) {
        spots[sprite].r = at;
        return;
    }
    if (nspots == NSPOTS) {
        memmove(&spots[0], &spots[1], (size_t)--nspots * sizeof spots[0]);
        memmove(&spot_moved[0], &spot_moved[1], (size_t)nspots * sizeof spot_moved[0]);
    }
    spot_moved[nspots] = false;
    spots[nspots].port = port;
    spots[nspots].r = (qrect){ (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right };
    spots[nspots++].clicked = false;
}

/* The front window's next picture not yet clicked, clicked (true). */
static bool click_a_picture(void)
{
    gaddr w = tb_FrontWindow();
    if (!w || !WindowRecord_visible(w))
        return false;
    gaddr d = dialog_in_front();
    if (d == w && dialog_modal(w))
        return false;
    for (int i = 0; i < nspots; i++) {
        qrect r = spots[i].r;
        if (spots[i].port != w || spots[i].clicked)
            continue;
        spots[i].clicked = true;
        pictured++;
        picture_waits = 0;
        pixdst px = qd_port_pixels(w);
        int x = (r.left + r.right) / 2 - px.bounds.left, y = (r.top + r.bottom) / 2 - px.bounds.top;
        char what[96];
        snprintf(last, sizeof last, "picture at %d,%d", x, y);
        snprintf(what, sizeof what, "%s (no menu bar)", last);
        say(what);
        click(x, y);
        return true;
    }
    return false;
}

/* The end of a walk that found no menu bar, as the program was. */
static void no_menu_bar(const char *why)
{
    printf("walk: %s\n", why);
    printf("walk: %u items chosen, %u buttons pressed, %u dialogs, %u left open\n", chosen, pressed, dialogs, left);
    fflush(stdout);
    walking = false;
    walk_finished("menu walk finished");
}

/* The end of a walk that found nothing to do with no menu bar: a program
 * with nothing on the screen of its own (a background program, a server,
 * a helper waiting for Apple events, or one that never got as far as its
 * first window), or stuck on a screen nothing moved on. */
static void no_menu_bar_found(void)
{
    bool windowless = !tb_FrontWindow() && !machine_screen_mode_wanted();
    /* One that installed Apple event handlers of its own and waits for
     * them with nothing on the screen is a server (Cron's commands, a
     * CGI, a mail router): it ran on, and that was its walk.  So is one
     * waiting with a PPC Toolbox port open (MacDOS's filters, which their
     * shell sends text to). */
    if (windowless && aem_app_handler_count() > 0 && machine_waiting_for_input()) {
        no_menu_bar("the program has nothing on the screen, it waits for Apple events");
        return;
    }
    if (windowless && ppctb_open_ports() > 0 && machine_waiting_for_input()) {
        no_menu_bar("the program has nothing on the screen, it waits for a PPC Toolbox session");
        return;
    }
    printf("walk: no menu bar appeared%s\n", windowless ? ", nor a window" : "");
    fflush(stdout);
    walking = false;
    cpu_halt(g_cpu, windowless ? "menu walk found no menu bar or window" : "menu walk found no menu bar");
}

void machine_walk_answer(const char *label, const char *text)
{
    if (!label) {
        memset(answers, 0, sizeof answers);
        nanswers = 0;
    } else if (nanswers < NANSWERS && text) {
        snprintf(answers[nanswers].label, sizeof answers[0].label, "%s", label);
        snprintf(answers[nanswers].text, sizeof answers[0].text, "%s", text);
        nanswers++;
    }
}

void machine_walk_program(const char *key) { snprintf(program_key, sizeof program_key, "%s", key ? key : ""); }

/* What kind of thing a field's label asks for: 's' a serial number, a
 * code, a key or a password (what comes with paying, which the walk never
 * makes up), 'o' an organization, 'e' an e-mail address, 'a' a street
 * address, 'p' a telephone number or postal code, 'n' a name, 0 none of
 * these. */
static char field_kind(const char *label)
{
    if (HAS_WORD(label, "mail*", "e-mail*", "internet"))
        return 'e';
    if (HAS_WORD(label, "phone", "telephone", "fax", "zip", "postal", "postcode"))
        return 'p';
    if (HAS_WORD(label, "serial*", "code*", "key", "password*", "unlock*", "licen*", "registration*", "activation",
                 "pin", "number*", "#"))
        return 's';
    if (HAS_WORD(label, "address", "street", "city"))
        return 'a';
    if (HAS_WORD(label, "company", "organization*", "organisation*", "firm", "business"))
        return 'o';
    if (HAS_WORD(label, "name*", "user", "owner"))
        return 'n';
    return 0;
}

/* The user's answer for field k (the dialog's kth) labelled label, or
 * NULL: "fieldK" for it, else the best of those whose label is the
 * field's kind or words of its label (both best). */
static const char *answer_for(int k, const char *label)
{
    char kind = field_kind(label), at[16];
    int best = -1, best_score = 0;
    snprintf(at, sizeof at, "field%d", k);
    for (int i = 0; i < nanswers; i++) {
        if (!strcasecmp(answers[i].label, at))
            return answers[i].text;
        const char *const words[] = { answers[i].label };
        int score = (field_kind(answers[i].label) == kind && kind ? 2 : 0) + (has_word(label, words, 1) ? 1 : 0);
        if (score > best_score ||
            (score == best_score && best >= 0 && strlen(answers[i].label) > strlen(answers[best].label)))
            best = i, best_score = score;
    }
    return best >= 0 && best_score ? answers[best].text : NULL;
}

/* Whether the dialog's text asks for a serial number or a password. */
static bool wants_code(const char *text)
{
    const char *w = asks_for(text);
    return w && (!strcmp(w, "a serial number") || !strcmp(w, "a password"));
}

/* Field k of dialog d (its item, label and kind): one the walk will not
 * type into of its own, as it asks for a code ('s'; with no field of the
 * dialog saying what it is, any but a name, an organization or an
 * address, in a dialog asking for a code). */
static bool secret_field(gaddr d, int k, char *label, size_t size)
{
    int item = dialog_field_item(d, k);
    label[0] = 0;
    if (!item)
        return false;
    dialog_field_label(d, item, label, size);
    char kind = field_kind(label);
    if (kind == 's')
        return true;
    if (kind)
        return false;
    char text[1024], other[64];
    for (int i = 1; dialog_field_item(d, i); i++) {
        dialog_field_label(d, dialog_field_item(d, i), other, sizeof other);
        if (field_kind(other) == 's')
            return false;
    }
    dialog_text(d, text, sizeof text);
    return wants_code(text);
}

/* Whether dialog d asks for a code the user has given no answer for:
 * a field of it the walk will not fill. */
static bool code_unanswered(gaddr d)
{
    char label[64];
    for (int k = 1; dialog_field_item(d, k); k++)
        if (secret_field(d, k, label, sizeof label) && !answer_for(k, label))
            return true;
    return false;
}

/* Whether dialog d has a field asking for a code that the user has given
 * an answer for. */
static bool code_answered(gaddr d)
{
    char label[64];
    for (int k = 1; dialog_field_item(d, k); k++)
        if (secret_field(d, k, label, sizeof label) && answer_for(k, label))
            return true;
    return false;
}

/* What the dialog d asks for (asks_for), from its text and its fields'
 * labels, or NULL. */
static const char *dialog_asks_for(gaddr d)
{
    char text[1024], label[64];
    dialog_text(d, text, sizeof text);
    const char *w = asks_for(text);
    if (w)
        return w;
    for (int k = 1; dialog_field_item(d, k); k++)
        if (secret_field(d, k, label, sizeof label))
            return HAS_WORD(label, "password*") ? "a password" : "a serial number";
    return NULL;
}

/* At the end of the walk at a dialog asking for a code the user has given
 * none for: the line of their serials file that would answer it, its
 * fields' labels with nothing after them, so a log tells what to fill in.
 * (The program's key from the host: creator, version, file name.) */
static void say_serials_line(gaddr d)
{
    char line[600], label[64];
    size_t n = (size_t)snprintf(line, sizeof line, "walk: the user's serials file has no line for this program: %s",
                                program_key[0] ? program_key : "(the program's creator, version and name)");
    int codes = 0;
    for (int k = 1; dialog_field_item(d, k); k++)
        codes += secret_field(d, k, label, sizeof label);
    /* Each field by its kind; where two ask for codes (a Registration
     * Number and an Activation Key), by their labels; one with a long
     * label or none, by its place. */
    for (int k = 1; dialog_field_item(d, k) && n < sizeof line; k++) {
        bool code = secret_field(d, k, label, sizeof label);
        char kind = field_kind(label), own[64];
        size_t m = 0;
        for (const char *c = label; *c && m < sizeof own - 1; c++)
            if (*c != ':' && *c != '=' && *c != '\t' && (uint8_t)*c >= ' ' && (uint8_t)*c < 0x7F && (m || *c != ' '))
                own[m++] = *c;
        while (m && own[m - 1] == ' ')
            m--;
        own[m] = 0;
        const char *name = code && codes > 1 ? (m && m <= 30 ? own : NULL) : code ? "serial" :
                           kind == 'n' ? "name" : kind == 'o' ? "organization" : kind == 'e' ? "email" : NULL;
        if (name)
            n += (size_t)snprintf(line + n, sizeof line - n, "\t%s=", name);
        else
            n += (size_t)snprintf(line + n, sizeof line - n, "\tfield%d=", k);
    }
    printf("%s\n", line);
    fflush(stdout);
}

/* The end of the walk at a dialog that stays.  With a Quit of its own,
 * its other buttons pressed and no menus to walk, it is the program
 * (MacroMind Player), walked; else it wants what the walk can't give, as
 * a registration's serial number or the program's own floppy, said when
 * its text tells. */
static void stays_up(int at)
{
    walking = false;
    /* (Or a dialog of it opened from the one with the Quit: Shiva Modems'
     * settings, from its list of modems.) */
    bool program = open_dialogs[at].quits;
    for (int i = 0; i < nopen && !program; i++)
        program = open_dialogs[i].quits && open_dialogs[i].clicked;
    if (program && !menu_bar_count()) {
        printf("walk: the program is a dialog, its buttons pressed\n");
        printf("walk: %u items chosen, %u dialogs, %u left open\n", chosen, dialogs, left);
        fflush(stdout);
        walk_finished("menu walk finished");
        return;
    }
    printf("walk: a dialog stays up after %s\n", last);
    fflush(stdout);
    gaddr d = dialog_in_front();
    const char *wants = d ? dialog_asks_for(d) : NULL;
    if (d)
        dialog_describe(d, nanswers > 0);
    if (wants && (!strcmp(wants, "a serial number") || !strcmp(wants, "a password")) && code_unanswered(d))
        say_serials_line(d);
    if (wants)
        cpu_halt(g_cpu, "menu walk stuck in a dialog after %s: it asks for %s", last, wants);
    else
        cpu_halt(g_cpu, "menu walk stuck in a dialog after %s", last);
}

/* A dialog come to the front for the first time, said: its text and
 * buttons, so a walk's log tells what it answered. */
static void note_dialog(gaddr d)
{
    char text[1024], line[256], title[64];
    int x, y, b;
    dialog_text(d, text, sizeof text);
    size_t n = (size_t)snprintf(line, sizeof line, "dialog \"%.80s%s\"", text, strlen(text) > 80 ? "..." : "");
    for (int i = 1; i <= 64 && (b = dialog_button(d, i, title, sizeof title, &x, &y)) >= 0 && n < sizeof line; i++)
        if (b)
            n += (size_t)snprintf(line + n, sizeof line - n, ", [%s]%s", title, b == 1 ? " (dimmed)" : "");
    for (char *c = line; *c; c++)
        if ((uint8_t)*c >= 0x7F)
            *c = '?';
    say(line);
}

/* Whether dialog d has items to click besides its push buttons, shown and
 * enabled (radio buttons, check boxes, scroll bars, pictures and user
 * items): a dialog the program is, an order form, a control panel. */
static bool has_controls(gaddr d)
{
    char text[64];
    qrect r;
    int x, y, b, n = 0;
    for (int i = 1; i <= 64 && (b = dialog_target(d, i, text, sizeof text, &r)) >= 0; i++)
        if (b == 2 && dialog_button(d, i, text, sizeof text, &x, &y) == 0)
            n++;
    return n >= 2;
}

/* A button of a nag that goes on with the program unregistered. */
static bool goes_on_unregistered(const char *text)
{
    return HAS_WORD(text, "not yet", "later", "continue", "try*", "demo*", "evaluat*", "skip", "remind*", "not now",
                    "unregistered", "no thanks");
}

/* A button of a nag that asks for money or a code that comes with paying
 * (Register, Buy, Enter Code: Action Dome's, whose Return is its Code). */
static bool asks_money(const char *text)
{
    return HAS_WORD(text, "regist*", "buy", "order*", "purchase", "pay*", "code*", "serial*", "licen*", "unlock*");
}

/* A nag at the program's start (a button to Register, Buy or Order among
 * its buttons, whose Return may well be that one: Zap'T'Balls', XTimer's)
 * has its button that goes on unregistered ("Not Yet", "Later",
 * "Continue") clicked first, before the keys, as a person would; so does
 * one asking whether to delete something, its No (Return would be Yes). */
static bool nag_answered(gaddr d, int at)
{
    char text[64], what[96], said[1024];
    int x, y, b, best = 0, later = 0, nag = 0, cancel = 0;
    bool dimmed_later = false;
    dialog_text(d, said, sizeof said);
    bool destructive = destroys(said);
    for (int i = 1; i <= 64 && (b = dialog_button(d, i, text, sizeof text, &x, &y)) >= 0; i++) {
        /* (Once waited for, a dimmed button showing the seconds left in
         * place of its title, ImageMapper's "Not Yet" counting 9 to 1,
         * is still that button.) */
        if (b == 1 && (button_rank(text, false) == 0 || (open_dialogs[at].waited && strpbrk(text, "0123456789"))))
            dimmed_later = true;
        if (b == 2 && !cancel && HAS_WORD(text, "cancel") && !(open_dialogs[at].clicked & 1ull << (i - 1)))
            cancel = i;
        if (b != 2 || passed_over(text) || (declines(text) && !destructive))
            continue;
        int rank = button_rank(text, destructive);
        /* A nag is one asking for money: a program's own start with Help
         * or About beside its Play or Start (MacroMind Player's, The
         * Grouch's, ArcPop's) is not, and its Play may never come back
         * to the walk; the keys first, as before. */
        nag |= destructive || asks_money(text);
        /* Once: a button that only came back to the dialog (Torquemada's
         * Start, whose file dialog a headless run cancels) is not the way
         * on, and the keys and other buttons come next. */
        if (open_dialogs[at].clicked & 1ull << (i - 1))
            continue;
        if (rank != 0 || (destructive && HAS_WORD(text, "yes", "ok", "delete*", "remove*", "erase*")))
            continue;
        /* "Not Yet" before an OK, which may be the form's own (Personal
         * Log's, which waits for the name it asks for). */
        if (!later && goes_on_unregistered(text))
            later = i;
        if (!best)
            best = i;
    }
    /* A nag that is not itself the form (its Register or Enter Code goes
     * to one): a form asking for the code may follow.  (TeleFinder's own
     * form, with its "Nodes licensed" button, is no nag before one.) */
    if (nag && !asks_for(said))
        to_form = true;
    /* A form asking for a serial number or a password the user has given
     * none for, or for the program's original disk, with a Demo, Try or
     * Not Yet of its own: that, as a person without one would (Skat's and
     * Sheepshead's "insert the original software disk", modeless, whose
     * Not Yet sets the game up; walked past, its New had no game). */
    const char *wants = asks_for(said);
    if (later && !nag && (code_unanswered(d) || (wants && !strcmp(wants, "its disk"))))
        nag = true;
    if (later)
        best = later;
    /* A splash that says to click anywhere, its only button Register
     * (InDisk Labeler's, whose Return is that button): a click in it,
     * once, as it asks. */
    else if (nag && !best && !open_dialogs[at].poked &&
             HAS_WORD(said, "click anywhere", "click to continue", "click the mouse", "click mouse")) {
        open_dialogs[at].poked++;
        say("click in the dialog (it says to)");
        content_middle(d, &x, &y);
        click(x, y);
        return true;
    }
    /* Its "Not Yet" or OK dimmed while it counts down (ObjectPlant's,
     * SimpleImage's, GraphicConverter's): waited for, as a person would,
     * not the Return that is its Enter Code. */
    else if (nag && dimmed_later && open_dialogs[at].waited < BUTTON_WAITS) {
        if (!open_dialogs[at].waited++)
            say("wait (a nag counting down)");
        return true;
    }
    /* A nag with nothing to go on unregistered but its Cancel, and no
     * field of its own (Mildew's "Enter Code", "Cancel", "Register...",
     * whose Return is Enter Code): its Cancel, as a person would, not the
     * keys that open the form for the code. */
    else if (nag && !best && cancel && !destructive && !licence(d) && !dialog_fields(d))
        best = cancel;
    if (!nag || !best || dialog_button(d, best, text, sizeof text, &x, &y) != 2)
        return false;
    open_dialogs[at].clicked |= 1ull << (best - 1);
    snprintf(what, sizeof what, "button \"%s\"", text);
    say(what);
    click(x, y);
    return true;
}

/* A form at the start asking for a serial number with a check box of its
 * own to go on without one ("Install Evaluation Copy", "Install Preview
 * Version": DataViz's installers) has it clicked, once, and its buttons
 * tried again. */
static bool evaluation_chosen(gaddr d, int at)
{
    char text[64], what[96];
    qrect r;
    int x, y, b;
    for (int i = 1; i <= 64 && (b = dialog_target(d, i, text, sizeof text, &r)) >= 0; i++) {
        if (b != 2 || dialog_button(d, i, what, sizeof what, &x, &y) != 0 || (open_dialogs[at].clicked & 1ull << (i - 1)) ||
            !HAS_WORD(text, "evaluat*", "demo*", "trial", "unregistered", "preview"))
            continue;
        open_dialogs[at].clicked = 1ull << (i - 1); /* its buttons again */
        open_dialogs[at].tries = 5;
        snprintf(what, sizeof what, "check box \"%s\"", text);
        say(what);
        click(r.left + 8, (r.top + r.bottom) / 2);
        return true;
    }
    return false;
}

/* Text typed as the user would, a key a character (the ANSI keyboard's;
 * capitals and '@' shifted), Return following at the next step. */
static void type_text(const char *text, const char *said)
{
    static const char keys[] = "asdfhgzxcv\0bqweryt123465=97-80]ou[ip\0lj'k;\\,/nm.";
    char what[96];
    if (said)
        snprintf(what, sizeof what, "%s", said);
    else
        snprintf(what, sizeof what, "text \"%s\" (an empty field)", text);
    say(what);
    for (const char *c = text; *c; c++) {
        int ch = *c == '@' ? '2' : (unsigned char)tolower((unsigned char)*c), code = 0x31; /* else the space bar */
        for (int k = 0; k < (int)sizeof keys - 1; k++)
            if (keys[k] == ch && ch)
                code = k;
        bool shift = isupper((unsigned char)*c) || *c == '@';
        key((unsigned char)*c, code, shift ? 0x0200 : 0);
    }
    return_next = true;
}

/* A sum the dialog's text asks for ("What is 15 + 38?", Multimedia
 * Designer's until it is registered), worked out into out. */
static bool sum_asked(const char *text, char *out, size_t size)
{
    for (const char *p = text; *p; p++) {
        if (!isdigit((unsigned char)*p) || (p > text && isdigit((unsigned char)p[-1])))
            continue;
        char *e;
        long a = strtol(p, &e, 10), b;
        while (*e == ' ')
            e++;
        char op = *e++;
        while (*e == ' ')
            e++;
        if (!strchr("+-x*", op) || !isdigit((unsigned char)*e))
            continue;
        b = strtol(e, &e, 10);
        while (*e == ' ')
            e++;
        if (*e != '?' && *e != '=') /* a question, not a date's "1995-1996" */
            continue;
        snprintf(out, size, "%ld", op == '+' ? a + b : op == '-' ? a - b : a * b);
        return true;
    }
    return false;
}

/* What goes in a field labelled label: a name, unless it asks for an
 * address or a number; NULL for a serial number, a code or a password,
 * which the walk never makes up (the user's own, or none). */
static const char *field_text(const char *label)
{
    switch (field_kind(label)) {
    case 'e': return "bluebox@example.com";
    case 'a': return "1 Infinite Loop";
    case 'p': return HAS_WORD(label, "zip", "postal", "postcode") ? "95014" : "408-555-0100";
    case 's': return NULL;
    default: return "Blue Box";
    }
}

/* A field left empty at the program's start that the program will not go
 * on without (a name to personalize the copy with: MediaPresenter asks
 * again until it has one) has a name typed in, as the user would; then
 * the dialog is dismissed as any other.  Only once the program has asked
 * again: a field may be left empty on purpose (Bolo RandomMap's, for a
 * value of its own choosing), and a registration's (HexaSuper's) has a
 * Not Yet to press instead. */
static void type_name(void) { type_text("Blue Box", NULL); }

/* In a modal dialog put up again, or one stuck at the start with its
 * buttons pressed (stuck): a field a step, Tab moving on to the next,
 * what is typed going by the field's label ("Serial Number:" a number,
 * "E-mail:" an address). */
static bool fill_in(gaddr d, int at, bool stuck)
{
    bool active = false;
    int item;
    /* (Not a dialog that is the program, with a Quit of its own, come
     * back after its Run: Differential's settings, whose numbers a name
     * typed into left it running for ever.) */
    /* (A form asking for a code the user has given none for is left
     * empty, for its Demo or Not Yet, or the end of the walk; one they
     * have given theirs for is filled in straight away.) */
    if (begun() || !dialog_modal(d) || open_dialogs[at].typed >= 8 || (!stuck && has_quit(d, true)) ||
        code_unanswered(d) || !(open_dialogs[at].again || stuck || code_answered(d)) ||
        !(item = dialog_empty_field(d, &active)))
        return false;
    open_dialogs[at].typed++;
    if (active) {
        char label[64], text[1024], sum[16];
        /* What is in it (spaces, an Escape the walk's keys typed) taken
         * out first, with Delete. */
        for (int n = dialog_field_length(d, item); n > 0 && n <= 64; n--)
            key(0x08, 0x33, 0);
        dialog_field_label(d, item, label, sizeof label);
        dialog_text(d, text, sizeof text);
        int k = 1;
        while (dialog_field_item(d, k) && dialog_field_item(d, k) != item)
            k++;
        const char *mine = answer_for(k, label), *made = field_text(label);
        if (mine) {
            /* Said without what it is: the user's serial is theirs. */
            char what[96], kind = field_kind(label);
            const char *program = strrchr(program_key, '\t');
            snprintf(what, sizeof what, "typed the user's %s for %.40s",
                     secret_field(d, k, text, sizeof text) ? "serial" : kind == 'n' ? "name" :
                     kind == 'o' ? "organization" : "entry", program ? program + 1 : "the program");
            type_text(mine, what);
        } else if (sum_asked(text, sum, sizeof sum))
            type_text(sum, NULL);
        else if (made)
            type_text(made, NULL);
        else {
            say("key tab (a field for a code)");
            key('\t', 0x30, 0);
        }
    } else {
        say("key tab (an empty field)");
        key('\t', 0x30, 0);
    }
    return true;
}

/* In a dialog window of the program's own (its own items and TextEdit
 * records: MediaPresenter's) seen with a field empty, once a dialog has
 * come and gone in front of it (the program's "You must enter your
 * Name."), unless the field typed into now has text.  (MediaPresenter
 * 1.0 keeps a field's text itself, its TextEdit records gone by then.)
 * Return follows at the next step. */
static bool fill_in_window(void)
{
    static gaddr front;
    gaddr w = tb_FrontWindow();
    bool was_front = w == front;
    front = w;
    if (begun() || !w || dialog_in_front() || !WindowRecord_visible(w) || window_typed >= 8)
        return false;
    int16_t variant = tb_GetWVariant(w);
    if (variant != 1 && variant != 5)
        return false; /* not a dBoxProc or movableDBoxProc */
    gaddr te = te_field_in(w);
    bool empty = te && (int16_t)TERec_teLength(rd32(te)) <= 0;
    if (empty && w != field_window) {
        qrect r = qrect_get(rd32(te) + TERec_viewRect_off);
        pixdst px = qd_port_pixels(w);
        field_window = w;
        field_dialogs = dialogs_shown;
        field_x = (r.left + r.right) / 2 - px.bounds.left;
        field_y = (r.top + r.bottom) / 2 - px.bounds.top;
    }
    /* In front a step already: keys typed as it comes back from behind
     * the dialog are lost (MediaPresenter 1.0 flushes them). */
    if (w != field_window || dialogs_shown == field_dialogs || (te && !empty) || !was_front)
        return false;
    field_dialogs = dialogs_shown;
    window_typed++;
    click(field_x, field_y); /* into the field again: the walk's clicks may have left another one current */
    type_name();
    return true;
}

/* The machine's time to the walk's next step, 0 when it is due or there
 * is no walk: a program asleep in WaitNextEvent is woken by that step as
 * by any input, so its sleep ends there. */
uint64_t walker_next_in(void)
{
    uint64_t now = machine_time_ns();
    if (!walking || !g_cpu || g_cpu->halted || now >= next_at)
        return 0;
    return next_at - now;
}

/* At each slice: a program that has given the walk no turn for a long
 * while is waiting in a loop of its own with no event calls, reading the
 * button or the keyboard from low memory (Puzzle Panic's About waits for
 * MBState, FarOut!'s draws its animation meanwhile), and is given one:
 * after so many instructions, or as long of the machine's time, which
 * drawing moves on faster. */
void walker_slice(uint64_t icount)
{
    enum { NO_TURN = 300000000 }; /* instructions */
    static const uint64_t NO_TURN_NS = 30000000000u; /* as long at 100 ns an instruction */
    /* (A turn taken in an earlier machine of the process, the tests',
     * can be later than this one's clock.) */
    uint64_t now = machine_time_ns();
    if (walking && ((icount >= turn_icount && icount - turn_icount > NO_TURN) ||
                    (now >= turn_ns && now - turn_ns > NO_TURN_NS)))
        walker_idle(icount);
}

void walker_idle(uint64_t icount)
{
    turn_icount = icount;
    uint64_t now = machine_time_ns();
    turn_ns = now;
    if (!walking || !g_cpu || g_cpu->halted || now < next_at)
        return;
    next_at = now + SETTLE;
    steps++;
    if (return_next) {
        return_next = false;
        key(0x0D, 0x24, 0);
        return;
    }
    gaddr d = dialog_in_front();
    uint32_t sig = d ? dialog_signature(d) : 0;
    /* (Once the screen is walked, a dialog in front is one of its
     * screens, its items targets: an order form changing as its radio
     * buttons are clicked is not a new dialog to dismiss.) */
    if (d && sig != left_open && !screening) {
        int at = 0;
        while (at < nopen && open_dialogs[at].sig != sig)
            at++;
        if (at == nopen) {
            if (nopen == NDIALOGS)
                memmove(&open_dialogs[0], &open_dialogs[1], (size_t)--nopen * sizeof open_dialogs[0]);
            at = nopen++;
            open_dialogs[at].sig = sig;
            open_dialogs[at].tries = open_dialogs[at].waited = open_dialogs[at].typed = 0;
            open_dialogs[at].clicked = 0;
            open_dialogs[at].quits = false;
            open_dialogs[at].again = false;
            open_dialogs[at].rearmed = 0;
            open_dialogs[at].cancelled = false;
            open_dialogs[at].poked = 0;
            note_dialog(d);
            open_dialogs[at].polls = ev_queue_polls();
            open_dialogs[at].seen = steps;
            dialogs++;
            dialogs_shown++;
        }
        if (open_dialogs[at].seen + 1 < steps) {
            open_dialogs[at].again = true;
            dialogs_shown++;
        }
        open_dialogs[at].seen = steps;
        if (fill_in(d, at, false))
            return;
        if (!begun() && !open_dialogs[at].tries && nag_answered(d, at))
            return;
        bool modal = dialog_modal(d), own = !modal && ev_queue_polls() == open_dialogs[at].polls;
        /* After the walk's first choice, a dialog it opened (an About box)
         * is put away first as a person would: its OK, Done, Close or
         * Continue clicked, or with no buttons at all, a click in its
         * middle; Return may not be what it takes (a dialog with no
         * default, or one whose program's own filter does something else
         * with it). */
        if (begun() && !open_dialogs[at].tries) {
            char text[64], what[96];
            int x, y, i = put_away_button(d, true, open_dialogs[at].clicked, text, sizeof text, &x, &y);
            if (i) {
                open_dialogs[at].clicked |= 1ull << (i - 1);
                snprintf(what, sizeof what, "button \"%s\"", text);
                say(what);
                click(x, y);
                return;
            }
            if (modal && !open_dialogs[at].poked && !dialog_buttons(d, false) && !has_controls(d)) {
                open_dialogs[at].poked++;
                say("click in the dialog");
                content_middle(d, &x, &y);
                click(x, y);
                return;
            }
        }
        int *tries = &open_dialogs[at].tries;
        /* Before the walk's first choice, a dialog is the program's own
         * start (a splash, a registration notice, Bolo's game setup), whose
         * Cancel may well be Quit: its default button first.  After, one a
         * menu item opened: Cancel first. */
        static const int starting[5] = { 2, 3, 0, 1, 4 }, opened[5] = { 0, 1, 2, 3, 4 };
        int step = *tries < 5 ? (begun() ? opened : starting)[*tries] : 5;
        if (step < 5)
            ++*tries;
        if ((step == 0 || step == 1) && !begun() && licence(d))
            return;
        /* Return and Enter after the first choice only in a dialog with
         * nothing to click: one with buttons has them clicked next. */
        if ((step == 2 || step == 3) && begun() && (modal || own) && dialog_buttons(d, true))
            step = *tries = 5;
        switch (step) {
        case 0: press(0x1B, 0x35, 0, "Escape", "a dialog"); return;
        case 1: press('.', 0x2F, 0x0100, "Command-period", "a dialog"); return;
        case 2: press(0x0D, 0x24, 0, "Return", "a dialog"); return;
        case 3: press(0x03, 0x4C, 0, "Enter", "a dialog"); return;
        case 4: press('w', 0x0D, 0x0100, "Command-W", "a modeless dialog"); return;
        default: {
            /* Keys did nothing for a modal dialog: its buttons, a click on
             * each in turn ("Not Yet" with no Cancel item, a nag's "Demo"
             * past a Return that only asks for the code again, the buttons
             * of a program that is all one dialog), but for those that
             * would end the run, and a starting one's Cancel, which may
             * well quit.  (Not a window the program runs itself: an
             * installer's progress, whose Stop would cut it short.)  One
             * whose program has asked for no event since it came up is
             * run by a loop of the program's own polling the mouse and
             * keyboard, which the menus can't get past (HemiRoids' Set
             * Keys): its buttons too, but not a Stop or Cancel. */
            char text[64], what[96];
            int x, y, b;
            bool dimmed = false, starting = !begun() && !has_quit(d, true);
            /* At the start, the button that best goes on with the program
             * first (button_rank: "Not Yet" before "Register"); after, in
             * turn.  A dialog asking for a disk or a file goes on at its
             * Cancel. */
            const char *wants = starting ? dialog_asks_for(d) : NULL;
            char said[1024];
            dialog_text(d, said, sizeof said);
            bool prompt = (wants && (!strcmp(wants, "its disk") || !strcmp(wants, "a file it can't find"))) ||
                          (starting && destroys(said));
            int best = 0, best_rank = 0, buttons = 0;
            for (int i = 1; (modal || own) && i <= 64 && (b = dialog_button(d, i, text, sizeof text, &x, &y)) >= 0;
                 i++) {
                buttons += b != 0;
                if (!b || (open_dialogs[at].clicked & 1ull << (i - 1)))
                    continue;
                if (passed_over(text)) {
                    open_dialogs[at].quits = true;
                    continue;
                }
                if ((starting || own) && declines(text) && !prompt)
                    continue;
                if (own && strcasestr(text, "stop"))
                    continue;
                if (b == 1) {
                    dimmed = true;
                    continue;
                }
                int rank = starting ? button_rank(text, prompt) : !acknowledges(text);
                if (starting && prompt && destroys(said) && HAS_WORD(text, "yes", "ok", "delete*", "remove*", "erase*",
                                                                         "trash*", "replace*", "overwrite*", "discard*"))
                    rank = 3; /* only when nothing else goes on */
                if (!best || rank < best_rank)
                    best = i, best_rank = rank;
            }
            /* All pressed and the dialog put up again (an alert's Continue
             * back to the program's window, which puts it up again): its
             * buttons again, an alert's any number of times, another's
             * once (Apple HD SC Setup, with no drive to find). */
            if (!best && open_dialogs[at].clicked && open_dialogs[at].again &&
                open_dialogs[at].rearmed < (buttons == 1 ? 8 : 1)) {
                open_dialogs[at].rearmed++;
                open_dialogs[at].again = false;
                open_dialogs[at].clicked = 0;
                open_dialogs[at].tries = 5; /* not its keys again */
                next_at = now; /* its buttons at the next turn */
                return;
            }
            if (best && dialog_button(d, best, text, sizeof text, &x, &y) == 2) {
                if (starting && asks_money(text) && !wants)
                    to_form = true;
                open_dialogs[at].clicked |= 1ull << (best - 1);
                snprintf(what, sizeof what, "button \"%s\"", text);
                say(what);
                click(x, y);
                return;
            }
            /* None at all (a game's "Player 2 goes first...", Power
             * Players', waiting for a click anywhere): a click in its
             * middle, as a person would. */
            if (modal && !buttons && open_dialogs[at].poked < 3) {
                open_dialogs[at].poked++;
                pixdst px = qd_port_pixels(d);
                qrect pr = qrect_get(d + GrafPort_portRect_off);
                snprintf(what, sizeof what, "click in the dialog");
                say(what);
                click((pr.left + pr.right) / 2 - px.bounds.left, (pr.top + pr.bottom) / 2 - px.bounds.top);
                return;
            }
            /* A button dimmed for now: a nag's "Not Yet" counting down. */
            if (dimmed && open_dialogs[at].waited++ < BUTTON_WAITS)
                return;
            /* Still there: a modeless window most likely, which the menus
             * get past; a modal one ends the walk at the next step's turn,
             * as nothing else will change.  (A modeless one after another
             * at the start is walked past too: the splash, then a
             * program's palettes, Fusion's, or its licence, Terrain
             * Builder's.) */
            if (modal && fill_in(d, at, true))
                return;
            /* At the start, a dialog that wants what the walk can't give (a
             * serial number) ends the walk saying so; another (a nag whose
             * Cancel goes on unregistered: XTimer's) has its Cancel pressed
             * as the last resort, not a licence's Decline, which quits, nor in a
             * dialog that is the program (see has_controls), whose Cancel
             * is its Quit. */
            /* (One that asks for a code the walk came to by a nag's
             * Register or Enter Code, its Not Yet dimmed or none: its
             * Cancel goes back to the nag, each time it comes,
             * PrintUseMonitor's.) */
            bool form = to_form && wants && !strcmp(wants, "a serial number");
            if (modal && !begun() && (!open_dialogs[at].cancelled || form) && (!wants || form) && !licence(d) &&
                (!has_controls(d) || form)) {
                for (int i = 1; i <= 64 && (b = dialog_button(d, i, text, sizeof text, &x, &y)) >= 0; i++)
                    if (b == 2 && declines(text) && !passed_over(text)) {
                        open_dialogs[at].cancelled = true;
                        open_dialogs[at].clicked |= 1ull << (i - 1);
                        dialog_describe(d, nanswers > 0); /* what it was the walk gave up on */
                        snprintf(what, sizeof what, "button \"%s\" (the last resort)", text);
                        say(what);
                        click(x, y);
                        return;
                    }
            }
            if (modal && !begun() && wants && evaluation_chosen(d, at))
                return;
            if ((left_open || wants) && !begun() && modal) {
                stays_up(at);
                return;
            }
            /* A modeless one a menu item opened that its keys left up
             * (GraphicConverter's Convert More, whose own key handling
             * takes no Escape) has its Cancel clicked, as a person would
             * put it away, before it is walked past. */
            if (!modal && !own && begun()) {
                for (int i = 1; i <= 64 && (b = dialog_button(d, i, text, sizeof text, &x, &y)) >= 0; i++)
                    if (b == 2 && !strcasecmp(text, "cancel") && !(open_dialogs[at].clicked & 1ull << (i - 1))) {
                        open_dialogs[at].clicked |= 1ull << (i - 1);
                        snprintf(what, sizeof what, "button \"%s\"", text);
                        say(what);
                        click(x, y);
                        return;
                    }
            }
            printf("walk: a dialog stays open after %s; walking past it\n", last);
            fflush(stdout);
            left_open = sig;
            left++;
            break;
        }
        }
    }
    if (fill_in_window())
        return;
    if (!started_at)
        started_at = now;
    if (!menu_bar_count()) {
        /* No menu bar yet: the program is starting, or showing a title of
         * its own that waits for a key or a click (Diamonds). */
        if (now - started_at < WARM_UP)
            return;
        /* One whose SIZE says it runs only in the background (Syslogd,
         * Web Sharing Extension) is given no keys or clicks, as a Mac
         * gives it none (Web Sharing Extension's debug check of a key
         * converts the same string again and again until it overwrites
         * its own jump table): it runs on, and that is its walk. */
        if (g_app_size_flags & 0x0400) {
            if (now - started_at >= PATIENCE)
                no_menu_bar("the program is background-only, it ran on");
            return;
        }
        if (screening) {
            if (!screen_step(now) && !screen_walk_over())
                no_menu_bar_found();
            return;
        }
        bool game = machine_screen_mode_wanted() != NULL;
        /* The screen at each step from halfway through the first nudging
         * (a screen drawn late, once, as a notice, is not taken for one
         * that goes on drawing), and between them, whether it changed: a
         * game's title answering a key may come back to where it was
         * (Age of Empires' main menu).  Not a window coming or going,
         * nor a modal dialog drawn anew (MediaPresenter's, put up again
         * and again as it asks for a name). */
        if (screen_then || waits == WAITS / 2) {
            gaddr front = tb_FrontWindow();
            if (screen_moved_on() && front == front_then && !(d && dialog_modal(d)))
                screen_moved = true;
            front_then = front;
        }
        if (nudge())
            return;
        bool dimmed = false;
        if (press_a_button(&dimmed)) {
            waits = WAITS; /* nudged enough: the buttons now, a step apart */
            return;
        }
        /* A button dimmed for now: a licence's Accept while it counts
         * down (Terrain Builder's). */
        if (dimmed && button_waits++ < BUTTON_WAITS)
            return;
        /* A game with no menus, in a window or the whole screen, given
         * keys and clicks: walked if it went on drawing, not one stuck on
         * a still screen.  One still, with no buttons, has the pictures
         * in its window clicked (buttons of its own drawing). */
        bool drew_on = (game || tb_FrontWindow()) && screen_moved;
        if (!drew_on && !pressed && click_a_picture()) {
            waits = WAITS;
            return;
        }
        if (pressed) {
            no_menu_bar("the program is a window, its buttons pressed");
            return;
        }
        if (drew_on) {
            no_menu_bar(game ? "the program has the whole screen, it drew on as keys and clicks were given"
                             : "the program has no menus, it drew on as keys and clicks were given");
            return;
        }
        if (d && sig == left_open) {
            /* The dialog walked past, its buttons pressed, is all there
             * is.  (Without buttons it is more likely a screen of the
             * program's own: Space Gypsy's, all pictures.) */
            int at = 0;
            while (at < nopen && open_dialogs[at].sig != sig)
                at++;
            if (at < nopen && (open_dialogs[at].clicked || open_dialogs[at].quits) &&
                (open_dialogs[at].quits || dialog_asks_for(d) || !has_controls(d))) {
                stays_up(at);
                return;
            }
            /* One with controls besides its push buttons (an order form's
             * radio buttons and arrows: IMG's) is the program: walked as a
             * screen of its own, below. */
        }
        /* Perhaps still starting: its window's buttons and its screen are
         * looked at again at each step until PATIENCE has passed, and it
         * is nudged again (a game's title screens one after another, each
         * waiting for a key: Nanosaur 1.1.7's). */
        if (now - started_at < PATIENCE) {
            waits = 0;
            return;
        }
        /* Its pictures clicked, and what the last one opened given time to
         * draw (a window of its own, with pictures of its own): walked. */
        if (pictured) {
            if (picture_waits++ < WAITS)
                return;
            no_menu_bar("the program is a window, the pictures in it clicked");
            return;
        }
        /* Nothing on the screen of its own: a background program (a
         * server, a helper waiting for Apple events), or one that never got
         * as far as its first window. */
        /* Else its screen is walked, by what it tests the mouse against
         * and draws. */
        if (!screen_step(now) && !screen_walk_over())
            no_menu_bar_found();
        return;
    }
    if (!menus_at)
        menus_at = now;
    if (now - menus_at < WARM_UP)
        return;
    /* The next item that can be chosen, from where the walk is.  Items
     * disabled now are not given up on: a program keeps its menus disabled
     * while it shows a screen of its own (Glider's About), so the walk
     * waits for them, nudging the program on (Return, a click, Escape),
     * and ends only when nothing becomes enabled. */
    bool waiting_for = false;
    for (int mi = menu_i, n = item_n; mi < menu_bar_count(); mi++, n = 1) {
        for (;; n++) {
            char text[64];
            bool enabled, submenu;
            if (!menu_bar_item(mi, n, text, sizeof text, &enabled, &submenu))
                break;
            /* Command-Q is Quit whatever the item says (Disk Copy's German
             * "Beenden"). */
            int cmd = menu_bar_item_key(mi, n);
            bool candidate = !submenu && !passed_over(text) && cmd != 'Q' && cmd != 'q' && !(mi == 0 && n > 1) &&
                             text[0] != '-';
            if (!candidate || !enabled) {
                LOGF(LOG_TRAPS, "  walk passes menu %d item %d \"%s\"%s\n", menu_bar_id(mi), n, text,
                     enabled ? "" : " (disabled)");
                waiting_for |= candidate;
                continue;
            }
            int16_t id = menu_bar_id(mi);
            uint32_t key = 2166136261u ^ (uint16_t)id;
            for (const char *t = text; *t; t++)
                key = (key ^ (uint8_t)*t) * 16777619u;
            int seen = 0;
            while (text[0] && seen < nchosen_items && chosen_items[seen] != key)
                seen++;
            if (text[0] && seen < nchosen_items) {
                LOGF(LOG_TRAPS, "  walk passes menu %d item %d \"%s\" (chosen already)\n", id, n, text);
                continue;
            }
            if (nchosen_items < NCHOSEN)
                chosen_items[nchosen_items++] = key;
            snprintf(last, sizeof last, "menu %d item %d \"%s\"", id, n, text);
            say(last);
            chosen++;
            nopen = 0;
            menu_i = mi;
            item_n = n + 1;
            waits = put_away_anew = 0;
            put_away_front = 0;
            front_at_choice = tb_FrontWindow();
            chose_about = (mi == 0 && n == 1) || HAS_WORD(text, "about");
            machine_choose_menu(id, (int16_t)n);
            return;
        }
    }
    if (waiting_for && nudge())
        return;
    printf("walk: %u items chosen, %u dialogs, %u left open\n", chosen, dialogs, left);
    fflush(stdout);
    walking = false;
    walk_finished("menu walk finished");
}
