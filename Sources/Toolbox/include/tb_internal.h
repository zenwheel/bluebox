/* Shared declarations for the Toolbox implementation (not a public API). */
#ifndef TB_INTERNAL_H
#define TB_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "m68k.h"
#include "log.h"
#include "lowmem_gen.h"
#include "machine.h"
#include "mem.h"
#include "structs_gen.h"
#include "tb_protos_gen.h"
#include "trap.h"

/* The one CPU in this process. */
extern cpu68k *g_cpu;

/* Natives that manage the 68k stack themselves (no generated glue). */
typedef struct {
    uint16_t trap;
    const char *name;
    native_fn fn;
} raw_trap;
extern const raw_trap raw_traps[]; /* terminated by fn == NULL */

/* Error codes. */
enum {
    noErr = 0,
    paramErr = -50,
    memROZErr = -99,
    memFullErr = -108,
    nilHandleErr = -109,
    memWZErr = -111,
    memPurErr = -112,
    memLockedErr = -117,
    resNotFound = -192,
    resFNotFound = -193,
    addResFailed = -194,
    rmvResFailed = -196,
    resAttrErr = -198,
    mapReadErr = -199,
    fnfErr = -43,
    ioErr = -36,
    gestaltUnknownErr = -5550,
};

static inline void set_mem_err(int16_t e) { wr16(LM_MemErr, (uint16_t)e); }
/* ResErr, and the application's ResErrProc (if any) told of an error. */
void res_err_proc(int16_t e);
static inline void set_res_err(int16_t e)
{
    wr16(LM_ResErr, (uint16_t)e);
    if (e && rd32(LM_ResErrProc))
        res_err_proc(e);
}

/* ---- Memory Manager internals ---- */

/* Set up a zone from start to limit. */
void mm_init_zone(gaddr zone, gaddr limit, uint16_t more_masters);
void mm_clear_free(gaddr zone); /* a zone's free blocks zeroed */
/* Make the application zone growable up to max_limit. */
void mm_set_appl_growth(gaddr max_limit);
/* The heap's share of the program's partition, which MaxApplZone grows
 * the application zone to (0: all it can grow into). */
void mm_set_appl_heap_size(uint32_t size);
uint32_t mm_appl_heap_size(void);
/* Allocate in a specific zone. */
gaddr mm_new_handle_in(gaddr zone, uint32_t size, bool clear);
gaddr mm_new_ptr_in(gaddr zone, uint32_t size, bool clear);
int16_t mm_move_handle(gaddr h, bool high); /* MoveHHi, or MoveHLow */
/* The heap watch (heapwatch.c, BLUEBOX_HEAPWATCH): the program's stores
 * into the heaps' structure stopped at the instruction.  The Memory
 * Manager marks the words it keeps that structure in; a store into a
 * marked word is looked up (mm_watch_classify) and judged once made. */
/* Location 0 points into zeros NIL_TARGET_SIZE bytes either side of it,
 * out of every heap (machine.c), where writes through a nil handle land. */
enum { NIL_TARGET_SIZE = 0x4000 };
extern bool g_heapwatch;
void heapwatch_reset(void);         /* machine_boot, before the heaps */
void heapwatch_install(void);       /* after the display sets the store watch */
void heapwatch_after_restore(void); /* a snapshot put back */
void heapwatch_settle(void);        /* the last store judged (a Toolbox call's way in) */
void heapwatch_store(gaddr a, uint32_t len);
void heapwatch_mark(gaddr lo, gaddr hi);
void heapwatch_unmark(gaddr lo, gaddr hi);
void heapwatch_call(const char *name); /* the Toolbox call being made */
/* Above 0 while the Memory Manager writes the heaps' structure itself. */
extern int g_mm_own;
/* What a store reaches: a block's header (prev the block before, and
 * prev_end where its data ends), the zone header's bkLim or hFstFree, a
 * relocatable block's master pointer, a free one, an empty one, or a
 * block's unused tail (prev_end where its data ends); mask the store's
 * bytes that are that. */
enum { MMW_NONE, MMW_HEADER, MMW_ZONE, MMW_MASTER, MMW_FREE_MASTER, MMW_EMPTY_MASTER, MMW_TAIL };
typedef struct {
    int kind;
    uint8_t mask;
    bool prev_use;
    gaddr zone, block, prev, prev_end;
} mm_watch_hit;
void mm_watch_classify(gaddr a, uint32_t len, mm_watch_hit *h);
bool mm_watch_master_ok(gaddr b, gaddr mp);
void mm_watch_name_block(gaddr b, char *out, size_t n);
void mm_watch_code_of(gaddr pc, char *out, size_t n);
void mm_watch_mark_all(void);
/* After a heap check found damage: " (try bluebox set ... grace-area N)"
 * when a grace area may help, else "". */
const char *mm_damage_hint(void);
void mm_app_name(char *out, size_t n);
/* Cap on memory sizes reported to apps (FreeMem, MaxBlock ...). */
extern uint32_t g_mem_report_cap;
uint32_t mm_machine_room(uint32_t ram);
/* Check that the zone's blocks tile it correctly; returns false and logs on damage. */
bool mm_check_zone(gaddr zone);
/* A zone's blocks, for the debugger: use 0 free, 1 nonrelocatable, 2
 * relocatable; state the handle's lock $80, purge $40 and resource $20
 * bits; mp a relocatable block's master pointer; damaged: its size is
 * wrong, and the walk ends.  *b is 0 for the first, then the next. */
typedef struct {
    gaddr addr, data, mp;
    uint32_t psize, lsize, header;
    uint8_t state, sizec;
    int use;
    bool damaged;
} mm_block;
bool mm_zone_block(gaddr z, gaddr *b, mm_block *out);
gaddr mm_zone_limit(gaddr z);
gaddr mm_block_end(gaddr addr);
/* A resource's type, ID, name (C, MacRoman) and file's reference number
 * from its handle, without touching ResErr; false if h is none. */
bool rsrc_info_of(gaddr h, uint32_t *type, int16_t *id, char *name, size_t n, int16_t *refnum);
/* BLUEBOX_HEAPCHECK: the zones checked after a Toolbox call; false if damaged. */
bool mm_debug_after_call(const char *name);
/* BLUEBOX_HEAPCHECK=1: the zones checked before a call too; false if the
 * code run since the last check damaged them. */
bool mm_debug_before_call(const char *name);
/* Whether any of the checks around a Toolbox call is on (these two,
 * codecheck.c's below, the heap watch, BLUEBOX_WATCH_CALLS, the
 * allocation trace, the screen's dirty verification): with none, as in an
 * ordinary run, the dispatchers skip them and don't name the call for
 * them.  Cheap; worked out again when a setting changes
 * (mm_call_checks_changed) and after a restore. */
bool mm_call_checks_on(void);
void mm_call_checks_changed(void);
/* Blue Box's scratch zone (memmgr.c): a block Blue Box takes for itself
 * inside a Toolbox call and disposes of (DisposePtr, DisposeHandle) before
 * the call returns, kept out of the program's zone; from the system heap,
 * or else the current zone, when the scratch zone has no room. */
gaddr mm_scratch_ptr(int32_t size, bool clear);
gaddr mm_scratch_handle(int32_t size, bool clear);
gaddr mm_scratch_zone(void); /* 0 until first used */
/* A block for the PowerPC C library's malloc: from the rover, not as low
 * as it goes (its pool kept freed blocks from being handed out at once). */
gaddr mm_new_ptr_pool(int32_t size, bool clear);
/* BLUEBOX_ALLOCTRACE (alloctrace.c): Blue Box's allocations inside a
 * program's Toolbox calls, and whether each is disposed of before its
 * call returns. */
void alloctrace_enter(const char *name);
void alloctrace_leave(const char *name);
void alloctrace_alloc(gaddr addr, uint32_t size, char kind);
void alloctrace_free(gaddr addr);
bool alloctrace_on(void);
/* BLUEBOX_CODECHECK (codecheck.c): code loaded at base kept for comparing
 * after Toolbox calls (what names it in the report), forgotten when it is
 * unloaded or the next program launches; false after a call when some of
 * it has changed. */
void code_check_add(gaddr base, uint32_t size, const char *what);
void code_check_remove(gaddr base);
bool code_check_after_call(const char *name);
bool code_check_before_call(const char *name);
void code_check_reset(void);
bool code_check_on(void);
/* The menu bar for the menu walker (menu.c, dialogs.c, walker.c). */
int menu_bar_count(void);
int16_t menu_bar_id(int i);
bool menu_bar_item(int i, int n, char *text, size_t size, bool *enabled, bool *submenu);
int menu_bar_item_key(int i, int n);
gaddr dialog_in_front(void);
uint32_t dialog_signature(gaddr d);
bool dialog_modal(gaddr d);
int dialog_button(gaddr d, int n, char *title, size_t size, int *x, int *y);
int dialog_empty_field(gaddr d, bool *active);
int dialog_fields(gaddr d);
int dialog_field_item(gaddr d, int k);
int dialog_field_length(gaddr d, int n);
size_t dialog_text(gaddr d, char *out, size_t cap);
void dialog_describe(gaddr d, bool hide_fields);
size_t dialog_field_label(gaddr d, int n, char *out, size_t cap);
gaddr te_field_in(gaddr port); /* the TextEdit record typing goes into in a port, or 0 (te.c) */
/* The standard dialog filter: Return and Enter press the default button,
 * Escape and Command-period the cancel button (dialogs.c). */
bool dialog_std_filter(gaddr d, gaddr evt, gaddr itemp);
int window_button(gaddr w, int n, char *title, size_t size, int *x, int *y); /* controls.c */
bool ctl_push_button(gaddr ch, bool custom);
void walker_idle(uint64_t now);
void walker_slice(uint64_t icount);
uint64_t walker_next_in(void); /* ns to the walk's next step; 0: due, or no walk */
bool walker_walking(void);     /* a menu or screen walk is going on */
void walker_note_drawn(gaddr port, int top, int left, int bottom, int right); /* a picture drawn into a port */
/* For the screen walk: a rectangle a point was tested against (PtInRect,
 * PtInRgn's box, with a point inside it to click), text drawn, and a
 * Toolbox call's site (new code run). */
void walker_note_hit(gaddr port, int top, int left, int bottom, int right, int x, int y, uint32_t pt);
void walker_note_text(gaddr port, int top, int left, int bottom, int right, const uint8_t *text, int len);
void walker_note_call(uint32_t pc, uint32_t what);
/* A program waiting by spinning, the host asleep meanwhile (idle.c): a
 * Toolbox call made (a trap, a PowerPC import), an empty poll (true if the
 * host slept in it), something done that is not waiting, the end of an
 * emulation slice, and interrupt-time work around guest code. */
void idle_trap(uint16_t op, bool by_selector); /* by_selector: idle_selector names the routine */
void idle_native(uint32_t index, const char *name);
void idle_selector(const char *name); /* a dispatcher's routine */
bool idle_poll(void);
void idle_work(void);
void idle_wrote(gaddr a, uint32_t len); /* a quiet call's answer, written into the program's memory */
void idle_wrote_handle(gaddr h);        /* ... into a handle (a region) */
void idle_after_restore(void); /* the machine put back from a snapshot */
/* Tables the pumps look through at every SystemTask, TickCount and event
 * call (Time Manager, sound, Open Transport ...) are scanned only up to the
 * last slot that may be in use.  The bound is host state, a hint: it is
 * raised whenever a slot is taken (scan_top_use), lowered past slots found
 * empty (scan_top_trim), and forgotten (the whole table again) when a
 * snapshot is put back (g_restore_epoch, bumped by hibernate.c). */
extern unsigned g_restore_epoch;
typedef struct {
    unsigned epoch; /* g_restore_epoch + 1 when top is known */
    int top;
} scan_top;
static inline int scan_top_of(scan_top *t, int max)
{
    if (t->epoch != g_restore_epoch + 1) {
        t->epoch = g_restore_epoch + 1;
        t->top = max;
    }
    return t->top;
}
static inline void scan_top_use(scan_top *t, int slot, int max)
{
    if (slot >= scan_top_of(t, max))
        t->top = slot + 1;
}
static inline void scan_top_trim(scan_top *t, int top) { t->top = top; }
/* Tests: an iteration's stores as the watch records them, hashed (idle.c). */
uint64_t idle_test_store_pattern(const gaddr *addrs, const uint8_t *ops, int n, int reps);
uint64_t mm_heap_fingerprint(void);     /* the zones' shape, for idle.c (memmgr.c) */
void idle_slice(void);
void idle_interrupt_enter(void);
bool idle_in_interrupt(void); /* interrupt-time work going on (a task, a callback) */
bool idle_slept(void);        /* the last poll found the program waiting, and slept */
/* Frame pacing (pace.c): a poll the program's loop may end a frame at
 * (PACE_INPUT: GetKeys, Button, GetMouse ...; PACE_EVENT: the Event
 * Manager's; PACE_PRESENT: a swap of buffers), where it waits for the next
 * refresh once a second frame is done in this one; the screen drawn on
 * (into a port, a destination's pixels at base, the program's own stores). */
enum { PACE_INPUT = 1, PACE_EVENT = 2, PACE_PRESENT = 3 };
void pace_poll(int rank);
void pace_port(gaddr port);
void pace_dest(gaddr base);
void pace_drew(void);
/* A 3D frame (drawn by the GPU: an OpenGL swap, a QuickDraw 3D view's or
 * a RAVE context's end of frame) put on the screen at base (0: the
 * screen), `key` its drawable: on the instruction clock a second one from
 * it within a tick waits for the next (pace.c). */
void pace_gpu_frame(uintptr_t key, gaddr base);
void pace_reset(void);
void display_pace_watch(void);       /* the program's next store into the screen told to pace.c */
uint64_t machine_pace_wait(uint64_t ns); /* the machine's thread waits up to ns of real time, or for input */
uint64_t machine_pace_wait_vsync(uint64_t seq); /* ... or until the display's refresh seq has read the screen */
uint32_t ev_press_serial(void);      /* keys and mouse buttons pressed or let go so far */
/* 3D frames for the screen shown a frame late, not waited for on the GPU
 * (lateframe.c): whether a frame may wait; one queued (the one before
 * already shown); every one waiting shown now (a screenshot, a snapshot,
 * the screen wanted as it is); a poll of the program's loop (pace.h's
 * ranks), where an idle program's is shown; the program reading pixels at
 * base (shown first if base is the screen's); how many were queued, all
 * shown at once, and shown at an idle poll. */
