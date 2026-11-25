/*
 * CarbonLib 1.4's window groups (MacWindows.h) and 1.5's activation
 * scopes.  A group holds windows and other groups, with attributes, a
 * level, a name, an owner window and a retain count; every window is in
 * one, its class's standard group until the program puts it in another.
 * The root group holds the class groups and the groups a program makes.
 *
 * What the groups do here, in the Window Manager (wm.c calls in):
 *   levels       a window brought to the front stays behind the windows
 *                of groups of a higher level (a group's level is that of
 *                its ancestor under the root);
 *   layer together, select as layer
 *                a window of such a group brought to the front brings the
 *                group's other windows (select as layer: its subgroups'
 *                too) up behind it, in their order;
 *   move together
 *                a window of such a group moved moves the others with it;
 *   hide on collapse
 *                a window of such a group collapsed hides the others, and
 *                they show again when it expands.
 * Until a program makes or changes a group, the classes' groups only
 * record membership, and windows layer as the Window Manager has always
 * layered them (floating windows above the rest).  Shared activation is
 * kept as an attribute: the Window Manager here activates one window.
 */
#include <stdlib.h>
#include <string.h>

#define CARBON_HI_EXPORTS
#include "carbon_hi.h"
#include "qd_internal.h"
#include "tb_internal.h"

enum { errInvalidWindowRef = -5600, windowGroupInvalidErr = -5616 };
enum {
    kWindowGroupAttrSelectAsLayer = 1 << 0, kWindowGroupAttrMoveTogether = 1 << 1,
    kWindowGroupAttrLayerTogether = 1 << 2, kWindowGroupAttrSharedActivation = 1 << 3,
    kWindowGroupAttrHideOnCollapse = 1 << 4,
    ALL_ATTRS = 0x1F,
};
enum {
    kWindowGroupContentsReturnWindows = 1 << 0, kWindowGroupContentsRecurse = 1 << 1,
    kWindowGroupContentsVisible = 1 << 2,
};
enum { kWindowActivationScopeNone = 0, kWindowActivationScopeIndependent = 1, kWindowActivationScopeAll = 2 };
enum {
    kAlertWindowClass = 1, kMovableAlertWindowClass, kModalWindowClass, kMovableModalWindowClass,
    kFloatingWindowClass, kDocumentWindowClass, kDesktopWindowClass, kUtilityWindowClass, kHelpWindowClass = 10,
    kSheetWindowClass, kToolbarWindowClass, kPlainWindowClass, kOverlayWindowClass, kSheetAlertWindowClass,
    kAltPlainWindowClass, NCLASSES = 17,
};
/* CGWindowLevel.h's levels, which the class groups have. */
enum {
    kCGDesktopWindowLevel = -2147483623, kCGNormalWindowLevel = 0, kCGFloatingWindowLevel = 3,
    kCGModalPanelWindowLevel = 8, kCGUtilityWindowLevel = 19, kCGHelpWindowLevel = 200,
};

#define GROUP_TAG 0x57470000u /* 'WG' and the index */
enum { MAX_GROUPS = 256, MAX_MEMBERS = 512 };

typedef struct {
    bool used;
    uint32_t attrs;
    int32_t level;
    uint32_t retain;
    int parent;     /* an index; -1 for the root */
    uint32_t order; /* among its siblings: higher is in front */
    gaddr owner;
    gaddr name;     /* a CFString, retained */
    bool hidden_by_collapse;
} wgroup;

static wgroup groups[MAX_GROUPS]; /* 0 is the root */
static int class_group[NCLASSES];
static struct {
    gaddr w;
    int group;
    uint32_t scope;
    bool has_scope;
    bool hidden_by_group;
} members[MAX_MEMBERS];
static uint32_t next_order;
static bool groups_used; /* a program made or changed a group */
static bool in_hook;

void carbonwg_reset(void)
{
    memset(groups, 0, sizeof groups);
    memset(class_group, 0, sizeof class_group);
    memset(members, 0, sizeof members);
    next_order = 0;
    groups_used = in_hook = false;
}

static wgroup *root(void)
{
    if (!groups[0].used) {
        groups[0] = (wgroup){ .used = true, .retain = 1, .parent = -1, .level = kCGNormalWindowLevel };
    }
    return &groups[0];
}

static gaddr ref_of(int i) { return GROUP_TAG | (uint32_t)(i + 1); }

static int index_of(gaddr ref)
{
    uint32_t i = (ref & 0xFFFF) - 1;
    if ((ref & 0xFFFF0000u) != GROUP_TAG || i >= MAX_GROUPS)
        return -1;
    root();
    return groups[i].used ? (int)i : -1;
}

static int new_group(uint32_t attrs, int32_t level, int parent)
{
    root();
    for (int i = 1; i < MAX_GROUPS; i++)
        if (!groups[i].used) {
            groups[i] = (wgroup){ .used = true, .attrs = attrs, .level = level, .retain = 1, .parent = parent,
                                  .order = ++next_order };
            return i;
        }
    return -1;
}

static int32_t class_level(uint32_t cls)
{
    switch (cls) {
    case kAlertWindowClass:
    case kMovableAlertWindowClass:
    case kModalWindowClass:
    case kMovableModalWindowClass: return kCGModalPanelWindowLevel;
    case kFloatingWindowClass: return kCGFloatingWindowLevel;
    case kUtilityWindowClass: return kCGUtilityWindowLevel;
    case kHelpWindowClass: return kCGHelpWindowLevel;
    case kDesktopWindowClass: return kCGDesktopWindowLevel;
    default: return kCGNormalWindowLevel;
    }
}

/* A class's standard group, made when first wanted. */
static int group_of_class(uint32_t cls)
{
    if (cls >= NCLASSES)
        return -1;
    if (!class_group[cls] || !groups[class_group[cls]].used) {
        int g = new_group(0, class_level(cls), 0);
        if (g < 0)
            return -1;
        groups[g].retain = 0x7FFFFFFF; /* the system's: never let go */
        class_group[cls] = g;
    }
    return class_group[cls];
}

static uint32_t class_of(gaddr w)
{
    gaddr v = tb_NewPtr(4, false, true);
    uint32_t cls = kDocumentWindowClass;
    if (v && tb_GetWindowClass(w, v) == noErr)
        cls = rd32(v);
    if (v)
        tb_DisposePtr(v);
    return cls;
}

static int member_index(gaddr w, bool create)
{
    int free_slot = -1;
    for (int i = 0; i < MAX_MEMBERS; i++) {
        if (members[i].w == w)
            return i;
        if (!members[i].w && free_slot < 0)
            free_slot = i;
    }
    if (!create || free_slot < 0)
        return -1;
    memset(&members[free_slot], 0, sizeof members[free_slot]);
    members[free_slot].w = w;
    members[free_slot].group = -1;
    return free_slot;
}

/* The group a window is in: the one the program put it in, else its
 * class's. */
static int window_group(gaddr w)
{
    int m = member_index(w, false);
    if (m >= 0 && members[m].group >= 0 && groups[members[m].group].used)
        return members[m].group;
    return group_of_class(class_of(w));
}

static bool group_within(int g, int ancestor)
{
    for (int i = g; i >= 0; i = groups[i].parent)
        if (i == ancestor)
            return true;
    return false;
}

/* A group's level: its ancestor's under the root. */
static int32_t effective_level(int g)
{
    while (g > 0 && groups[g].parent > 0)
        g = groups[g].parent;
    return g >= 0 ? groups[g].level : kCGNormalWindowLevel;
}

/* The windows of a group (with its subgroups' if deep), front first. */
static int group_windows(int g, bool deep, bool visible_only, gaddr *out, int max)
{
    int n = 0;
    for (gaddr w = rd32(LM_WindowList); w && n < max; w = WindowRecord_nextWindow(w)) {
        int wg = window_group(w);
        if (wg < 0 || !(wg == g || (deep && group_within(wg, g))))
            continue;
        if (visible_only && !WindowRecord_visible(w))
            continue;
        out[n++] = w;
    }
    return n;
}

/* A group's child groups, front (highest order) first. */
static int child_groups(int g, bool deep, int *out, int max)
{
    int n = 0;
    for (int i = 1; i < MAX_GROUPS; i++)
        if (groups[i].used && (deep ? i != g && group_within(i, g) : groups[i].parent == g) && n < max)
            out[n++] = i;
    for (int a = 1; a < n; a++) /* by order, highest first */
        for (int b = a; b > 0 && groups[out[b]].order > groups[out[b - 1]].order; b--) {
            int t = out[b];
            out[b] = out[b - 1];
            out[b - 1] = t;
        }
    return n;
}