bool late_frames_on(void);
void late_frame_next(void); /* the one waiting shown, as the next is queued */
void late_frame_queued(void);
void late_frame_shown(void); /* one shown on the GPU, not read back (r3d_end_shown) */
void late_frames_finish(void);
void late_frames_poll(int rank);
void late_frames_reading(gaddr base);
void late_frames_port(gaddr port); /* QuickDraw about to draw through port (the screen's: shown first) */
void late_frames_counts(uint64_t *queued, uint64_t *finished, uint64_t *idle);
void late_frames_reset(void); /* a new machine: the ones waiting let go of, unshown */
void display_late_watch(void);   /* the program's next store into the screen: late_frames_finish first */
void display_late_unwatch(void); /* ... no longer */
bool qd_on_screen(gaddr base); /* base is in the screen's pixels */
void idle_interrupt_leave(void);
void idle_reset(void);
void walker_note_cursor(gaddr data); /* a cursor set: its image */
void walker_note_shape(gaddr port, int top, int left, int bottom, int right); /* a round rectangle: a button */

/* ---- Resource Manager internals ---- */

void rm_init(void);
/* Write every changed resource file (at ExitToShell). */
void rm_update_all(void);
/* Open a host file's resource fork as a resource file; returns refnum or -1. */
int16_t rm_open_host_file(const char *path, const uint8_t *fork, uint32_t len, bool read_only);
/* If h is the map handle of an open resource file, close that file (keeping
 * the resource chain consistent) and return true.  DisposeHandle calls this
 * so a program that frees a stale handle landing on a map does not brick the
 * Resource Manager. */
bool rm_close_if_map_handle(gaddr h);
/* A program writing its own file, which the launch opened read-only: an
 * AppleScript applet saving its script as it quits.  Its changed
 * resources written as UpdateResFile writes them, when the File Manager
 * would let the file be written; wPrErr (a locked disk), fLckdErr (the
 * file is locked: the host's immutable flag, the Finder's lock), permErr
 * (the host file is read-only) or the write's error otherwise. */
int16_t rm_write_own_file(int16_t rn);
/* Make an open resource file the System file. */
void rm_set_system(int16_t rn);
/* Register an empty resource map to act as the System file. */
int16_t rm_open_empty_system(void);

/* ---- Segment Loader ---- */

/* Load CODE 0, build the A5 world and jump table; returns entry point or 0. */
/* Start another classic application (the host's launcher); false if
 * there is none or it failed. */
bool process_launch(const char *app, const char *const *docs, int ndocs);
int process_restart_finders(void); /* after a restart: the Finders quit, started again */
bool process_is_finder(uint32_t hi, uint32_t lo); /* the Finder's serial number */
void process_finder_quit(void); /* the Finder told to quit: no longer listed */
void process_reset(void); /* the Process Manager's list (process.c): a fresh machine */
/* Another Blue Box run this program told to quit: it goes on, but this
 * program no longer sees it (GetNextProcess, events to it). */
void process_other_run_quit(int pid);
bool process_other_run_quit_by_us(int pid);
bool process_is_us(uint32_t hi, uint32_t lo); /* this run's serial number or kCurrentProcess */
uint32_t process_our_psn(void);               /* this run's serial number (its low long) */
/* A run this one launched, waited for until it listens for events (true)
 * or ends; false at once for any other process. */
bool process_await_launched(int pid);
bool process_launched_by_us(int pid); /* a run LaunchApplication started here */
/* Memory between runs (process.c): this run's partition and use, told to
 * the others at event calls; theirs, as told; a process's for $75. */
void process_own_memory(uint32_t *partition, uint32_t *used);
uint32_t mm_appl_zone_extent(void); /* the application zone as it stands (memmgr.c) */
uint32_t mm_appl_zone_used(void);   /* and what of it is in use */
void process_memory_poll(void);
uint32_t process_other_partitions(void);
void process_memory_forget(void); /* the folder of runs changed */
int16_t process_memory_use(gaddr psn, uint32_t *partition, uint32_t *used, uint32_t unused);
/* A control message from another run's Process Manager (aem_remote.c):
 * 'actv' this run comes forward, 'quit' it is asked to quit, 'hide' and
 * 'show' its windows; arg the sender's process ID. */
int16_t process_control(uint32_t command, int arg);
/* The shared system heap (sharedheap.c). */
bool sharedheap_on(void);
bool sharedheap_contains(gaddr a);
void sharedheap_lock(void);
void sharedheap_unlock(void);
/* Translations of code other runs changed there dropped (sharedheap.c). */
void sharedheap_poll(void);
void sharedheap_reset(void);
void sharedheap_before_restore(void); /* a save point put back: the run stops sharing */
gaddr sharedheap_new_ptr(uint32_t size, bool clear);
gaddr sharedheap_new_handle(uint32_t size, bool clear);
bool sharedheap_for_program_trap(uint16_t trap);
void sharedheap_publish_gestalt(uint32_t selector, uint32_t value, bool proc);
bool sharedheap_gestalt(uint32_t selector, uint32_t *value, bool *proc);
/* The shared zone, 0 when this run does not share its system heap: for
 * ASLM, whose libraries loaded there have one address in every sharing run. */
gaddr shared_heap_zone(void);
void mm_add_subzone(gaddr z);
struct ppc_cpu;
void (*sharedheap_export_fn(const char *name))(struct ppc_cpu *); /* InterfaceLib's NewPtrSys, NewPtrSysClear */
/* The Application menu's processes (names, Pascal strings), *front the
 * front one's position (1 on); and an item of the menu chosen. */
int process_app_menu(uint8_t names[][32], int max, int *front);
void process_app_menu_choose(int item);
int16_t process_name(gaddr psn, uint8_t *name);
/* Send one to a run: its result, or procNotFound if it is not there. */
int16_t aem_remote_control(int pid, uint32_t sig, uint32_t command, int arg);
bool process_open_url(const char *url);
/* Internet Config's ICLaunchURL: the URL in data[a..b) (all len bytes when
 * the selection is empty) opened by the host; an Internet Config error. */
int16_t ic_launch_url(gaddr data, int32_t len, int32_t a, int32_t b);
/* Internet Config's preferences (components.c), for both CPUs. */
void ic_make_file(void); /* ICFindConfigFile: the Internet Preferences file, made when missing */
/* Internet Config's mappings, URLs and configuration (vam.c), for both its
 * PowerPC calls and its component's selectors. */
int16_t ic_map_count(gaddr entries, gaddr count);
int16_t ic_map_get_ind(gaddr entries, int32_t index, gaddr pos, gaddr entry);
int16_t ic_map_get(gaddr entries, int32_t pos, gaddr entry);
int16_t ic_map_set(gaddr entries, int32_t pos, gaddr entry);
int16_t ic_map_delete(gaddr entries, int32_t pos);
int16_t ic_map_add(gaddr entries, gaddr entry);
int16_t ic_map_entries_filename(gaddr entries, gaddr name, gaddr entry);
int16_t ic_map_entries_type_creator(gaddr entries, uint32_t type, uint32_t creator, gaddr name, gaddr entry);
int16_t ic_map_filename(gaddr name, gaddr entry);
int16_t ic_map_type_creator(uint32_t type, uint32_t creator, gaddr name, gaddr entry);
int16_t ic_parse_url(gaddr hint, gaddr data, int32_t len, gaddr sel_start, gaddr sel_end, gaddr url);
int16_t ic_get_config_ref(gaddr ref);
int16_t ic_set_config_ref(gaddr ref);
int16_t ic_edit_preferences(void);
gaddr components_open_default(uint32_t type, uint32_t subtype);
int16_t ic_get_pref(gaddr key, gaddr attr, gaddr buf, gaddr size);
int16_t ic_get_pref_handle(gaddr key, gaddr attr, gaddr out, gaddr h);
int16_t ic_set_pref(gaddr key, gaddr buf, int32_t len);
int16_t ic_delete_pref(gaddr key);
int16_t ic_get_ind_pref(int32_t index, gaddr key);
int32_t ic_count_prefs(void);
uint32_t ic_get_seed(void);
uint32_t seg_launch(int16_t app_refnum, uint32_t *a5_out, char *err, size_t errlen);
/* Whether a block holds a loaded segment (a jump table entry jumps into it). */
uint32_t seg_jump_table(gaddr *at);
bool seg_loaded_at(gaddr start, uint32_t size);

/* ---- ColorSync ---- */

/* The profiles programs chose forgotten (colorsync.c). */
void colorsync_reset(void);

/* ---- Gestalt ---- */

void gestalt_init(void);
uint32_t gestalt_value(uint32_t selector, uint32_t fallback);

/* Standard File's host panels (stdfile.c), for Navigation Services too:
 * a request answered with a host path, and a filter of its own for the
 * files an open panel offers (true hides; NULL for none). */
bool stdfile_request(machine_file_request *rq, char *path, size_t pathsize);
/* A Standard File call for the classic dialog (stdfile_classic.c). */
typedef struct {
    bool save, old;             /* Put; the original forms (SFGetFile, SFPPutFile ...) */
    int16_t dlgid;              /* the program's DLOG, or 0 for the standard one */
    uint32_t where;             /* top-left, or (-1, -1) centred */
    gaddr prompt, default_name; /* Put's Pascal strings */
    gaddr file_filter;          /* Get's FileFilterProc (YD in System 7's forms) */
    int16_t ntypes;
    gaddr types;
    gaddr hook, filter_proc, active_list, activate_proc, data; /* data: yourDataPtr */
    gaddr reply;                /* StandardFileReply, or SFReply for the original forms */
} stdfile_call;
/* Run it: 1 with the host path chosen (replacing set for a file there
 * already), 0 cancelled, -1 if the dialog could not be made; abandoned
 * for a drain (the call is made again after resuming). */
int stdfile_classic(const stdfile_call *call, char *path, size_t pathsize, bool *replacing, bool *abandoned);
bool stdfile_host_panel(void);  /* a person is shown the host's panel */
bool stdfile_answers(void);     /* a script answers file dialogs (--file-answer) */
bool stdfile_walk_save(gaddr default_name, char *path, size_t pathsize);
void utf8_from_pstr(gaddr p, char *out, size_t outsize);
/* BLUEBOX_SCRIPT_ANSWERS's next answer, taken (as_osax.c). */
bool as_script_answer(char *out, size_t size);
bool stdfile_save_with_popup(const char *prompt, const char *default_name, const char *label, const char *choices,
                             int *choice, char *path, size_t pathsize);
void stdfile_set_filter(bool (*fn)(const char *path));

/* ---- File Manager ---- */

/* An FSSpec for a host path (the file need not exist). */
void fm_spec_for_path(const char *path, gaddr spec);
/* Host path for a (vRefNum, dirID, name) triple. */
bool fm_host_path(int16_t vref, int32_t dirid, gaddr name, bool hfs, char *out, size_t outsize);
/* Whether a host file exists for the Mac: its data fork, or only its
 * AppleDouble sidecar (a file with an empty data fork). */
bool fm_host_exists(const char *path);
/* System 6's Desktop file for a volume's root (path), made from its
 * applications' bundles when the host has none: a resource fork (malloc'd). */
bool fm_desktop_file(const char *path, uint8_t **fork, size_t *len);
bool fm_library_file(const char *path, uint8_t **fork, size_t *len);
/* The chosen printer's driver file, made when it isn't there (print.c). */
bool print_driver_path(const char *path);
bool print_driver_elsewhere(const char *path, char *out, size_t size); /* the System Folder's, in Extensions */
bool print_driver_file(const char *path, uint8_t **fork, size_t *len);
/* Classic file type of a host file (0 if unknown). */
uint32_t fm_type_of_path(const char *path);
bool fm_type_runs_alone(uint32_t type); /* opened, a run of its own: APPL, APPC, appe, cdev */
/* The application (host path) that opens a document: one with the
 * document's creator, on the disk or in a granted folder. */
bool fm_app_for_document(const char *doc, char *app, size_t appsize);
bool fm_appl_at(int i, char *path, size_t pathsize, uint32_t *creator);
int16_t fm_read_data(const char *host, uint8_t **out, size_t *len);
int16_t fm_write_data(const char *host, const uint8_t *data, size_t len);
/* The application with a creator, found the same way. */
bool fm_app_for_creator(uint32_t creator, char *app, size_t appsize);
/* The System Folder's working directory refnum. */
int16_t fm_system_vref(void);
/* A folder's standard folder type ('macs', 'ctrl' ...), or 0. */
uint32_t fm_standard_folder_type(int16_t vref, int32_t dirid);
/* A special folder's icon type, by where it is (0 for another folder), and
 * the icon type of one of Mac OS 8.1's Finder's folder kinds (iconservices.c). */
uint32_t iconservices_folder_icon_type(int16_t vref, int32_t dirid);
uint32_t iconservices_finder_kind_icon(uint32_t kind);
/* The process a layer belongs to (vam.c): false for none. */
bool layer_process(gaddr layer, gaddr psn);
/* The guest FCB table: an access path opened, closed, or resized. */
void fm_fcb_record(int16_t rn, const char *path, bool rsrc, bool write, uint32_t eof, uint32_t pos);
void fm_fcb_forget(int16_t rn);
/* Forget the guest tables (at boot, before memory is reused). */
void fm_reset(void);
void fm_fcb_eof(int16_t rn, uint32_t eof);
/* Mac full path (MacRoman) of a host path; returns its length, 0 if too long. */
size_t fm_mac_path_of_host(const char *host, uint8_t *out, size_t outsize);
/* Host path of a Mac full path. */
bool fm_host_of_mac_path(const uint8_t *mac, size_t n, char *out, size_t outsize);

/* ---- String comparison (register traps) ---- */

void raw_CmpString(cpu68k *c, uint16_t tw);
void raw_FP68K(cpu68k *c, uint16_t tw);
void raw_Fix2X(cpu68k *c, uint16_t tw);
void raw_Frac2X(cpu68k *c, uint16_t tw);
void raw_Microseconds(cpu68k *c, uint16_t tw);
void raw_GetVideoDefault(cpu68k *c, uint16_t tw);
void raw_ResourceStub(cpu68k *c, uint16_t tw);
void raw_Elems68K(cpu68k *c, uint16_t tw);
void sane_reset(void);
/* Time Manager and VBL tasks due now (interrupt time). */
void time_pump(void);
/* An asynchronous call's completion routine, at the next interrupt pump. */
void io_complete_later(gaddr pb, int16_t result);
void io_complete_soon(gaddr pb, int16_t result); /* before the call returns, unless in a completion */
/* A request its driver keeps in its DCE's queue: the one finished is the
 * queue's head when the completion runs (timemgr.c). */
void io_complete_later_queued(gaddr dce, gaddr pb, int16_t result);
void io_complete_queued_now(gaddr dce, gaddr pb, int16_t result); /* KillIO's */
bool time_busy(void);  /* a Time Manager or VBL task waiting */
bool sound_busy(void); /* a sound channel open */
bool time_vbl_tasks(void); /* a VBL task installed */
uint64_t time_next_due(void); /* the next Time Manager task's time (machine ns), 0 if none */
bool sound_active(void);   /* a sound channel playing, or with commands waiting */
/* Up to ns: how long the machine's thread may sleep before interrupt-time
 * work is due (a Time Manager task, the next tick for VBL tasks, sound
 * playing), at least a millisecond. */