static void release_group(int g)
{
    if (g <= 0 || groups[g].retain == 0x7FFFFFFF)
        return;
    if (--groups[g].retain)
        return;
    /* Its windows go back to their classes' groups, its groups to its
     * parent. */
    for (int i = 0; i < MAX_MEMBERS; i++)
        if (members[i].w && members[i].group == g)
            members[i].group = -1;
    for (int i = 1; i < MAX_GROUPS; i++)
        if (groups[i].used && groups[i].parent == g)
            groups[i].parent = groups[g].parent >= 0 ? groups[g].parent : 0;
    if (groups[g].name)
        hi_cf_release(groups[g].name);
    memset(&groups[g], 0, sizeof groups[g]);
}

/* ---- The Window Manager's side ---- */

/* A window brought to the front (SelectWindow, BringToFront): behind the
 * windows of higher levels, and its group's windows brought up behind it
 * when the group layers together. */
void carbonwg_brought_front(gaddr w)
{
    if (!groups_used || in_hook || !w)
        return;
    in_hook = true;
    int g = window_group(w);
    int32_t level = effective_level(g);
    gaddr above = 0;
    for (gaddr x = rd32(LM_WindowList); x; x = WindowRecord_nextWindow(x))
        if (x != w && effective_level(window_group(x)) > level)
            above = x;
    if (above)
        tb_SendBehind(w, above);
    if (g > 0 && (groups[g].attrs & (kWindowGroupAttrLayerTogether | kWindowGroupAttrSelectAsLayer))) {
        gaddr ws[64];
        int n = group_windows(g, (groups[g].attrs & kWindowGroupAttrSelectAsLayer) != 0, false, ws, 64);
        gaddr behind = w;
        for (int i = 0; i < n; i++)
            if (ws[i] != w) {
                tb_SendBehind(ws[i], behind);
                behind = ws[i];
            }
    }
    in_hook = false;
}

/* A window moved by (dh, dv): the others of a group that moves together
 * moved as much. */
void carbonwg_moved(gaddr w, int dh, int dv)
{
    if (!groups_used || in_hook || (!dh && !dv))
        return;
    int g = window_group(w);
    if (g <= 0 || !(groups[g].attrs & kWindowGroupAttrMoveTogether))
        return;
    in_hook = true;
    gaddr ws[64];
    int n = group_windows(g, true, false, ws, 64);
    for (int i = 0; i < n; i++) {
        if (ws[i] == w)
            continue;
        qrect r = wm_global_content(ws[i]);
        tb_MoveWindow(ws[i], (int16_t)(r.left + dh), (int16_t)(r.top + dv), 0);
    }
    in_hook = false;
}

/* A window collapsed or expanded: a group that hides on collapse hides
 * its other windows with it, and shows them again. */
void carbonwg_collapsed(gaddr w, bool collapsed)
{
    if (!groups_used || in_hook)
        return;
    int g = window_group(w);
    if (g <= 0 || !(groups[g].attrs & kWindowGroupAttrHideOnCollapse))
        return;
    in_hook = true;
    gaddr ws[64];
    int n = group_windows(g, true, false, ws, 64);
    for (int i = 0; i < n; i++) {
        int m = ws[i] == w ? -1 : member_index(ws[i], collapsed);
        if (m < 0)
            continue;
        if (collapsed && WindowRecord_visible(ws[i])) {
            members[m].hidden_by_group = true;
            tb_HideWindow(ws[i]);
        } else if (!collapsed && members[m].hidden_by_group) {
            members[m].hidden_by_group = false;
            tb_ShowWindow(ws[i]);
        }
    }
    in_hook = false;
}

/* A window gone: out of its group; a group it owned has no owner. */
void carbonwg_forget(gaddr w)
{
    int m = member_index(w, false);
    if (m >= 0)
        memset(&members[m], 0, sizeof members[m]);
    for (int i = 0; i < MAX_GROUPS; i++)
        if (groups[i].used && groups[i].owner == w)
            groups[i].owner = 0;
}

/* ---- The calls ---- */

#define GROUP_ARG(g, n)              \
    int g = index_of(R(n));          \
    if (g < 0) {                     \
        RETURN(windowGroupInvalidErr); \
        return;                      \
    }