uint64_t machine_work_due_in(uint64_t ns);
/* Whether something must be served every few ms while the program waits:
 * sound or speech playing, completions due, a network, serial or MIDI
 * connection open, a VIA timer running (machine.c, from these). */
bool machine_service_soon(void);
bool time_io_pending(void);
bool mactcp_in_flight(void);
bool serial_in_flight(void);
bool cm_in_flight(void);
bool appletalk_in_flight(void);
bool ppc_toolbox_in_flight(void);
bool os9svc_in_flight(void);
bool ot_tasks_in_flight(void);
bool opentransport_in_flight(void);
bool midi_in_flight(void);
bool qt_callbacks_in_flight(void);
bool hw_in_flight(void);
void adb_install(void); /* the ADB Manager's ADBOp, at boot */
void adb_pump(void);    /* the mouse to a program's service routine, at interrupt time */
/* Let the application see and change a host file (and its neighbours) or,
 * with tree, a folder and its contents (filemgr.c). */
void fm_grant(const char *path, bool tree);
bool fm_refnum_host_path(int16_t refnum, char *out, size_t outsize);
bool fm_last_data_fork(char *out, size_t outsize); /* the data fork opened last */
/* AppleShare volumes mirrored into cache folders (appleshare.c): a folder
 * filled from the server before it is looked into, and changes sent back. */
void as_ensure_dir(const char *host_dir);
bool as_ensure_file(const char *path); /* a placeholder's forks fetched before they are read; false: gone from the server */
void as_file_changed(const char *path);
void as_dir_created(const char *path);
void as_deleted(const char *path);
void as_moved(const char *from, const char *to);
void as_idle(void); /* at event calls: idle sessions kept open, the server's notices taken */
/* Kept current (appleshare.c): a folder a program enumerates is listed
 * again when its listing is a few seconds old (or the volume changed),
 * the difference merged into the cache; a name not found, an ID used,
 * the same for the folder it is (or was) in. */
void as_refresh_dir(const char *host_dir);
void as_refresh_parent(const char *path);
/* A whole-volume catalog search (PBCatSearch) by name on an AppleShare
 * volume: the matches are found by the server's FPCatSearch, brought into
 * the cache and their host paths returned in *paths (malloc'd, each
 * malloc'd; the caller frees them), so the File Manager need not walk and
 * list every folder.  False when the server cannot search (the caller
 * lists folders as before). */
bool as_catsearch(const char *root, const uint8_t *name, int namelen, bool partial, char ***paths, int *count);
/* Before the host's file panels, which list the cache folders themselves:
 * every folder listed again that is out of date. */
void appleshare_refresh_all(void);
/* The volumes' dates and the servers' notices looked at now (as_idle does
 * every few seconds with a host; tests). */
void appleshare_check_volumes(void);
/* Changes underneath the File Manager, made by the AppleShare mirror
 * (filemgr.c): an object moved or renamed keeps its directory ID or file
 * number, as do its open forks and working directories and the catalog's
 * records; one deleted loses them; whether anything at or under a path
 * is open; the volume's modification date moved on. */
void fm_host_moved(const char *from, const char *to);
void fm_host_deleted(const char *path);
bool fm_path_in_use(const char *path);
void fm_volume_touched(const char *root);
bool as_is_share_path(const char *path);
/* Standard File's Eject: is the volume one a disk leaves (a mounted disk
 * image, CD or floppy; not the startup disk or an AppleShare volume), and
 * put it away as the Finder's Eject does (the error, if it stays). */
bool fm_volume_ejectable(int16_t vref);
int16_t fm_eject_volume(int16_t vref);
bool appleshare_mount_now(const char *spec, char *err, size_t errlen); /* mounted while the program runs */
int16_t fm_mount_folder_now(const char *root, const char *name, int16_t *drive); /* a folder as a volume, now */
void notify_host(int id, const char *text); /* a host notification of ours (notify.c) */
/* Components of our own (components.c). */
uint32_t components_register_native(uint32_t type, uint32_t subtype, uint32_t manufacturer, gaddr entry);
uint32_t components_register_native_flags(uint32_t type, uint32_t subtype, uint32_t manufacturer, uint32_t flags,
                                          gaddr entry);
/* AppleScript's components and the applet shell (osa.c), each run. */
void osa_register(void);
uint32_t components_open(uint32_t component);
void components_set_storage(uint32_t ci, gaddr storage);
void components_close(uint32_t ci);
/* Components of ours in C (QuickTime's): fn gets the instance and the
 * ComponentParameters record; the result is the call's. */
typedef int32_t (*component_c_fn)(uint32_t ci, gaddr params, void *cookie);
uint32_t components_register_c(uint32_t type, uint32_t subtype, uint32_t manufacturer, uint32_t flags,
                               const char *name, const char *info, component_c_fn fn, void *cookie);
int32_t components_call(uint32_t ci, gaddr params);
uint32_t components_component_of(uint32_t ci);
bool components_describe(uint32_t cid, uint32_t *type, uint32_t *subtype, uint32_t *manufacturer);
bool components_name(uint32_t cid, char *out, size_t n);
int16_t components_resfile(uint32_t cid);
uint32_t components_find_next(uint32_t after, uint32_t type, uint32_t subtype, uint32_t manufacturer);
uint32_t components_open_component(uint32_t cid, int16_t *err);
uint32_t components_flags(uint32_t cid);
bool components_path(uint32_t cid, char *out, size_t n);
int components_register_file(int16_t rn, uint32_t type);
/* The Translation Manager (translation.c): a new run; Standard File's
 * types with those translators make into them, and a chosen document
 * translated for them; an Open Documents event's documents translated for
 * this program; a document whose application is missing translated for
 * one there is (host paths). */
void translation_reset(void);
int xlat_extend_types(const uint32_t *types, int ntypes, uint32_t *out, int max);
bool xlat_open_chosen(const char *path, const uint32_t *types, int ntypes, char *out, size_t outsize);
void xlat_open_event(gaddr evt);
int16_t xlat_open_without_app(const char *doc_path, char *app, size_t appsize, char *out, size_t outsize);
bool xlat_launch_document(const char *path, char *out, size_t outsize);
int16_t xlat_convert_document(const char *doc_path, const char *converter_path, char *made, size_t madesize);
void qt_components_reset(void);
void qt_callbacks_periodic(void); /* QuickTime's interrupt-time callbacks (qt_callbacks.c) */
void components_reset(void);
void quicktime_reset(void);
/* Mouse button and location into low memory (events.c). */
void events_sync_lowmem(void);
void fm_flush_dirty(void); /* open forks written out (filemgr.c) */
int16_t fm_flush_disks(void); /* and the disks on programs' drives, through their drivers */
/* The mouse and modifiers now (events.c); the window under a global point (wm.c). */
bool ev_still_down(void);
/* The mouse-down being handled is a step of the host's scroll wheel: a
 * click in a scroll arrow that tracking takes as one step. */
bool ev_wheel_click(void);
bool ctl_wheel_arrow(int x, int y, bool vertical, bool back, int *ax, int *ay);
uint32_t ev_mouse_global(void);
/* Mouse presses since boot, counted so a quick click is never missed (events.c). */
uint32_t ev_press_count(void);
uint16_t ev_modifiers(void);
void ev_wait_tick(void);
/* Headless, n pixels' worth of QuickDraw time passes (machine.c). */
void machine_charge_pixels(uint64_t n);
/* The same for drawing a 68000 would take the given cycles over (a
 * transfer's, costed by its rows and words). */
void machine_charge_drawing(uint64_t pixels, uint64_t cycles);
/* Headless, the time a Toolbox call's own work took on a Mac passes
 * (MakeITable's search of its cells), as the pixels' does. */
void machine_charge_work(uint64_t ns);
/* TickCount polled: headless, a tight loop of polls skips to the next tick. */
void machine_tick_polled(void);
gaddr wm_window_at(uint32_t p);
/* The Finder's desktop window (outside the window list; FindWindow answers inDesk there). */
gaddr wm_new_desk_window(void);
void wm_draw_desktop(gaddr global_rgn); /* the desktop pattern alone (DMDrawDesktopRegion) */
gaddr wm_desk_window(void);
/* A window of Blue Box's own standing for the screen (a full-screen
 * context's): its maker redraws it, with no update event (NULL: no more). */
void wm_set_self_drawn(gaddr w, void (*redraw)(gaddr w));
void wm_note_content_color(gaddr w, const uint16_t rgb[3]); /* erase it in its port's background */
void drag_reset(void); /* Drag Manager (drag.c): a fresh machine */
void qd_text_reset(void); /* QuickDraw's text (qd_text.c): a fresh machine */
void print_reset(void); /* Printing Manager (print.c) */
/* A print record's page setup in points, and one put in at a resolution
 * (the Carbon Printing Manager's page formats are print records too). */
void print_get_setup(gaddr p, machine_page_setup *ps);
void print_put_setup(gaddr p, const machine_page_setup *ps, int vres, int hres);
void carbonsvc_reset(void); /* CarbonLib's services (carbon_svc.c) */
void carbonrest_reset(void); /* CarbonLib's remaining managers (carbonrest.c) */
void icm_reset(void); /* Image Compression Manager (qt_icm.c) */
void gx_reset(void); /* QuickDraw GX (gx.c) */
/* The mouse's own motion for ADB packets (events.c). */
bool ev_take_motion(int *dh, int *dv, int limit);
bool ev_motion_pending(void);
/* All the mouse's own motion since boot, and its button (InputSprocket);
 * capture: the program is reading the motion, so the host captures it. */
void ev_mouse_raw(int32_t *h, int32_t *v, bool *down, bool capture);
/* After a Toolbox trap from the program, not a callback (display.c). */
void display_trap_done(void);
/* The window list changed: published again at the next display_trap_done. */
void display_windows_changed(void);
/* A pop-up menu's area while it is up (display.c), for rootless hosts. */
void display_set_transient(bool on, int16_t top, int16_t left, int16_t bottom, int16_t right);
/* A live window drag for the host (display.c): whether it shows one; the
 * window's offset so far; and the end, after MoveWindow, the windows
 * published at once with the drag gone, so the host goes straight from the
 * offset to the new position. */
bool display_live_window_drag(void);
void display_window_drag(gaddr w, int dh, int dv);
void display_window_drag_done(void);
/* A window move shown whole (wm_hold.c): what the windows show kept as
 * they are about to be covered by w's structure moved by dh, dv (shown:
 * w is on the screen already; wmhold_will_cover in qd_internal.h for any
 * area); a window gone; a live drag begun; the drop, before the move; how
 * far the window moved; after it (the hold then waits for the updates);
 * and the check at safe points.  display_hold_release lets the hold go
 * once the host has the windows as they are (display.c). */
void wmhold_will_cover_window(gaddr w, int dh, int dv, bool shown);
void wmhold_forget(gaddr w);
void wmhold_drag_begin(gaddr w);
void wmhold_drop(gaddr w);
void wmhold_moved(int dh, int dv);
void wmhold_settle(void);
/* A window shown, hidden, closed or sized: the presenters hold the screen
 * as it is now (before the frame is drawn and the content erased) until
 * the window and what the change uncovered have drawn again (wmhold_settle
 * after the repaint), so the open, close or grow shows whole with no flash
 * of the erased content between the erase and the update.  True if a hold
 * was begun (settle only then); not over a drag's or a dialog's hold, so a
 * call nested in another (ZoomWindow's SizeWindow) leaves the outer one. */
bool wmhold_reveal_begin(void);
void wmhold_poll(void);
void wmhold_reset(void);          /* a fresh machine (boot): the stores, settling and any hold forgotten */
void wmhold_before_restore(void); /* a save point put back: what was kept is forgotten */
int wmhold_stores_kept(void);     /* tests */
/* A dialog the host may show as its own alert, being shown: held off the
 * presenters (and the host's windows) until ModalDialog takes it or the
 * program goes on (an event call, a Delay, a few ticks); whether w is
 * held; the hold over.  wmhold_put_back (qd_internal.h) puts back what was
 * under a window that has gone. */
void wmhold_dialog_begin(gaddr w);
bool wmhold_dialog_held(gaddr w);
void wmhold_dialog_end(void);
void display_hold_release(void);
/* Rootless (wm_hold.c, qd_internal.h's wmhold_back_clip): a window's
 * drawing where others cover it over, its pixels kept (wmhold_back_end_of:
 * w going); w's update drawn; the windows' visRgns made again. */
void wmhold_back_end(void);
void wmhold_back_end_of(gaddr w);
void wmhold_update_done(gaddr w);
void wmhold_vis_changed(void);
/* A host shows the windows each by itself (display.c): a rootless host
 * (it shows live window drags) or machine_set_rootless_windows. */
bool display_rootless(void);
/* Between BeginUpdate and EndUpdate (wm.c). */
bool wm_in_update(void);
/* Scripted input (events.c): apply the steps due by `now`; the next one's time. */
void events_script_pump(uint64_t now);
uint64_t events_script_next_at(void);
bool events_script_pending(void); /* any scripted step still to come */
/* Bring Ticks up to host time. */
void machine_advance_ticks(void);
/* The machine's clock (ns): wall clock with a host, instructions without. */
uint64_t machine_time_ns(void);
/* The PowerPC Mac's 68k emulator's own instructions ($FExx, emulator68k.c):
 * installed at boot; the nanokernel's VMDispatch by itself (tests). */
void emulator68k_install(void);
uint32_t emulator_vm_dispatch(cpu68k *c, uint32_t sel, uint32_t a0, uint32_t a1);
void machine_skip_time(uint64_t ns);
/* A wait of ns on the wall clock: the host thread sleeps (headless, the
 * instruction count moves on meanwhile, for scripted input). */
void machine_sleep_ns(uint64_t ns);
void machine_set_time(uint32_t secs); /* SetDateTime: Time counts from secs */
uint32_t machine_clock_date(void);     /* the date by the machine's clock (Time); 0 before boot */
uint32_t machine_random(void);         /* the host's randomness, or headless the same each run */
int64_t machine_unix_now(void);        /* the date as time() has it: the host's, or headless the machine's */
bool events_host_attached(void);
/* A null event in a headless run: counts towards the instruction limit. */
void machine_idle(void);
void machine_idle_for(int32_t sleep); /* the same, the clock moving on no more than sleep ticks */
uint64_t machine_realtime_wait(uint64_t ns); /* headless --realtime: a window's wait, on the wall clock */
void machine_pass_time(uint64_t ns);         /* headless: the instruction clock moves on by ns */
unsigned machine_idle_answered(void); /* the wait for a headless alert's answer: no walk step; answers in a row */
void time_reset(void);
/* Layers and Open Transport's tasks (vam.c): a new run; the tasks due. */
void vam_reset(void);
void ot_tasks_pump(void);
/* The MIDI Manager (midi.c): packets and time base ports, run from time_pump. */
void midi_pump(void);
void midi_reset(void);
void raw_RelString(cpu68k *c, uint16_t tw);
void raw_AddDrive(cpu68k *c, uint16_t tw); /* vam.c */
void raw_UprString(cpu68k *c, uint16_t tw);
void raw_LowerText(cpu68k *c, uint16_t tw);
void raw_DrvrInstall(cpu68k *c, uint16_t tw);
int16_t driver_install(gaddr drvr, int16_t refnum); /* drivers.c */
void raw_ReadXPRam(cpu68k *c, uint16_t tw);
void raw_WriteXPRam(cpu68k *c, uint16_t tw);
void raw_SysError(cpu68k *c, uint16_t tw);
void raw_InitZone(cpu68k *c, uint16_t tw);
void raw_PostEvent(cpu68k *c, uint16_t tw);
void raw_CursorDeviceDispatch(cpu68k *c, uint16_t tw);
/* The Cursor Device Manager by selector, its arguments left to right (osutil.c). */
int16_t cursor_device(uint16_t sel, const uint32_t *args);
void cursor_devices_reset(void);
void raw_SlotManager(cpu68k *c, uint16_t tw);
/* The Slot Manager (slots.c): a selector on an SpBlock, as _SlotManager has them. */
int16_t slot_manager(uint16_t sel, gaddr spb);
void slots_reset(void);
void slots_screen_changed(void); /* the screen's size changed */
const char *wm_screen_fixed(void);
void wm_screen_resized(int old_w, int old_h);
void aem_display_notice(void);
int aem_app_handler_count(void);
int ppctb_open_ports(void); /* PPC Toolbox ports the program has open */
bool aem_handles_display_notice(void);
void machine_screen_request_poll(void);
void raw_MemoryDispatch(cpu68k *c, uint16_t tw);
/* Virtual memory's calls by _MemoryDispatch selector (driverservices.c);
 * *a0_out is A0 after. */
int16_t memory_dispatch(uint16_t sel, uint32_t a0, uint32_t a1, uint32_t *a0_out);
void raw_IdleUpdate(cpu68k *c, uint16_t tw);
void raw_Sleep(cpu68k *c, uint16_t tw); /* power.c: _Sleep and the sleep queue, $A08A */
void raw_ComponentDispatch(cpu68k *c, uint16_t tw);
void raw_CodeFragmentDispatch(cpu68k *c, uint16_t tw); /* cfm.c: the CFM for 68k code on a Power Mac */
void cfm_install_68k_trap(void); /* _CodeFragmentDispatch there, as on a Power Mac */
/* A MacRoman character's comparison key. */
int mac_char_key(uint8_t c, bool case_sens, bool ignore_marks);
void intl_convert_text(gaddr text, int32_t len, bool upper, bool strip);
uint8_t *intl_itl2(uint32_t *lenp);
int16_t intl_weak_order(gaddr a, int16_t la, gaddr b, int16_t lb);
/* Default US 'itl0' and 'itl1' resources. */

/* ---- Notification Manager ---- */

void notify_pump(void);
void notify_reset(void);
/* A save point put back: the notices the host shows that came after it
 * withdrawn, the save point's requests shown (notify.c). */
void notify_after_savepoint_restore(void);
void icons_reset(void); /* the Icon Utilities' labels and caches (icons.c) */
void sm_note_kchr_cache(void); /* ExpandMem's emKeyCache: the keyboard layout's copy (scriptmgr.c) */
void finder_reset(void); /* the Finder's Process Manager calls (finder.c) */
void finder_ppc_reset(void); /* the PowerPC Finders' own imports (finder_ppc.c) */
void shutdown_reset(void); /* the Shutdown Manager's procedures (shutdown.c) */
void shutdown_finder_asked(uint32_t kind); /* System 7's Finder: 'shut', 'rest' or 0 (shutdown.c) */
const char *shutdown_exit_reason(void); /* ExitToShell's halt reason (shutdown.c) */
int finder_apple_menu_items(void); /* the items the Finder last gave the Apple menu */
/* Whether the system has an icon of its own for a type (creator 'macs'). */
bool iconservices_knows_type(uint32_t type);
void iconservices_reset(void); /* Icon Services (iconservices.c) */

/* ---- Sound Manager ---- */

/* Run sound commands whose time has come (at safe points). */
void sound_pump(void);
/* Something may have given the sound pump work: it looks at its next call. */
void sound_pump_wake(void);
int16_t sound_play_through(gaddr chan, gaddr sndh);
void sound_beep(void);
void sound_reset(void);
/* The Sound Input Manager (sound_input.c): recordings go on from the
 * sound pump; busy while one is asynchronous. */
void sound_input_pump(void);
bool sound_input_busy(void);
bool sound_input_pumping(void); /* a recording the pump goes on with */
/* The bytes the recording under way (or the last) has taken so far: what
 * an interrupt routine is being given is the part since its last call. */
uint32_t sound_input_recorded(void);
void sound_input_reset(void);
/* The sequence grabber's sound channels on the device (sound_input.c). */
void sound_input_grab_begin(double hz);
uint32_t sound_input_grab(int16_t *out, uint32_t want, double hz);
void sound_input_grab_end(void);
/* Video digitizers' play-through, from the sound pump (qt_vdig.c). */
void qt_vdig_pump(void);
bool qt_vdig_playing_through(void); /* one may have a frame due */
/* PCM straight to the host on a channel id of the caller's (movies). */
void sound_host_pcm(int id, const int16_t *pcm, int frames, int nch, double rate, float volume);
void sound_host_stop(int id);
/* The sound output device's settings by SndGetInfo/SndSetInfo selector
 * (GetSoundOutputInfo and SetSoundOutputInfo). */
int16_t sound_output_get_info(uint32_t sel, gaddr info);
int16_t sound_output_set_info(uint32_t sel, gaddr info);
/* MIDI to the host's synthesizer id (n 0: silence it). */
void sound_host_midi(int id, const machine_midi_event *events, int n);

/* ---- Appearance ---- */

/* MACHINE_APPEARANCE_*: how the standard definition procedures draw. */
extern int g_appearance;
#include "qd_internal.h"
/* d is the screen's page as shown, at 16 or 32 bits: a 3D frame for it may
 * be shown on the GPU (lateframe.c). */
bool late_screen_dest(const pixdst *d);
/* The screen walk's targets in a window: a dialog's items besides push
 * buttons (dialogs.c), any control of another window (controls.c). */
int dialog_target(gaddr d, int n, char *title, size_t size, qrect *on_screen);
int window_control(gaddr w, int n, char *title, size_t size, qrect *on_screen);
/* For the screen walk: pixels copied from one buffer (base address,
 * bounds, rectangle) to another, carrying what was drawn there. */
bool walker_watching(void);
void walker_note_copy(gaddr src, qrect src_bounds, qrect src_r, gaddr dst, qrect dst_bounds, qrect dst_r);
/* A compressed picture's image ($8200 opcode), drawn at dst in the current port. */
bool icm_draw_compressed(gaddr desc, gaddr data, qrect src, qrect dst, gaddr mask);

/* Themes (theme.c): each returns false when no theme applies, and the
 * standard black-and-white drawing is used instead. */
bool theme_active(void);
bool theme_window_insets(int var, int *l, int *t, int *r, int *b);
bool theme_draw_window(gaddr w, int var, qrect c, bool hilited, bool goaway, bool zoom, int param);
void theme_decorate_window(gaddr w, int var, qrect c, bool hilited, bool goaway, bool zoom);
void theme_decorate_float(gaddr w, int var, qrect bar, bool hilited, bool goaway, bool zoom);
void theme_float_box_at(int var, qrect bar, int part, int *x, int *y);
bool theme_press_box(gaddr w, bool small, int part, int x, int y);
bool theme_window_region(gaddr w, int var, qrect c, hrgn *out);
int theme_window_hit(gaddr w, int var, qrect c, int h, int v);
bool theme_draw_grow(qrect c, bool active, bool small);
bool theme_draw_scrollbar(qrect r, bool vertical, int hilite, bool enabled, bool active, qrect thumb);
bool theme_draw_button(qrect r, const uint8_t *title, int n, bool pressed, bool disabled);
bool theme_draw_check(qrect box, bool radio, bool on, bool pressed, bool disabled);
/* A Kaleidoscope 1.x scheme's menus (false: draw the classic ones): the
 * bar, a title's background, a menu's, an item's, a divider, and the text
 * colours (0 title, 1 selected title, 2 item, 3 selected item). */
bool theme_menu_bar(qrect r);
bool theme_menu_title(qrect r, bool selected);
bool theme_menu_background(qrect r);
bool theme_menu_item(qrect r, bool selected);
bool theme_menu_divider(qrect r);
bool theme_menu_text(int what, bool enabled, uint16_t out[3]);
/* A Kaleidoscope 1.x scheme's default button ring and progress bar. */
bool theme_draw_ring(qrect button, bool active);
bool theme_draw_progress(qrect r, int32_t min, int32_t max, int32_t value, bool rtl);
/* Native controls (native_controls.c), drawn by the host. */
bool native_controls_on(void);
bool native_draw_button(qrect r, const uint8_t *title, int n, bool pressed, bool disabled);
bool native_draw_check(qrect box, bool radio, bool on, bool pressed, bool disabled);
bool native_draw_scrollbar(gaddr ch, qrect r, bool vertical, int hilite, bool enabled, bool active, int value, int min,
                           int max);
/* Where the host last drew a scroll bar's knob and its slot, along the bar. */
bool native_scroll_knob(gaddr ch, int *knob_lo, int *knob_hi, int *slot_lo, int *slot_hi);
void native_forget_control(gaddr ch);
void qd_forget_control_colors(gaddr ctl);
bool native_draw_popup(qrect r, const uint8_t *item, int n, bool pressed, bool disabled);
bool native_draw_edit_frame(qrect r, bool focused);

/* The Appearance Manager (appearance.c): whether the program registered as
 * a client; the host's colours taken up at event calls; the Platinum
 * look's drawing, in RGB through the current port's clip (black and white
 * below 4 bits a pixel).  States are ThemeDrawState's: 0 inactive, 1
 * active, 2 pressed. */
bool appearance_client(void);
void appearance_reset(void);
void appearance_poll(void);
void appearance_hilite_changed(uint16_t r, uint16_t g, uint16_t b);
bool ap_brush_rgb(int brush, uint16_t out[3]);
bool ap_text_rgb(int color, uint16_t out[3]);
/* A theme sound for something the system does (an OSType ThemeSoundKind:
 * 'mnuo', 'wcls', 'btnr'...), when a theme's sound set is in use. */
void appearance_sound(uint32_t kind);
void appearance_sound_reset(void);
void appearance_drag_sound_tick(void); /* a theme drag sound played again while the drag lasts */
bool ap_in_color(void);
void ap_fill_rgn(const hrgn *g, const uint16_t rgb[3]);
void ap_fill(qrect r, const uint16_t rgb[3]);
/* The grey inside a Platinum tab pane. */
uint16_t ap_tab_pane_inside(bool active);
/* Drawing r in window w's Platinum tab pane: the port's background is
 * the pane's (true) until ap_pane_background_end. */
bool ap_pane_background(gaddr w, qrect r, uint16_t saved[3]);
void ap_pane_background_end(const uint16_t saved[3]);
void ap_fill_grey(qrect r, uint16_t v);
void ap_frame(qrect r, const uint16_t rgb[3]);
void ap_frame_grey(qrect r, uint16_t v);
void ap_bevel(qrect r, uint16_t light, uint16_t dark);
void ap_text(int x, int y, const uint8_t *s, int n, const uint16_t rgb[3]);
void ap_text_in(qrect r, const uint8_t *s, int n, bool center, const uint16_t rgb[3]);
void ap_font_info(int *ascent, int *descent);
void ap_arrow(qrect r, int dir, int size, const uint16_t rgb[3]);
void ap_placard(qrect r, uint32_t state);
void ap_well_frame(qrect r, uint32_t state);
void ap_list_frame(qrect r, uint32_t state);
void ap_focus_rect(qrect r, bool focus);
void ap_group(qrect r, uint32_t state, bool primary);
void ap_separator(qrect r, uint32_t state);
void ap_tab_pane(qrect r, uint32_t state);
void ap_tab(qrect r, int style, int dir, const uint8_t *title, int n);
void ap_push_button(qrect r, uint32_t state, bool is_default);
void ap_default_ring(qrect r, uint32_t state);
void ap_check_box(qrect box, bool radio, int value, uint32_t state);
void ap_bevel_button(qrect r, int kind, uint32_t state, bool on);
void ap_disclosure(qrect r, int value, uint32_t state, bool left_facing);
void ap_little_arrows(qrect r, uint32_t state);
void ap_popup_button(qrect r, uint32_t state, bool arrow_only);
void ap_button(qrect r, int kind, uint32_t state, int value, int adorn);
void ap_track(gaddr info); /* a ThemeTrackDrawInfo in guest memory */
void ap_scroll_bar(qrect r, bool vertical, int hilite, bool active, bool live, qrect thumb);
void ap_scroll_bar_arrows(qrect r, bool vertical, int hilite, bool active, bool live, qrect thumb, bool together);
bool ap_scroll_arrows_together(void);

/* ---- Control Manager (controls.c) ---- */

/* What we keep for each control: its variant and CDEF (procID & 15 and
 * >> 4), its embedder and when it was embedded, what its embedder's hiding
 * or deactivation changed, its ControlFontStyleRec, and the Appearance
 * CDEF's own state (cdefs_appearance.c, malloc'd). */
typedef struct {
    gaddr ch;
    int16_t var, cdef;
    gaddr parent, supervisor;
    uint32_t seq;
    bool is_root, hidden_with_parent, inactive_with_parent, has_font;
    bool is_default, is_cancel; /* a CDEF 0 push button's, in the Appearance look */
    uint8_t saved_hilite;
    int8_t new_msgs; /* takes Control Manager 2.0's messages: -1 not asked yet */
    uint8_t font[24];
    int32_t view_size; /* SetControlViewSize's */
    void *ap;
    void *carbon; /* CarbonLib's: its ID, command, properties (carbon_controls.c) */
} ctl_info;
typedef struct {
    int16_t font, size, mode;
    uint8_t face;
} ctl_font_saved;
ctl_info *ctl_find(gaddr ch);
int32_t ctl_call(gaddr ch, int16_t msg, int32_t param);
bool ctl_platinum(gaddr ch);
gaddr ctl_window_root(gaddr w);
void ctl_set_window_themed(gaddr w, bool themed);
int ctl_subcontrols(gaddr ch, gaddr *out, int max);
void ctl_font_begin(gaddr ch, ctl_font_saved *s);
void ctl_font_end(const ctl_font_saved *s);
bool ctl_font_color(gaddr ch, uint16_t rgb[3]);
uint32_t ctl_local_mouse(gaddr ch);
void ctl_call_action(gaddr action, gaddr ch, int16_t part);
void controls_reset(void);
void controls_forget_window(gaddr w);
gaddr ctl_new(gaddr wst, gaddr r, gaddr title, bool vis, int16_t value, int16_t min, int16_t max, int16_t var,
              int16_t cdef_id, gaddr defh, int32_t rc, int32_t init_param);