/* CreateWindowGroup(attributes, outGroup) */
static void wg_CreateWindowGroup(ppc_cpu *c)
{
    if (!R(1) || (R(0) & ~(uint32_t)ALL_ATTRS)) {
        RETURN(paramErr);
        return;
    }
    int g = new_group(R(0), kCGNormalWindowLevel, 0);
    if (g < 0) {
        RETURN(memFullErr);
        return;
    }
    groups_used = true;
    wr32(R(1), ref_of(g));
    RETURN(noErr);
}

static void wg_RetainWindowGroup(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    if (groups[g].retain != 0x7FFFFFFF)
        groups[g].retain++;
    RETURN(noErr);
}

static void wg_ReleaseWindowGroup(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    release_group(g);
    RETURN(noErr);
}

static void wg_GetWindowGroupRetainCount(ppc_cpu *c)
{
    int g = index_of(R(0));
    RETURN(g < 0 ? 0 : groups[g].retain == 0x7FFFFFFF ? 1 : groups[g].retain);
}

/* GetWindowGroupOfClass(windowClass): the class's group; the root group
 * for kAllWindowClasses. */
static void wg_GetWindowGroupOfClass(ppc_cpu *c)
{
    root();
    if (R(0) == 0xFFFFFFFFu) {
        RETURN(ref_of(0));
        return;
    }
    int g = group_of_class(R(0));
    RETURN(g < 0 ? 0 : ref_of(g));
}

static void wg_SetWindowGroupName(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    if (!R(1)) {
        RETURN(paramErr);
        return;
    }
    if (groups[g].name)
        hi_cf_release(groups[g].name);
    hi_cf_retain(R(1));
    groups[g].name = R(1);
    RETURN(noErr);
}

/* CopyWindowGroupName(group, outName): a retained name, or "" when it has none. */
static void wg_CopyWindowGroupName(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    if (!R(1)) {
        RETURN(paramErr);
        return;
    }
    if (groups[g].name)
        hi_cf_retain(groups[g].name);
    wr32(R(1), groups[g].name ? groups[g].name : carbon_cfstring_from_text((const uint8_t *)"", 0));
    RETURN(noErr);
}

static void wg_GetWindowGroupAttributes(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    if (R(1))
        wr32(R(1), groups[g].attrs);
    RETURN(noErr);
}

static void wg_ChangeWindowGroupAttributes(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    if ((R(1) | R(2)) & ~(uint32_t)ALL_ATTRS) {
        RETURN(paramErr);
        return;
    }
    groups[g].attrs = (groups[g].attrs | R(1)) & ~R(2);
    groups_used = true;
    RETURN(noErr);
}

static void wg_SetWindowGroupLevel(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    groups[g].level = (int32_t)R(1);
    groups_used = true;
    RETURN(noErr);
}

static void wg_GetWindowGroupLevel(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    if (!R(1)) {
        RETURN(paramErr);
        return;
    }
    wr32(R(1), (uint32_t)groups[g].level);
    RETURN(noErr);
}

/* SendWindowGroupBehind(group, behindGroup): among their siblings, just
 * behind the other (with its windows behind the other's). */
static void wg_SendWindowGroupBehind(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    GROUP_ARG(b, 1);
    if (g == b || groups[g].parent != groups[b].parent) {
        RETURN(paramErr);
        return;
    }
    for (int i = 1; i < MAX_GROUPS; i++) /* make room below the other */
        if (groups[i].used && groups[i].parent == groups[b].parent && groups[i].order < groups[b].order && i != g)
            groups[i].order--;
    groups[g].order = groups[b].order - 1;
    gaddr ws[64], bs[64];
    int nb = group_windows(b, true, false, bs, 64), n = group_windows(g, true, false, ws, 64);
    gaddr behind = 0;
    for (int i = 0; i < nb; i++)
        behind = bs[i]; /* the other's hindmost */
    for (int i = 0; behind && i < n; i++) {
        tb_SendBehind(ws[i], behind);
        behind = ws[i];
    }
    groups_used = true;
    RETURN(noErr);
}

static void wg_GetWindowGroup(ppc_cpu *c)
{
    if (!wm_is_window(R(0))) {
        RETURN(0);
        return;
    }
    int g = window_group(R(0));
    RETURN(g < 0 ? 0 : ref_of(g));
}

static void wg_SetWindowGroup(ppc_cpu *c)
{
    if (!wm_is_window(R(0))) {
        RETURN(errInvalidWindowRef);
        return;
    }
    GROUP_ARG(g, 1);
    int m = member_index(R(0), true);
    if (m < 0) {
        RETURN(memFullErr);
        return;
    }
    members[m].group = g;
    groups_used = true;
    carbonwg_brought_front(R(0)); /* its new level */
    RETURN(noErr);
}

static void wg_IsWindowContainedInGroup(ppc_cpu *c)
{
    int g = index_of(R(1));
    RETURN(g >= 0 && wm_is_window(R(0)) && group_within(window_group(R(0)), g));
}

static void wg_GetWindowGroupParent(ppc_cpu *c)
{
    int g = index_of(R(0));
    RETURN(g > 0 && groups[g].parent >= 0 ? ref_of(groups[g].parent) : 0);
}

static void wg_SetWindowGroupParent(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    GROUP_ARG(p, 1);
    if (g == 0 || group_within(p, g)) { /* no loops */
        RETURN(paramErr);
        return;
    }
    groups[g].parent = p;
    groups[g].order = ++next_order;
    groups_used = true;
    RETURN(noErr);
}

/* GetWindowGroupSibling(group, next): the sibling behind it (next) or in
 * front of it. */
static void wg_GetWindowGroupSibling(ppc_cpu *c)
{
    int g = index_of(R(0));
    if (g <= 0) {
        RETURN(0);
        return;
    }
    bool next = (R(1) & 0xFF) != 0;
    int best = -1;
    for (int i = 1; i < MAX_GROUPS; i++) {
        if (!groups[i].used || i == g || groups[i].parent != groups[g].parent)
            continue;
        bool ok = next ? groups[i].order < groups[g].order : groups[i].order > groups[g].order;
        if (ok && (best < 0 || (next ? groups[i].order > groups[best].order : groups[i].order < groups[best].order)))
            best = i;
    }
    RETURN(best < 0 ? 0 : ref_of(best));
}

static void wg_GetWindowGroupOwner(ppc_cpu *c)
{
    int g = index_of(R(0));
    RETURN(g < 0 ? 0 : groups[g].owner);
}

static void wg_SetWindowGroupOwner(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    if (R(1) && !wm_is_window(R(1))) {
        RETURN(errInvalidWindowRef);
        return;
    }
    groups[g].owner = R(1);
    RETURN(noErr);
}

/* The contents: windows (kWindowGroupContentsReturnWindows) or groups,
 * the subgroups' too with kWindowGroupContentsRecurse, only visible
 * windows with kWindowGroupContentsVisible; front first. */
static int contents(int g, uint32_t options, uint32_t *out, int max)
{
    bool deep = (options & kWindowGroupContentsRecurse) != 0;
    if (options & kWindowGroupContentsReturnWindows) {
        gaddr ws[MAX_MEMBERS];
        int n = group_windows(g, deep, (options & kWindowGroupContentsVisible) != 0, ws, max < MAX_MEMBERS ? max : MAX_MEMBERS);
        for (int i = 0; i < n; i++)
            out[i] = ws[i];
        return n;
    }
    int gs[MAX_GROUPS];
    int n = child_groups(g, deep, gs, max < MAX_GROUPS ? max : MAX_GROUPS);
    for (int i = 0; i < n; i++)
        out[i] = ref_of(gs[i]);
    return n;
}

static void wg_CountWindowGroupContents(ppc_cpu *c)
{
    int g = index_of(R(0));
    uint32_t items[MAX_MEMBERS];
    RETURN(g < 0 ? 0 : (uint32_t)contents(g, R(1), items, MAX_MEMBERS));
}

/* GetWindowGroupContents(group, options, allowedItems, outNumItems, items) */
static void wg_GetWindowGroupContents(ppc_cpu *c)
{
    GROUP_ARG(g, 0);
    uint32_t items[MAX_MEMBERS];
    int n = contents(g, R(1), items, MAX_MEMBERS);
    uint32_t k = 0;
    for (; k < (uint32_t)n && k < R(2); k++)
        if (R(4))
            wr32(R(4) + 4 * k, items[k]);
    if (R(3))
        wr32(R(3), k);
    RETURN(noErr);
}