void ctl_defer_draw(bool on);
/* Called with the part a click on a control ended in (TrackControl,
 * HandleControlClick): for the Carbon Event Manager's kEventControlHit
 * and the control's command (carbon_ctl_command).  NULL until set. */
extern void (*ctl_hit_hook)(gaddr ch, int16_t part, uint16_t modifiers);
/* CarbonLib's controls (carbon_controls.c): a control's Carbon state
 * freed, its command ID and ControlID, the definition a program
 * registered for a CDEF ID (the initCntl parameter, a Collection made for
 * it, in *init; _done disposes of it), and the colour procedure a
 * program set (true when it set the colours). */
void carbon_ctl_free(ctl_info *c);
uint32_t carbon_ctl_command(gaddr ch);
bool carbon_ctl_id(gaddr ch, uint32_t *signature, int32_t *id);
gaddr carbon_registered_cdef(int16_t id, gaddr w, gaddr r, gaddr title, bool vis, int16_t value, int16_t min,
                             int16_t max, int16_t procid, int32_t rc, int32_t *init);
void carbon_registered_cdef_done(int32_t init);
bool carbon_ctl_color(gaddr ch, int16_t msg, int16_t depth, bool color);
void carbon_controls_reset(void);
/* CFStrings to and from MacRoman, through CarbonLib's own calls. */
void carbon_cfstring_to_pstr(gaddr cf, uint8_t out[256]);
gaddr carbon_cfstring_from_text(const uint8_t *text, size_t n);
void carbon_cfrelease(gaddr cf);
uint32_t carbon_call_export(const char *name, const uint32_t *args, int n);
/* The Data Browser (carbon_databrowser.c) */
void databrowser_reset(void);
/* The Appearance CDEFs (cdefs_appearance.c): their entry, the standard
 * buttons drawn in Platinum (kind 0 push, 1 check box, 2 radio), tracking
 * of their own (false when the Control Manager's will do), and what
 * follows a click (auto-toggles, tabs, radio groups). */
typedef struct {
    int16_t id;
    native_fn fn;
} ap_cdef_stub;
extern const ap_cdef_stub ap_cdef_stubs[];
extern const int ap_cdef_stub_count;
void ap_draw_standard(gaddr ch, int kind);
bool ap_ctl_track(gaddr ch, int16_t part, uint32_t pt, gaddr action, int16_t modifiers, int16_t *result);
void ap_after_track(gaddr ch, int16_t part);
/* A dialog item's stand-in control (GetDialogItemAsControl), out of the
 * window's control list; a user item's draws and takes clicks through its
 * procedures when it has them (ap_item_click: -1 when it has none). */
gaddr ap_item_control(gaddr dialog, int item, int kind);
bool ap_item_inactive(gaddr d, int item);
bool ap_stand_in_item(gaddr ch, gaddr *dialog, int *item); /* the item a stand-in is for */
void ap_forget_dialog(gaddr dialog);
void ap_items_shifted(gaddr dialog, int from, int delta);
/* What CarbonLib's Create...Control calls set beyond NewControl's
 * arguments: content (push buttons with icons), a slider's tick marks, a
 * list box's list made to the arguments. */
void ap_set_content(gaddr ch, gaddr info);
void ap_set_ticks(gaddr ch, int n);
enum { AP_AUTO_TOGGLE = 1, AP_DRAWS_TITLE = 2 }; /* check box group boxes, disclosure triangles */
void ap_set_behavior(gaddr ch, int16_t bits);
bool ap_list_setup(gaddr ch, int rows, int cols, int cell_h, int cell_w, bool hs, bool vs, bool grow, gaddr ldef_upp);
bool ap_item_draw(gaddr dialog, int item);
int16_t ap_item_click(gaddr dialog, int item, uint32_t pt, int16_t modifiers);
void ap_cdefs_reset(void);
bool ap_is_stand_in(gaddr ch);
/* For the stand-ins (dialogs.c): an item drawn, its text selected, the
 * dialog's TERec if the item is the edit text being edited. */
void dialog_draw_item(gaddr d, int n);
void dialog_select_item_text(gaddr d, int n, int start, int end);
gaddr dialog_item_te(gaddr d, int n);

/* ---- Menu Manager (menu.c) ---- */
void menu_reset(void);
uint8_t menu_item_modifiers(gaddr mh, int item); /* Mac OS 8's kMenu...Modifier bits */

/* ---- Dialog Manager ---- */

/* A dialog from DLOG id; vis_override -1 keeps the resource's visibility. */
gaddr dialog_from_resource(int16_t id, gaddr dst, gaddr behind, int vis_override, int32_t refcon_override,
                           bool use_refcon);
void dialogs_reset(void);
/* ModalDialog on dialog d with a filter in C, which sees each event first
 * (true: *itemp is the item hit), as a program's filter would. */
typedef bool (*dialog_cfilter)(gaddr d, gaddr evt, gaddr itemp, void *ctx);
void dialog_modal_cfilter(gaddr d, dialog_cfilter fn, void *ctx, gaddr itemp);
/* A PowerPC procedure given as a bare transition vector (dialogs.c). */
bool dialog_bare_tvector(gaddr p);

/* ---- Alias Manager ---- */

/* A new alias handle for a host path, stored at alias_out. */
int16_t alias_new_for_host(const char *host, gaddr alias_out);
/* Where an alias record held in host memory leads, by its paths or
 * relative to from_host, the file holding it (NULL: none). */
bool alias_host_of_bytes(const uint8_t *rec, size_t len, const char *from_host, char *host, size_t hostsize);

/* ---- Process Manager ---- */

/* The application's SIZE flags (isHighLevelEventAware is 0x0040). */
extern uint16_t g_app_size_flags;
extern bool g_is_finder;

/* The Finder's suite (finder_suite.c): properties of a process or an
 * item for a run of Apple's Finder that gave none (an error, or {}); the
 * reply's answer put there, and the new result. */
int16_t finder_suite_properties(gaddr evt, gaddr reply, int16_t result);

/* Dialog Manager (dialog.c): text with ^0..^3 replaced by the ParamText
 * strings; a message asking for another screen depth ends the run when
 * the host allows (true when it did). */
size_t append_text(char *out, size_t n, size_t cap, const uint8_t *s, size_t len);
bool depth_alert(const char *message);
/* A value of an option that would fix what the program hit, for the host
 * to say when the run ends (machine_option_hint); logged now. */
void tb_option_hint(const char *option, const char *value, const char *why);

/* A MacRoman character in upper case, its marks kept (osutil.c). */
uint8_t mac_upper(uint8_t c);
/* The Apple Menu Items folder (filemgr.c). */
int fm_apple_menu_items(char (*names)[256], int max);
/* Something on the volume was made or removed behind the File Manager's
 * calls (filemgr.c): the volume's file and folder counts are made again. */
void fm_volume_changed(void);
typedef struct {
    char name[64];       /* MacRoman */
    char path[1024];
    bool folder;
} fm_menu_entry;
int fm_menu_folder(const char *dir, fm_menu_entry *out, int max);
bool fm_apple_menu_dir(char *out, size_t size);
/* The Apple menu as Apple Menu Options made it (applemenu.c): small icons
 * beside its items, its folders as submenus, their items opened (scripts
 * run) when chosen; the choice taken (0 for the program) or kept. */
void amenu_decorate(gaddr mh);
int32_t amenu_choice(int32_t r);
void amenu_install(const char *sysfolder);
void amenu_install_control_panels(const char *sysfolder); /* its Control Panels link */
void amenu_reset(void);
int32_t amenu_run_script(const char *path);
int16_t chooser_menu_icon(void);
/* Our own desk accessories (deskacc.c): reset at boot, and whether a menu
 * ID is an open one's menu. */
void deskacc_reset(void);
bool da_menu_owner(int16_t id);
bool da_front_edit(int32_t choice);
/* The Edit menu a desk accessory in front is given when the program's
 * menu bar has none (as System 7's DA Handler had its own): shown or taken
 * away as the front window changes; and its Command keys, taken from a
 * key event while it is shown. */
void da_edit_menu_update(void);
bool da_edit_menu_key(gaddr evp);
/* The alert sound (sound.c): a 'snd ' in the system heap, 0 the simple
 * beep; SimpleSound's choice read from its preferences (da_simplesound.c). */
void sound_set_alert(gaddr sndh);
void simplesound_load_alert(void);
void sound_alert_known(void);
int16_t simplesound_alert_id(void);       /* parameter RAM's $7C */
void simplesound_choose_id(int16_t id);
bool sound_input_available(void); /* sound_input.c */
bool fm_open_apple_menu_item(const uint8_t *name, int n);

/* Speech Manager (speech.c): callbacks at safe points and at interrupt
 * time (time_pump); whether a channel is speaking; a fresh machine. */
void speech_pump(void);
void speech_interrupt(void);
bool speech_waiting(void);
/* A host voice by name for a channel to speak with instead of the system
 * voice (MacinTalk 1's Fred or Kathy), or NULL for the system voice again. */
void speech_channel_host_voice(gaddr chan, const char *name);
bool speech_recording(machine_speech_fn fn); /* speech_record.c */
/* [[sync x]]'s message: four characters, or a number. */
int32_t speech_sync_value(const char *s, const char *end);
/* The speechd backend (speech_speechd.c): text with the classic embedded
 * commands as SSML, an index mark ("wOFFSET:LENGTH", "sMESSAGE") before
 * each word and at each sync (bb_host_malloc'd); and the host voice a classic one
 * speaks with, by the profile table (a voice type, "+variant" or a name). */
char *speechd_ssml(const char *text, double rate, double pitch, double modulation, double volume);
const char *speechd_voice_spec(const char *voice, int gender, int age, char *out, size_t size);
void speech_reset(void);
/* A word's phonemes (the Speech Manager's opcodes): the dictionary's, else
 * by letter-to-sound rules. */
int speech_word_phonemes(const uint8_t *text, int len, uint8_t *out, int max);
/* Phonemes written as MacinTalk's symbols ("hEHlOW"). */
int speech_symbol_phonemes(const uint8_t *text, int len, uint8_t *out, int max);
/* A word of text as the host's voice says it (a URL read out, numbers,
 * acronyms, symbols), as phonemes; the word before it tells a year
 * (speech_forms.c). */
int speech_spoken_phonemes(const uint8_t *text, int len, const uint8_t *prev, int prevlen, uint8_t *out, int max);
/* The host's main thread served once, when the machine runs on it (threadmgr.c). */
void machine_serve_main_thread(void);
/* MacinTalk 1, the old speech driver (macintalk.c): its natives, and its
 * file in the System Folder. */
void macintalk_reset(void);
void macintalk_install_file(void);
/* Rate (words a minute), pitch (Hz) and robotic (0 or 1) for every speech,
 * now and to come, as a program's settings that never reach MacinTalk
 * through its calls (the Talking Moose's); -1 leaves one as it is. */
void macintalk_settings(int rate, int pitch, int robotic);
/* The Reader for the host: English's phonemes in a new handle, which
 * MacinTalk then says as that English. */
gaddr macintalk_read(const uint8_t *english, size_t len);
/* A host's part in what MacinTalk says (the Talking Moose's): swap may
 * give something else to say for the phonemes written, English or other
 * phonemes (malloc'd, MacinTalk frees them); before and after are seconds
 * of silence around each utterance, MacinTalk not yet returned. */
typedef bool (*macintalk_swap_fn)(const uint8_t *phonemes, size_t n, uint8_t **out, size_t *out_len, bool *english);
void macintalk_host(macintalk_swap_fn swap, double before, double after);
/* A resource fork being opened that is Apple's MacinTalk driver, which is
 * silent here: our file's path in out, to open instead. */
bool macintalk_substitute(const uint8_t *rsrc, size_t len, char *out, size_t outsize);

/* Code Fragment Manager (cfm.c): PowerPC applications. */
struct ppc_cpu;
extern struct ppc_cpu g_ppc;
/* The bottom of the PowerPC stack's block (0 before PowerPC code runs),
 * CFM_PPC_STACK_SIZE bytes long. */
extern gaddr cfm_ppc_stack_lo;
#define CFM_PPC_STACK_SIZE (1024u * 1024u)
extern gaddr cfm_ppc_appl_limit; /* ApplLimit when the PowerPC stack was made */
/* The running thread's free stack (StackSpace, ThreadCurrentStackSpace). */
uint32_t thread_stack_space(void);
/* The bottom of the running thread's PowerPC stack, if sp is in it. */
gaddr thread_ppc_stack_bottom(gaddr sp);
extern bool g_ppc_mode;
/* icons.c: whether an icon suite holds no icons (GetIconSuite makes one for an ID with none). */
bool icon_suite_empty(gaddr suite);
bool cfm_has_ppc(void);
/* Its cfrg 0 names only a CFM-68K application fragment, which needs the
 * CFM-68K runtime Blue Box doesn't have. */
bool cfm_has_m68k_only(void);
void cfm_reset(void);   /* a launch: no fragments, no PowerPC processor yet */
bool cfm_ppc_cpu(void); /* the PowerPC processor, set up when first needed */
/* Open Transport's STREAMS kernel (ot_kernel.c): a module or driver known
 * by its install_info (a streamtab and flags in guest memory) without a
 * library, as the tests' modules are; the index, or -1. */
int ot_kernel_register(const char *name, gaddr install_info);
void ot_kernel_poll(void);
/* TCP/IP's counters (ot_mib.c), for the tests: a UDP datagram of the run's
 * to or from a peer (host order), counted, and mirrored through the
 * modules below IP as a host socket's datagram is. */
void ot_mib_test_udp(bool out, uint32_t peer, uint16_t port, const uint8_t *data, uint32_t n);
void gestalt_powerpc(void);
void system_vers_refresh(void);
const char *fm_system_folder_host(void);
/* The Finder's run: the Finder and the files it checks for in the System
 * Folder (finder.c). */
void finder_system_folder(const char *app_path);
void finder_system_file(void);
/* The Finder's run: one of the System file's desk accessories opened as a
 * run of its own (finder.c); false if it is not one. */
bool finder_open_system_da(gaddr name);
/* The debugger (debugger.c): MacsBug's flags as it set them installed,
 * low memory as it left it (once the system zone is there), SysError's
 * SysBreak codes (true if one was taken and the run goes on), and the
 * PowerPC entries, their argument in r3: none, a Pascal or a C string, a
 * routine's address. */
enum { DEBUGGER_FLAGS = 0x74 };
enum { DEBUGGER_ARG_NONE, DEBUGGER_ARG_PSTR, DEBUGGER_ARG_CSTR, DEBUGGER_ARG_ADDR };
void debugger_install(void);
void debugger_reset(void);
bool debugger_sys_break(cpu68k *c, int16_t code);
void debugger_ppc(struct ppc_cpu *c, const char *kind, int arg);
/* Whether Debugger, DebugStr and SysBreak open MacsBug now (debugger.c's
 * DEBUGGER_STOP, with somewhere for its commands to come from), and the
 * entry counted as debugger.c counts the others. */