static void print_group(int g, int depth)
{
    char name[256] = "";
    if (groups[g].name) {
        uint8_t p[256];
        carbon_cfstring_to_pstr(groups[g].name, p);
        memcpy(name, p + 1, p[0]);
        name[p[0]] = 0;
    }
    log_printf("%*sgroup %08X \"%s\" level %d attributes %X retain %u owner %08X\n", depth * 2, "", ref_of(g), name,
               groups[g].level, groups[g].attrs, groups[g].retain, groups[g].owner);
    gaddr ws[64];
    int n = group_windows(g, false, false, ws, 64);
    for (int i = 0; i < n; i++)
        log_printf("%*swindow %08X\n", depth * 2 + 2, "", ws[i]);
    int gs[MAX_GROUPS];
    int k = child_groups(g, false, gs, MAX_GROUPS);
    for (int i = 0; i < k; i++)
        print_group(gs[i], depth + 1);
}

static void wg_DebugPrintWindowGroup(ppc_cpu *c)
{
    int g = index_of(R(0));
    if (g >= 0)
        print_group(g, 0);
    DONE();
}

static void wg_DebugPrintAllWindowGroups(ppc_cpu *c)
{
    root();
    print_group(0, 0);
    DONE();
}

/* ---- Activation scopes (CarbonLib 1.5) ---- */

static uint32_t default_scope(gaddr w)
{
    uint32_t cls = class_of(w);
    return cls == kFloatingWindowClass ? kWindowActivationScopeNone
         : cls == kUtilityWindowClass ? kWindowActivationScopeIndependent
                                      : kWindowActivationScopeAll;
}

static void wg_SetWindowActivationScope(ppc_cpu *c)
{
    if (!wm_is_window(R(0))) {
        RETURN(errInvalidWindowRef);
        return;
    }
    if (R(1) > kWindowActivationScopeAll) {
        RETURN(paramErr);
        return;
    }
    int m = member_index(R(0), true);
    if (m < 0) {
        RETURN(memFullErr);
        return;
    }
    members[m].scope = R(1);
    members[m].has_scope = true;
    RETURN(noErr);
}

static void wg_GetWindowActivationScope(ppc_cpu *c)
{
    if (!wm_is_window(R(0))) {
        RETURN(errInvalidWindowRef);
        return;
    }
    if (!R(1)) {
        RETURN(paramErr);
        return;
    }
    int m = member_index(R(0), false);
    wr32(R(1), m >= 0 && members[m].has_scope ? members[m].scope : default_scope(R(0)));
    RETURN(noErr);
}

const ppc_export carbonwg_exports[] = {
    { "ChangeWindowGroupAttributes", wg_ChangeWindowGroupAttributes },
    { "CopyWindowGroupName", wg_CopyWindowGroupName },
    { "CountWindowGroupContents", wg_CountWindowGroupContents },
    { "CreateWindowGroup", wg_CreateWindowGroup },
    { "DebugPrintAllWindowGroups", wg_DebugPrintAllWindowGroups },
    { "DebugPrintWindowGroup", wg_DebugPrintWindowGroup },
    { "GetWindowActivationScope", wg_GetWindowActivationScope },
    { "GetWindowGroup", wg_GetWindowGroup },
    { "GetWindowGroupAttributes", wg_GetWindowGroupAttributes },
    { "GetWindowGroupContents", wg_GetWindowGroupContents },
    { "GetWindowGroupLevel", wg_GetWindowGroupLevel },
    { "GetWindowGroupOfClass", wg_GetWindowGroupOfClass },
    { "GetWindowGroupOwner", wg_GetWindowGroupOwner },
    { "GetWindowGroupParent", wg_GetWindowGroupParent },
    { "GetWindowGroupRetainCount", wg_GetWindowGroupRetainCount },
    { "GetWindowGroupSibling", wg_GetWindowGroupSibling },
    { "IsWindowContainedInGroup", wg_IsWindowContainedInGroup },
    { "ReleaseWindowGroup", wg_ReleaseWindowGroup },
    { "RetainWindowGroup", wg_RetainWindowGroup },
    { "SendWindowGroupBehind", wg_SendWindowGroupBehind },
    { "SetWindowActivationScope", wg_SetWindowActivationScope },
    { "SetWindowGroup", wg_SetWindowGroup },
    { "SetWindowGroupLevel", wg_SetWindowGroupLevel },
    { "SetWindowGroupName", wg_SetWindowGroupName },
    { "SetWindowGroupOwner", wg_SetWindowGroupOwner },
    { "SetWindowGroupParent", wg_SetWindowGroupParent },
};
const unsigned carbonwg_export_count = sizeof carbonwg_exports / sizeof carbonwg_exports[0];