bool debugger_stops(void);
void debugger_count(const char *kind, const char *msg);

/* MacsBug (macsbug.c).  g_macsbug_traps: trap breaks, traces, records or
 * a step's report want each call: macsbug_trap (68k, at the trap) and
 * macsbug_native (PowerPC, at the call's NATIVE word, PC past it) return
 * true when the call is not to be made; the _done calls follow one that
 * was.  macsbug_retrace: a CPU's trace hook changed, the debugger's goes
 * back in front.  macsbug_poll: the host's break, taken on the machine's
 * thread.  The switch calls: Mixed Mode going into PowerPC code (to_ppc)
 * or 68k code, with the stack pointer the callee starts on, and back. */
extern bool g_macsbug_traps;
bool macsbug_console(void); /* a console attached, or script lines to run */
bool macsbug_trap(cpu68k *c, uint16_t tw);
void macsbug_trap_done(cpu68k *c, uint16_t tw);
bool macsbug_native(struct ppc_cpu *c, const char *name, gaddr at);
void macsbug_native_done(struct ppc_cpu *c);
void macsbug_retrace(void);
void macsbug_poll(void);
void macsbug_switch_push(bool to_ppc, gaddr callee_sp);
void macsbug_switch_pop(void);
/* The debugger's entry from the program's own call (PowerPC: PC already
 * at the return), kind and message as debugger.c logs them. */
void macsbug_debugger_call(bool ppc, const char *kind, const char *msg);
/* "Name+$off" for code at a (a MacsBug symbol, a PowerPC traceback's
 * name, a fragment's export), or "" when nothing names it. */
void macsbug_describe(gaddr a, char *out, size_t n);
/* cfm.c, for the debugger: the fragment whose code holds a, and the
 * exported routine nearest before it; an exported routine's code. */
gaddr cfm_code_end(gaddr a);
bool cfm_fragment_code(int i, gaddr *code, uint32_t *size, void (*root)(gaddr a, void *ctx), void *ctx);
bool cfm_describe(gaddr a, char *frag, size_t fn, char *sym, size_t sn, uint32_t *sym_off, uint32_t *frag_off);
bool cfm_symbol_code(const char *name, gaddr *addr);
/* The Appearance Manager's StandardAlert (dialog.c). */
int16_t dialog_standard_alert(int16_t type, gaddr error, gaddr explanation, gaddr param, gaddr item_hit);
bool dialog_alert_like(gaddr d);
/* A program's dialog shown as the host's alert (dialogs.c, the
 * native-dialogs setting): whether ModalDialog would with this filter, and
 * as which; whether a filter is being tried out (no beeps or delays then).
 * dialog.c: whether there is a host to show one (or a headless run asked
 * to answer them, BLUEBOX_NATIVE_DIALOGS=headless), and the item chosen. */
bool dialog_native_alert(gaddr d, gaddr filter, machine_alert *a);
bool dialog_probing(void);
bool dialog_native_host(void);
int dialog_native_answer(machine_alert *a);
unsigned dialog_alerts_answered(void);
bool dialog_native_kept(gaddr d);
/* A window placed by System 7's automatic position word (a DLOG's or a
 * WIND's, dialogs.c); false if the word asks for none. */
bool wm_auto_position(gaddr w, uint16_t pos);
/* ShowWindow is about to show the dialog d (held off the screen if the
 * host may show it as its own alert). */
void dialog_will_show(gaddr d);
/* An alert with the message (MacRoman) and an OK button (dialog.c). */
void dialog_message_alert(int kind, const char *message); /* the host would show the dialog as its own alert */
/* Native drivers (drivers.c): opened by name, called by negative refnum. */
enum { DRIVER_CONTROL, DRIVER_STATUS, DRIVER_READ, DRIVER_WRITE, DRIVER_CLOSE, DRIVER_KILLIO };
typedef struct {
    const char *name; /* ".IPP" */
    int16_t unit;     /* reference number -1 - unit */
    int16_t (*open)(gaddr pb);
    int16_t (*close)(gaddr pb);
    int16_t (*control)(gaddr pb, bool async);
    int16_t (*status)(gaddr pb, bool async);
    int16_t (*read)(gaddr pb, bool async);
    int16_t (*write)(gaddr pb, bool async);
    int16_t (*kill_io)(gaddr pb);
} native_driver;
/* A driver call's result while it runs on (asynchronous calls only): the
 * driver completes it, with its ioCompletion, later. */
enum { ioInProgress = 1 };
bool driver_open(gaddr pb, int16_t *err); /* false: no driver of that name */
enum { DISK_DRIVER_UNIT = 32 };              /* the main volume's disk, as SCSI ID 0 (.Sony keeps -5 for floppies) */
enum { CD_UNIT = 35 };                    /* .AppleCD, the mounted volumes' driver */
/* Drive numbers: 1 is the internal floppy drive (.Sony), as on every Mac with one; 1-4 are the
 * floppy drives' (and the HD20's), so the main volume's SCSI disk is the next, 5, and each mounted
 * volume's drive comes after it. */
enum { FLOPPY_DRIVE = 1, BOOT_DRIVE = 5 };
void io_complete_now(gaddr pb, int16_t result); /* KillIO's: inside the call (timemgr.c) */
void io_complete_now_for(int16_t refnum);
void drivers_reset(void);                 /* the unit table, at boot */
gaddr driver_dce(int16_t refnum);       /* a native driver's device control entry, or 0 */
/* Drivers a program supplies, in 68k code (driver68k.c). */
bool drv68k_refnum(int16_t refnum);
bool drv68k_open_name(gaddr pb, int16_t *err); /* false: no such driver or DRVR resource */
int16_t drv68k_call(gaddr pb, bool async, int kind);
int16_t drv68k_install(gaddr drvr, int16_t refnum);
int16_t drv68k_install_named(gaddr drvr, int16_t refnum, const char *name); /* a DRVR in a handle at a unit, so named */
void drivers_restore_entry(int16_t refnum); /* a native driver's entry back in the unit table */
/* The chosen printer driver's own code (print_own.c). */
bool print_own_setting(void);   /* print-driver own */
bool print_own(void);           /* it runs: own, and a driver file chosen */
bool print_own_installed(void); /* .Print is its .XPrint */
void print_own_reset(void);
void print_own_leave(void);
void print_own_prepare(void); /* .Print about to be opened: its .XPrint in or out */
void print_own_open(void);
void print_own_close(void);
void print_own_drvr_open(void);
void print_own_drvr_close(void);
int16_t print_own_load(void);
void print_own_ctl_call(int16_t code, int32_t p1, int32_t p2, int32_t p3);
gaddr print_own_dce(void);
int16_t print_own_vers(void);
uint32_t print_own_call(uint32_t sel, int result, const uint32_t *args, const uint8_t *sizes, int n);
void drv68k_reset(void);
int16_t drv68k_open_desk_acc(gaddr name, bool *found);
void drv68k_close_desk_acc(int16_t refnum);
bool drv68k_system_event(gaddr evp, bool automatic); /* automatic: GetNextEvent's own call */
void drv68k_system_click(gaddr evp, gaddr wp);
void drv68k_system_menu(int32_t result);
bool drv68k_system_edit(int16_t cmd);
bool drv68k_da_window(gaddr w); /* an open 68k desk accessory's window */
void drv68k_periodic(void);
int16_t drv68k_take_opened(void);
/* A drain at an idle call inside a 68k driver's routine: the routine left
 * if it runs for the program's own synchronous request (its call put back,
 * made again after or answered abortErr once resumed); false if not. */
bool drv68k_leave_for_drain(void);
/* After a resume: a call given up so is answered abortErr. */
void drv68k_after_resume(void);
bool drv68k_open_da_path(const char *path); /* a desk accessory file's DRVRs installed, the first opened */
/* The whole screen in one window instead of rootless windows (display.c). */
void display_want_screen(const char *why);
/* QuickDraw drew rectangle r (global) on the screen: a program filling much
 * of it outside its windows (Solarian II, through a port of its own) wants
 * the whole screen. */
void display_note_screen_draw(qrect r);
void display_sync(void); /* the host's snapshots, at a safe point */
void drag_host_pump(void); /* drags from the host, at the program's event calls */
void scrap_pump(void);      /* a scrap the program changed, to the host, at its event calls */
uint32_t qd_screen_row_bytes(void);
void qd_screen_set_brightness(int level); /* 0-255, the screen as shown */
void qd_screen_set_display_base(gaddr base); /* the page the video shows (a compact Mac's alternate) */
gaddr qd_screen_display_base(void);
/* Screen writes told to the presenters (dirty.c): from the machine's
 * thread only (the one machine_run last ran on); everything as changed;
 * BLUEBOX_DIRTY_VERIFY's call names and summary. */
void screen_dirty_publish(void);
void screen_dirty_machine_thread(void);
bool screen_dirty_on_machine_thread(void); /* the caller is the machine's thread */
void screen_dirty_all(void);
bool screen_dirty_verifying(void);
void screen_dirty_note_call(const char *name);
void screen_dirty_report(void);
/* The video hardware's colour table, as the screen is shown (qd_screen.c). */
void qd_screen_set_hw_entry(int index, const uint16_t rgb[3]);
void qd_screen_get_hw_entry(int index, uint16_t rgb[3]);
/* The screen's video driver (video.c), the main device's gdRefNum. */
enum { VIDEO_UNIT = 50 };
extern const native_driver video_driver;
void video_reset(void);
void video_mode_changed(void); /* the screen's depth changed */
bool video_gray(void);         /* colours luminance-mapped (cscSetGray) */
int16_t video_set_gamma(gaddr table); /* a 'gama' table, or nil for linear */
gaddr video_copy_gamma(void);         /* a new handle holding the driver's table */
void video_fade(int percent, gaddr zero); /* DrawSprocket's gamma fades */
/* How each component is shown (the gamma table, the direct modes' colour
 * table, the display off), or NULL when as it is. */
const uint8_t (*video_output_lut(void))[256];
uint32_t ev_input_serial(void);           /* moves with each key, click and mouse move */
uint32_t ev_queue_polls(void);            /* moves with each call asking for an event */
/* After Dark modules (afterdark.c): a module file as the program, and idle
 * blanking in a run. */
bool afterdark_is_module_file(void);
uint32_t afterdark_module_entry(void);
/* After Dark's files for a module (afterdark.c): one found by name or by a
 * path from the After Dark Files folder (and that folder), a file's resources opened (its refnum or
 * an error), the running module's file; the 68k linker (afterdark_linker.c):
 * its routines' stubs in the 'ADdl' table's slots, Gestalt 'ADfd's routine,
 * the end of a module's run. */
bool afterdark_find_file(const char *name, char *out, size_t outsize);
bool afterdark_files_folder(char *out, size_t outsize);
int16_t afterdark_open_res_file(const char *path);
int16_t afterdark_module_file(void);
void adl_register(gaddr *stubs, int n);
gaddr adl_find_folder_proc(void);
void adl_end(void);
bool afterdark_has_powerpc(const char *path); /* PowerPC code in the module file */
void afterdark_idle(void);
bool afterdark_running(void);
void afterdark_reset(void);
bool afterdark_answer(gaddr evt); /* After Dark's 'aYmm' query in an event record */
/* A module's kept settings over its resources: *rsrc replaced (malloc'd) if it has any. */
void afterdark_apply_settings(const char *path, uint32_t type, uint8_t **rsrc, size_t *len);
int qd_screen_depth(void);
bool driver_refnum(int16_t refnum);
bool driver_is_native(int16_t refnum); /* one of Blue Box's own, answered in C */
int16_t driver_call(gaddr pb, bool async, int kind);
/* MacTCP (mactcp.c): the .IPP driver, its Domain Name Resolver, and the
 * polling that moves its streams on at interrupt time. */
extern const native_driver mactcp_driver;
void mactcp_poll(void);
void mactcp_reset(void);
void mactcp_install_resolver(void);
bool mactcp_pb(gaddr pb); /* a call to the .IPP driver's */
/* The Sony driver (.Sony) for a raw floppy disk image, key-disk checks (sony.c). */
extern const native_driver sony_driver;
void sony_install_drive(gaddr zone);       /* drive 1, with or without a disk */
int16_t sony_eject(void);
void sony_reset(void);
/* The Sound Driver (.Sound) of the first Macs (sound.c). */
extern const native_driver sound_driver;
/* The main volume's disk driver (diskdriver.c), and the icon and status
 * calls the CD driver shares with it. */
extern const native_driver disk_driver;
int16_t disk_icon_control(gaddr pb, bool removable);
int16_t disk_drive_status(gaddr pb);
/* The blocks of files jLg2Phys mapped, which the volumes' drivers read and
 * write (filemgr.c). */
void fm_lg2phys_native(cpu68k *c, uint16_t tw);
int16_t fm_block_io(gaddr pb, bool write);
void disk_driver_reset(void);
gaddr disk_floppy_icon(void); /* the floppy disk's ICN#, for .Sony's icon calls */
extern const native_driver print_driver; /* .Print: the Printing Manager's low-level calls (print.c) */
/* AppleTalk (appletalk.c): the .MPP driver on LocalTalk over UDP. */
extern const native_driver mpp_driver, atp_driver, xpp_driver, dsp_driver;
void adsp_poll(void);
void adsp_reset(void);
/* For ATP (appletalk_atp.c): DDP on the node appletalk.c runs.  A node
 * anywhere on the internet is its network << 8 | its node (at_peer);
 * network 0 is this one, whatever its number. */
typedef uint32_t at_peer;
#define AT_PEER(net, node) ((at_peer)(uint16_t)(net) << 8 | (uint8_t)(node))
#define AT_PEER_NET(p) ((uint16_t)((p) >> 8))
#define AT_PEER_NODE(p) ((uint8_t)(p))
bool at_same_peer(at_peer a, at_peer b); /* network 0 is this network */
typedef void (*at_handler)(uint8_t skt, at_peer from, uint8_t sskt, uint8_t type, const uint8_t *data, int len);
int16_t at_open(void); /* .MPP's open: the link and a node */
void at_use(void);     /* a driver called: .MPP opened if it is not yet, as the system had it */
bool at_opened(void);
uint8_t at_node(void);
int at_open_socket(int want, at_handler h);
void at_close_socket(int s);
void at_send_ddp(at_peer to, uint8_t dskt, uint8_t sskt, uint8_t type, const uint8_t *data, int n);
void at_complete(gaddr pb, int16_t r);
/* A driver's synchronous wait for its call (ATP's, ADSP's): what the
 * poll finishes it with; at the program's own level it gives up for a
 * drain, and the call made again (at_sync_again: the same block) only
 * waits for the one under way. */
int16_t at_sync_wait(gaddr pb);
bool at_sync_again(gaddr pb);
void adsp_after_resume(void);
const char *appletalk_unresumable(void);
void atp_poll(void);
/* For host code (ASP, asp.c): an NBP lookup, and ATP from C. */
int16_t at_nbp_lookup(const char *obj, const char *type, const char *zone, int tries, int interval_ms,
                      uint16_t *net, uint8_t *node, uint8_t *skt);
/* For Open Transport (ot_appletalk.c): lookups that run on with the stack
 * (each answer's tuple to fn: network, node, socket, enumerator, entity),
 * names on host code's sockets, and its endpoints hearing this node. */
typedef void (*at_nbp_fn)(void *ctx, const uint8_t *tuple, int len);
int at_nbp_start(const uint8_t *packed, int len, int tries, int interval_ms, at_nbp_fn fn, void *ctx);
bool at_nbp_busy(int handle);
void at_nbp_stop(int handle);
gaddr at_register_name(const uint8_t *packed, int len, uint8_t skt);
void at_remove_name(gaddr nte);
bool at_name_taken(const uint8_t *packed, int len);
void at_hold_selfsend(bool on);
uint16_t at_network(void);
/* The AppleTalk Transition Queue: entries added and removed, events sent. */
int16_t at_transition_queue(gaddr entry, bool add);
int32_t at_transition_event(int32_t event, gaddr info, bool preflight, int32_t cancel);
/* ADSP's driver calls from C, on a parameter block in guest memory. */
int16_t adsp_control(gaddr pb, bool async);
typedef struct {
    int16_t result; /* ioInProgress while waiting */
    int count;      /* responses: the highest sequence number got, plus 1 */
    uint8_t data[8][578];
    int len[8];
    uint32_t user[8];
} atp_reply;
typedef void (*atp_request_fn)(void *ctx, uint8_t skt, at_peer node, uint8_t rskt, uint16_t tid, uint32_t user,
                               const uint8_t *data, int len);
int atp_host_open(atp_request_fn fn, void *ctx); /* a dynamic socket, or 0 */
void atp_host_close(int skt);
int16_t atp_host_request(int skt, at_peer node, uint8_t dskt, uint32_t user, const uint8_t *data, int len, bool xo,
                         int nresp, int timeout_ms, int retries, atp_reply *out);
/* The same without waiting: out->result stays ioInProgress until it ends. */
int16_t atp_host_start(int skt, at_peer node, uint8_t dskt, uint32_t user, const uint8_t *data, int len, bool xo,
                       int nresp, int timeout_ms, int retries, atp_reply *out);
bool atp_host_xo(int skt, at_peer node, uint8_t rskt, uint16_t tid); /* a request heard was exactly-once */
void atp_host_cancel(atp_reply *out);
void atp_host_respond(int skt, at_peer node, uint8_t rskt, uint16_t tid, int count, const uint8_t (*data)[578],
                      const int *lens, const uint32_t *users);
void atp_host_send_once(int skt, at_peer node, uint8_t dskt, uint32_t user, const uint8_t *data, int len);
/* EtherTalk (ethertalk.c), for --appletalk bridge:IF. */
bool et_open(const char *ifname);
int et_fd(void);
int et_heard(void); /* AppleTalk frames heard from other machines */
const char *at_bridge_interface(void);
void et_close(void);
void et_send(const uint8_t *llap, int len, uint16_t hop_net); /* llap[0]: the next hop's node */
int et_receive(uint8_t *llap, int cap);
void et_acquire(uint32_t seed, uint16_t *net, uint8_t *node);
bool et_range(uint16_t *lo, uint16_t *hi);         /* the cable range a router gave, if one did */
void et_set_range(uint16_t lo, uint16_t hi);       /* the range GetNetInfo's reply gave */
void et_set_zone_multicast(const uint8_t mc[6]);   /* this zone's address (NULL: broadcasts only) */
void et_use_fake(int fd, const uint8_t hw[6]);
void at_use_fake(int fd); /* tests: LToUDP's datagrams on a socket pair */
void at_set_keepalive_ms(int ms); /* tests: the router hub's keepalive interval */
bool et_interface_mac(const char *ifname, uint8_t out[6]);
bool host_interface_mac(const char *ifname, uint8_t out[6]); /* hostmac.c: IOKit's */
void atp_reset(void);
void appletalk_poll(void);
void appletalk_reset(void);
bool appletalk_enabled(void);
/* The Chooser's AppleTalk Active and Inactive: the link closed or allowed
 * again (in the mode it had); the mode now ("off", "local" ...). */
const char *appletalk_set_active(bool on);
bool appletalk_in_use(void); /* sockets of the program's open */
/* ZIP: the zones a router knows (0 with none), and this node's zone ("*"
 * without a router). */
int at_zone_list(char (*names)[33], int max);
int at_local_zones(char (*names)[33], int max); /* this network's zones (extended networks: several) */
void at_my_zone(char out[33]);
bool at_router(uint16_t *net, uint8_t *node); /* the router RTMP heard, if any */
void at_router_wait(void);                    /* none heard: asked for (RTMP request), a moment waited */
bool at_known_zone(char out[33]);             /* this node's zone, when GetNetInfo or GetMyZone told it */
void at_set_known_zone(const char *zone);
void at_cable_range(uint16_t *lo, uint16_t *hi); /* this network's range (LocalTalk: its one number) */
void at_zone_multicast(const uint8_t *zone, int len, uint8_t out[6]); /* EtherTalk's address for a zone */
const char *appletalk_wanted_zone(void); /* machine_set_appletalk_zone's */
/* The Serial Driver (serial.c): .AIn, .AOut, .BIn and .BOut. */
extern const native_driver serial_drivers[4];
void serial_poll(void);
void serial_reset(void);
/* The ports from C, for the Communications Toolbox's tools: port 0 is the
 * modem port, 1 the printer port. */
void serial_port_open(int port);
void serial_port_close(int port);
int serial_port_read(int port, uint8_t *b, int max);
int serial_port_available(int port);
void serial_port_write(int port, const uint8_t *b, int n);
void serial_port_setup(int port, uint32_t baud, int data_bits, int parity, int stop_bits, int handshake);
void serial_port_break(int port, bool on);
void serial_port_dtr(int port, bool on);
int serial_port_fd(int port);
bool serial_port_online(int port);
bool serial_port_in_use(int port);
bool serial_port_connected(int port); /* set up to connect to anything */
bool serial_port_answers(int port);   /* what it connects to can send back (not a file) */
void xpram_set(int at, uint8_t v);    /* extended parameter RAM (osutil.c) */
/* The Communications Toolbox (ctb.c): _CommToolboxDispatch and the
 * managers' routines by selector, for 68k and PowerPC programs alike. */
void ctb_reset(void);
void ctb_poll(void); /* connections moved on, completion routines called */
void crm_install(gaddr rec); /* CRMInstall: a device record queued, its ID given */
gaddr crm_search(gaddr req); /* CRMSearch: the next record of a type after an ID */
uint32_t ctb_call(uint16_t selector, const uint32_t *args, int nargs);
void ppc_glue_reset(void); /* ppc_glue.c */
void ppc_libs_reset(void); /* ppc_libs.c */
void sound_converters_reset(void); /* sndconvert.c */
/* The Sound Converter's calls on guest records and buffers (sndconvert.c;
 * SoundLib's exports and the native SDK call them), and ParseSndHeader. */
int16_t sndconv_open(gaddr in, gaddr out, gaddr scp);
int16_t sndconv_close(uint32_t sc);
int16_t sndconv_buffer_sizes(uint32_t sc, uint32_t target, gaddr framesp, gaddr bytesp, gaddr outp);
int16_t sndconv_begin(uint32_t sc);
int16_t sndconv_convert(uint32_t sc, gaddr inp, uint32_t frames, gaddr outp, gaddr framesp, gaddr bytesp);
int16_t sndconv_end(uint32_t sc, gaddr framesp, gaddr bytesp);
uint32_t sndconv_frame_bytes(uint32_t sc, bool output);
uint32_t sndconv_out_frames(uint32_t sc, uint32_t in_frames);
int16_t snd_parse_header(gaddr h, gaddr info, gaddr framesp, gaddr offsetp);
void carbon_reset(void); /* carbon.c */
void ilutil_reset(void); /* InterfaceLib's utilities (ilutil.c) */
/* Whether every Pascal form InterfaceLib's C forms call is there; the
 * missing named (cglue.c). */
bool cglue_check(char *missing, size_t size);
/* An open resource file's fork, by its reference number (rsrcmgr.c). */
bool rm_fork_of(int16_t rn, const uint8_t **data, uint32_t *len);
bool rm_host_path(int16_t rn, char *out, size_t outsize);
/* Whether a resource file at or under a host path is open; open ones
 * there now at another (a rename or move under them). */
bool rm_open_under(const char *path);
void rm_paths_moved(const char *from, const char *to);
/* The File Manager writing a resource file's fork by its reference number:
 * the bytes from pos (zeros up to it past the end), or a new length. */
int16_t rm_fork_write(int16_t rn, uint32_t pos, const uint8_t *src, uint32_t n);
int16_t rm_fork_set_eof(int16_t rn, uint32_t len);
bool gestalt_exists(uint32_t selector);
void gestalt_delete(uint32_t selector);
void wm_hide_menu_bar(bool hide);
void wm_host_requests(void); /* what the host asked of the Window Manager, at an event */
bool wm_action_held(void);    /* a host move or resize's click, held for StillDown and WaitMouseUp */
void wm_modal_closed(void); /* a host alert or panel closed: the front window active again */
bool wm_is_collapsed(gaddr w);
bool wm_set_collapsed(gaddr w, bool on); /* false when the window can't collapse */
uint32_t wm_window_features(gaddr w);
/* For WindowsLib (os9_toolbox.c): floating windows highlighted or not,
 * the menu bar's height, and the desk's region made again. */
void wm_set_floats_active(bool on);
bool wm_floats_active(void);
/* A text service window (NewServiceWindow): in a layer of its own, in
 * front of the program's windows and not among them for FrontWindow,
 * FindWindow or activation. */
bool tsm_is_service_window(gaddr w);
/* FindWindow, a service window's parts included (FindServiceWindow). */
int16_t wm_find_window(uint32_t p, gaddr wpp, bool services);
void wm_set_menu_bar_height(int16_t h);
void wm_rebuild_desk(void);
void wm_make_ports(void);
/* For MenusLib: the standard menu definition and the menu bar's, and a
 * menu's own definition called. */
void menu_standard_mdef(int16_t msg, gaddr mh, gaddr rect, uint32_t hit, gaddr which);
int32_t menu_standard_mbdf(int16_t msg, int16_t param1, int32_t param2);
void menu_call_def(gaddr mh, int16_t msg, gaddr rect, uint32_t hit, gaddr which);
void menu_skip_draws(int n);
bool menu_item_bounds(gaddr mh, int item, qrect *out);
int menu_bar_titles_end(void);
/* The menu bar clock (MenusLib's), drawn with the bar when it's on. */
void os9tbx_draw_clock(void);
/* The Control Manager's Drag Manager handlers (carbon_controls.c). */
gaddr ctl_drag_tracking_handler(void);
gaddr ctl_drag_receive_handler(void);
bool cfm_launch(const char *app_path, char *err, size_t errlen);
bool cfm_app_fragment_loadable(const char *path);
bool cfm_load_library_file(const char *path, char *err, size_t errlen);
/* Third-party scripting additions' handlers, for what nothing else
 * handles: an event, a coercion (as_osax.c; *found says one had it). */
int16_t osax_dispatch_event(gaddr evt, gaddr reply, uint32_t cls, uint32_t id, bool *found);
int16_t osax_coerce_desc(gaddr desc, uint32_t to, gaddr out, bool *found);
int cfm_library_load(const char *name, char *err, size_t errlen);
/* A plug-in's file loaded as its host loads it (GetDiskFragment): the
 * library its 'cfrg' names, its init routine run, refused when a library
 * it needs isn't there.  Its connection, the fragment's name in name; -1
 * with err. */
int cfm_load_plugin_file(const char *path, char *name, size_t namesize, char *err, size_t errlen);
/* StdCLib's printf formatting for other libraries (stdclib_stdio.c). */
char *stdclib_format(const struct ppc_cpu *c, gaddr fmt, unsigned first, gaddr va, size_t *len);
gaddr cfm_library_symbol(int conn, const char *name);
gaddr cfm_library_main(int conn);
/* Load a PEF container in memory (an accelerated code resource's) once;
 * returns its main transition vector, or 0. */
gaddr cfm_prepare_container(gaddr pef);
/* A transition vector whose code runs fn natively. */
gaddr cfm_native_tvector(void (*fn)(struct ppc_cpu *), const char *name);

/* The Apple Event Manager (aem.c) and the Object Support Library (osl.c). */
/* Call a handler's universal procedure pointer (either ISA, or a bare
 * transition vector from PowerPC code). */
uint32_t aem_call_proc(gaddr upp, uint32_t procinfo, const uint32_t *args, int n);
/* The application's special handler for key, else the system's; 0 if none. */
gaddr aem_special_handler(uint32_t key);
/* AEProcessAppleEvent as the program's own code calls it, the handlers
 * called on its own stack: a hand-written selector of _Pack8 (trap.c) and
 * export (cfm.c). */
void aem_trap_ProcessAppleEvent(cpu68k *c, uint16_t tw);
void aem_ppc_ProcessAppleEvent(struct ppc_cpu *c);
/* A descriptor's data flattened for another process (malloc'd), and such
 * an event queued for the application, its reply to `reply`. */
uint8_t *aem_flatten(gaddr desc, uint32_t *len_out);
void aem_queue_flat(const uint8_t *data, uint32_t len, machine_ae_reply_fn reply, void *ctx);
/* An event from the host, flattened likewise, without guest memory. */
uint8_t *aem_build_flat(uint32_t cls, uint32_t id, const char *const *files, int nfiles, const char *text,
                        bool reply, uint32_t *len_out);
/* Another Blue Box process (aem_remote.c): a flattened event to the one
 * an address names ('sign', 'kpid' or 'targ'); with kAEWaitReply, its
 * reply.  procNotFound when none listens. */
int16_t aem_remote_send(const uint8_t *addr, uint32_t addr_type, uint32_t addr_len, const uint8_t *event,
                        uint32_t len, int mode, int32_t timeout, uint8_t **reply, uint32_t *reply_len);
/* Quit to the run an address names, from a program here: not delivered
 * (another run is the user's, not the program's to end); the run leaves
 * this program's process list instead, and true with *err noErr, or
 * procNotFound when none listens.  False for a run the program launched
 * itself, which is sent Quit as any event. */
bool aem_remote_quit(const uint8_t *addr, uint32_t addr_type, uint32_t addr_len, int16_t *err);
/* A flattened event to process pid (with signature sig), waiting at most
 * timeout_ms (negative: for ever) for its reply (*reply in the host's memory,
 * as aem_remote_await's: bb_host_free it); the handler's result. */
const char *aem_socket_folder(void);
void aem_set_socket_folder(const char *path); /* tests: another folder of runs (NULL: the usual) */
/* An event a program sends itself, copied to the runs recording Apple
 * Events (as_record.c, M14's Script Editor recording). */
void as_record_sent(gaddr evt, int32_t send_mode);
int aem_remote_start(const uint8_t *addr, uint32_t addr_type, uint32_t addr_len, const uint8_t *event, uint32_t len,
                     int mode, int16_t *err);
int aem_remote_await(int fd, int ms, uint8_t **reply, uint32_t *reply_len, int16_t *err);
int16_t machine_ae_send(int pid, uint32_t sig, const uint8_t *event, uint32_t len, int mode, int timeout_ms,
                        uint8_t **reply, uint32_t *reply_len);
void osl_reset(void);

/* Carbon's small additions to older managers (carbon_gaps.c's exports). */
int32_t tb_AEGetDescDataSize(gaddr desc);
int16_t tb_AEGetDescData(gaddr desc, gaddr data, int32_t max_size);
void tb_AEInitializeDesc(gaddr desc);
bool tb_AECheckIsRecord(gaddr desc);
int32_t tb_AESizeOfFlattenedDesc(gaddr desc);
int16_t tb_AEFlattenDesc(gaddr desc, gaddr buffer, int32_t size, gaddr actual_out);
int16_t tb_AEUnflattenDesc(gaddr buffer, gaddr result);
void tb_MoreMasterPointers(uint32_t count);

/* Mixed Mode (mixedmode.c). */
void mixedmode_init(void);
bool mm_is_descriptor(gaddr p);
/* A descriptor's routine for the ISA wanted (else its first): its
 * procInfo, ISA and code (a transition vector for PowerPC). */
bool mm_descriptor_routine(gaddr rd, int want, uint32_t *procinfo, int *isa, gaddr *proc);
/* A routine of Blue Box's own: 68k code in the ROM's native stubs, never a
 * transition vector, whichever ISA asks for it. */
bool mm_is_native(gaddr p);
/* A procedure pointer that 68k code run from PowerPC installed (noted by
 * the calls that install handlers): 68k code, though PowerPC code runs. */
void mm_note_proc(gaddr p);
bool mm_is_68k_proc(gaddr p);
/* CarbonLib's IsPointerValid, IsHandleValid and IsHeapValid (memmgr.c). */
bool mm_pointer_valid(gaddr p);
bool mm_handle_valid(gaddr h);
bool mm_heap_valid(void);
/* The machine location's gmtDelta field, flags byte included (ppc_libs.c). */
int32_t machine_gmt_delta(void);
/* Call a universal procedure pointer (either ISA) with arguments as the
 * procInfo describes; returns the result. */
uint32_t mm_call(gaddr upp, uint32_t procinfo, const uint32_t *args, int nargs);
/* A new one-routine descriptor (CarbonLib's NewXxxUPP calls). */
gaddr mm_new_descriptor(gaddr proc, uint32_t procinfo, int isa);
/* InterfaceLib's CallComponentUPP variable (a descriptor in it). */
gaddr mm_call_component_upp(void);
/* Run the PowerPC routine of a transition vector with these arguments;
 * returns its r3. */
uint32_t ppc_call(gaddr tvector, const uint32_t *args, int nargs);

/* What a running thread keeps besides its registers: how deep it is in
 * calls to guest code and in traps run for PowerPC code. */
typedef struct {
    int call_depth, returned_depth;
    uint16_t current_trap, last_trapword;
} trap_ctx;
void trap_ctx_save(trap_ctx *t);
/* Calls from native code into the guest under way (0: the program's own
 * level). */
int trap_call_depth(void);
/* The Thread Manager's preemption points (threadmgr.c): a 68k program's
 * preemptive threads get the processor at the end of a time slice, or
 * at once while the program waits (WaitNextEvent). */
void thread_preempt_point(bool waiting);
bool thread_preemptive_ready(void);

/* Draining to a safe point (drain.c).  drain_wanted: a Toolbox wait ends
 * early.  drain_abandon: a native stops its call where it is (true if it
 * should), and the dispatcher makes the program call it again after
 * resuming (drain_take_rewind).  drain_at_trap: the CPU stops at an idle
 * call at the program's level.  drain_slice_point, between machine_run's
 * slices: stopped at a safe point; drain_exits: machine_run returns there;
 * drain_between: that point is the slice boundary itself, not an idle call.
 * drain_expired: past the time a drain may take (then refused). */
bool drain_wanted(void);
bool drain_abandon(void);
bool drain_take_rewind(cpu68k *c, uint16_t op);
bool drain_take_rewind_named(cpu68k *c, const char *name);
/* A Toolbox wait gives its call up for a drain (drain_abandon, when one
 * is wanted): true when it should return at once, the call to be made
 * again when the machine goes on, here or resumed. */
bool drain_give_up(void);
bool drain_at_trap(cpu68k *c, uint16_t op);
bool drain_slice_point(void);
bool drain_exits(void);
bool drain_between(void);
bool drain_expired(void);
void drain_poll(void);
/* The PowerPC side (cfm.c's dispatcher): drain_program_level, whether a
 * call made now is the program's own, from its main thread with no host
 * frame running guest code under it (no call from native code into 68k
 * or PowerPC code, no 68k trap run for PowerPC code); drain_at_native,
 * the CPU stops on an idle call's NATIVE word at `at`, the call not made;
 * drain_take_rewind_ppc, a native abandoned its call (its registers are
 * put back by the dispatcher). */
bool drain_program_level(void);
bool drain_at_native(struct ppc_cpu *c, gaddr at, bool idle, const char *name);
bool drain_take_rewind_ppc(struct ppc_cpu *c, const char *name);
/* The program's own threads (Thread Manager), besides the application's. */
int threads_live(void);
/* The running thread's index (0: the application's). */
int thread_current_index(void);
bool thread_stack_holds(gaddr a);
int threads_parked(void);
/* What the threads leave a snapshot unable to carry: the reason, or NULL
 * (each thread must wait in a Thread Manager call of its own level, or not
 * have started); after a resume, their host threads made again (and this
 * process's, left behind by a restore in it, gone). */
const char *threads_blocker(void);
void threads_after_resume(void);
/* The Thread Manager's host threads running, for the tests: after a
 * restore, those of the timeline left behind have gone. */
int threads_host_running(void);
/* For a drain (drain.c): whether the running thread, not the application's,
 * is at its own level (in its entry routine's call, nothing else of ours
 * under it) while the application's thread waits in a Thread Manager call
 * of its own level (Diablo's event loop runs in a thread, its main thread
 * in YieldToThread); and the running thread parked waiting at the idle
 * call `name` it has not made, the application's thread going on so that
 * its call is abandoned (drain_abandon) and the machine drains at its
 * level.  Returns when the thread's turn comes again. */
bool thread_drains_aside(void);
void thread_park_idle(const char *name);
/* 68k ThreadDispatch calls (trap.c): the arguments and return address of
 * the one under way at this nesting, as the caller pushed them, for a
 * thread parked in it. */
bool trap_tm_call(int depth, gaddr *sp0, uint8_t args[64], uint16_t *prev_trapword);
/* A resumed 68k thread's entry routine goes on (its call made in the
 * process that hibernated; the depth its context put back). */
void guest_call_resume(uint16_t last_trapword);
/* The PowerPC native called at the program's level now (-1: none), and a
 * native's name; the CFM's host settings after a resume. */
int cfm_level_call(void);
/* Whether that native is fn's (made by the program's code, not by ours). */
bool cfm_level_call_is(void (*fn)(struct ppc_cpu *));
const char *cfm_native_name(uint32_t index);
void cfm_after_resume(void);
void sound_after_resume(void);
void speech_after_resume(void);
/* A save point about to be put back in this process (reattach.c): what the
 * host plays or says for the timeline left behind stops. */
void sound_before_restore(void);
void speech_before_restore(void);
void qt_movies_before_restore(void);
void qt_vdecs_before_restore(void); /* qt_codec.c: the host's video decoders closed */
void aem_before_restore(void); /* the replies owed for its events: none is coming */
void sound_input_after_resume(void);
/* The network after resuming (reattach.c, network_after_resume): each
 * part's own; and for the tests, the end of the process that hibernated
 * (network_close_sockets: its sockets closed, as when it ends). */
void network_after_resume(void);
void network_close_sockets(void);
void appletalk_after_resume(void);
void xpp_after_resume(void);
void appleshare_after_resume(void);
void appleshare_before_hibernate(void); /* the sleep notice to each open AppleShare session */
void mactcp_after_resume(void);
void mactcp_close_sockets(void);
void ot_before_hibernate(void);
void ot_after_resume(void);
void ot_close_sockets(void);
void ppc_toolbox_after_resume(void);
void ppc_toolbox_close_sockets(void);
void serial_after_resume(void);
void serial_close_sockets(void);
void ctb_after_resume(void);
void ctb_close_sockets(void);
/* The host's monotonic clock, going on after resuming from where it
 * stopped (the network's timers). */
uint64_t host_clock_ns(void);
uint64_t host_clock_ms(void);
void sound_record_note(const char *what);
void qt_movies_replay_sound(void);
void speech_record_note(const char *what);
/* Open connections, ports and print jobs a snapshot cannot carry
 * (reattach.c): the reason, or NULL. */
const char *hibernate_io_blocker(void);
const char *network_io_open(void);
const char *print_job_open(void);
bool print_job_in_progress(void);
void print_set_file_destination(const char *path, bool pdf);
/* Background Printing (print_spool.c): the next spool file printed when
 * the program is idle; every one left, as the program quits. */
void spool_idle(void);
void alarm_pump(void); /* the System's alarm (da_alarmclock.c) */
void spool_drain(void);
bool qt_streams_open(void);
/* Hibernating and resuming (reattach.c): the open files stamped as they
 * are on disk, and checked (how many changed or went: marked gone); the
 * clock rebased; the host's memory the snapshot held made again. */
void fm_disk_stamp(const char *path, int64_t out[4]);
void files_before_hibernate(void);
int files_after_resume(void);
int files_after_savepoint_restore(void);
void rm_files_before_hibernate(void);
int rm_files_after_resume(void);
int rm_files_after_savepoint_restore(void);
void events_script_clear(void);
/* A save point put back (reattach.c): the scripted steps still to come
 * taken out, then queued again as far after `to` as they were after
 * `from`; the keys and button let go. */
void *events_script_take(void);
void events_script_give_back(void *taken, uint64_t from, uint64_t to);
void events_after_savepoint_restore(void);
/* A save point taken: the scripted step that asked for it (if one did). */
void events_note_savepoint(void);
void machine_resume_clock(uint64_t saved_ns, bool catch_up_date, int64_t away);
void machine_clock_continue(uint64_t ns);
/* This machine was put back from a snapshot (reattach.c). */
bool hibernate_resumed(void);
bool machine_wall_clock(void);
void cursor_after_resume(void);
void display_host_attached_after_resume(void);
void osutil_clock_back(int64_t secs);
void hibernate_reattach_host(void);
void aem_after_resume(void);
void aem_suspended_after_resume(void);
void display_after_resume(void);
const char *host_media_open(void);
void q3_view_after_resume(void);
void qt_movies_before_hibernate(void);
void qt_movies_after_hibernate(void);
void qt_movies_after_resume(void);
bool drivevol_any_mounted(void);
void trap_ctx_load(const trap_ctx *t);

#define TRAP_DEPTH 32
typedef struct {
    uint32_t d[8], a[8];
    uint16_t sr;
} ppc_trap_regs;
typedef struct {
    int depth;
    ppc_trap_regs saved[TRAP_DEPTH];
    bool finished[TRAP_DEPTH];
} ppc_trap_ctx;
void ppc_trap_ctx_save(ppc_trap_ctx *t);
void ppc_trap_ctx_load(const ppc_trap_ctx *t);
/* Open Transport (opentransport.c). */
void opentransport_reset(void);
/* Open Transport for 68k code (ot_68k.c): the Shared Library Manager the glue finds, made
 * ready when 68k code asks Gestalt for Open Transport. */
void ot_68k_prepare(void);
void ot_68k_reset(void);
/* The Apple Shared Library Manager (aslm.c, aslm_ppc.c, aslm_root.c): its 68k global made
 * (the Expand Memory record's $10C), a run's state cleared; a 68k library's function by
 * set and name, loading its library (Open Transport's 68k STREAMS modules); whether a 68k
 * library exports a set; a 68k library's C routine called. */
void aslm_prepare68(void);
void aslm_reset(void);
void aslm_boot(void);
gaddr aslm_function68(const char *set, const char *name);
bool aslm_has_set68(const char *set);
uint32_t aslm_call68(gaddr code, int n, const uint32_t *args);
/* The root's function or class routine at an index for PowerPC callers (a transition
 * vector), 0 if not the root's ("!$fset", "!$dyna", "!$stdp", "!$plnt"). */
gaddr aslm_root_routine_ppc(const char *id, int index);
/* The root's routine for a stub of a kind (0 a class's destructor, 1 a constructor by its
 * place in the export table, 2 a virtual method by its vtable slot, 3 a function, 4 a
 * class's other method by its place in its list), 68k or PowerPC; 0 if none.  The root
 * classes' operations of task schedulers run at task time (SystemTask). */
gaddr aslm_root_export(const char *id, int kind, int index, bool ppc);
void aslm_task_time(void);
/* A routine 68k code gave Open Transport to call later is 68k code, whichever ISA the program runs. */
bool ot_is_68k_proc(gaddr p);
bool ot_68k_find(const char *name, char lib[64], int *index, char *conv, char sig[24], char *ret);
/* Open Transport's DNS queries ask this name server (an address and port) instead of the
 * host's; 0 undoes it (the tests', and a program's environment). */
void ot_inet_set_dns(uint32_t ip, uint16_t port);
void opentransport_poll(void);
bool mm_ctx_returned(void);
void mm_ctx_set_returned(bool r);
/* Calls into PowerPC code from native code under way (ppc_call), switched
 * with a thread's registers; a resumed thread's entry call going on. */
int mm_call_depth(void);
void mm_ctx_set_depth(int d);
uint32_t ppc_call_resume(void);
/* A PowerPC program's 68k code it called through CallUniversalProc at its
 * own level, run on the guest by machine_run's 68k processor (mixedmode.c):
 * whether one runs, its frame (switched with a thread's registers), and
 * whether the processor to run changed since last asked (the flags that
 * stopped the other cleared). */
bool mm_level_68k(void);
gaddr mm_level_ctx(void);
void mm_set_level_ctx(gaddr f);
bool mm_take_switch(void);
/* 68k traps run for PowerPC code under way (ppc_glue.c). */
int ppc_trap_depth(void);

#endif
