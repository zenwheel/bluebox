/*
 * The Contextual Menu Manager's plug-ins: the files of type 'cmpi' in the
 * System Folder's Contextual Menu Items folder, each a fragment whose
 * 'cfrg' names its SOM class (an AbstractCMPlugin), loaded and made the
 * first time a program pops up a contextual menu, as the Manager loaded
 * them at startup.  Each is told its file (Initialize).  At each
 * ContextualMenuSelect every plug-in examines the selection
 * (ExamineContext), adding commands to a list: records with the item's
 * text ('pnam', keyAEName) and its command ID ('cmcd'), or a submenu's
 * text and its list of commands ('cmsb'), and in Mac OS 9's interface
 * attributes ('cmat').  Their items follow the program's own under a
 * line; a submenu is a menu of its own for the pop-up.  When one of them
 * is chosen its plug-in carries it out (HandleSelection) and the program
 * is told nothing was chosen; then every plug-in that examined cleans up
 * (PostMenuCleanup), and the menu is as the program made it.
 */
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "forks.h"
#include "som.h"
#include "tb_internal.h"

enum {
    CM_MAX_PLUGINS = 32, CM_MAX_ITEMS = 160, CM_MAX_SUBMENUS = 24, CM_SUBMENU_ID = 25344,
    keyAEName = 0x706E616D,                    /* 'pnam' */
    keyContextualMenuCommandID = 0x636D6364,   /* 'cmcd' */
    keyContextualMenuSubmenu = 0x636D7362,     /* 'cmsb' */
    keyContextualMenuAttributes = 0x636D6174,  /* 'cmat' */
    typeChar = 0x54455854, typeLongInteger = 0x6C6F6E67, typeAEList = 0x6C697374, typeWildCard = 0x2A2A2A2A,
    kMenuItemAttrDisabled = 1 << 2, kMenuItemAttrSeparator = 1 << 6, kMenuItemAttrSectionHeader = 1 << 9,
    CM_EXAMINE_TICKS = 30, CM_EXAMINE_ROUNDS = 8,
};

typedef struct {
    char file[64]; /* its name in the folder */
    gaddr obj;     /* the plug-in, 0 for one that would not load */
    gaddr spec;    /* its file's FSSpec, as Initialize was given */
    gaddr commands; /* the AEDescList it filled at this pop-up, 0 when none */
} cm_plugin;

static cm_plugin plugins[CM_MAX_PLUGINS];
static int nplugins;
static bool scanned;

/* What this pop-up added: the items (the menu's ID, the item, whose and
 * the command), the submenus made for it, and where its items start in
 * the program's menu. */
static struct {
    int16_t menu, item, plugin;
    int32_t command;
} items[CM_MAX_ITEMS];
static int nitems;
static gaddr submenus[CM_MAX_SUBMENUS];
static int nsubmenus;
static int16_t first_added, added;

void cm_plugins_reset(void)
{
    memset(plugins, 0, sizeof plugins);
    nplugins = 0;
    scanned = false;
    nitems = nsubmenus = 0;
    first_added = added = 0;
}

/* The next scan looks again (ReloadContextualMenuPlugins): plug-ins added
 * since are loaded; those loaded stay. */
void cm_plugins_rescan(void) { scanned = false; }

static uint32_t call(gaddr obj, int method, const uint32_t *args, int n)
{
    gaddr r = som_cm_plugin_routine(obj, method);
    if (!r)
        return 0;
    uint32_t a[8] = { obj, som_environment() };
    for (int i = 0; i < n && i < 6; i++)
        a[2 + i] = args[i];
    return ppc_call(r, a, 2 + n);
}

static bool known(const char *file)
{
    for (int i = 0; i < nplugins; i++)
        if (!strcmp(plugins[i].file, file))
            return true;
    return false;
}

/* An alias's target in the folder (an alias to a plug-in kept elsewhere). */
static bool alias_target(const char *path, char *out, size_t n)
{
    mac_file mf;
    char err[128];
    if (!appledouble_read(path, &mf, err, sizeof err))
        return false;
    bool ok = false;
    rsrc_index idx;
    if (mf.rsrc && rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count && !ok; i++)
            if (idx.entries[i].type == 0x616C6973u /* alis */)
                ok = alias_host_of_bytes(rsrc_data(mf.rsrc, &idx, &idx.entries[i]), idx.entries[i].data_len, path,
                                         out, n);
        rsrc_index_free(&idx);
    }
    mac_file_free(&mf);
    return ok;
}

static void load_plugin(const char *dir, const char *file)
{
    char path[1200], target[1024];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    mac_file mf;
    if (!appledouble_read_meta(path, &mf))
        return;
    const uint8_t *fi = mf.finder_info;
    bool alias = mf.has_finder_info && (fi[8] & 0x80);
    uint32_t type = mf.has_finder_info ? (uint32_t)fi[0] << 24 | fi[1] << 16 | fi[2] << 8 | fi[3] : 0;
    mac_file_free(&mf);
    if (alias) {
        if (!alias_target(path, target, sizeof target) || !appledouble_read_meta(target, &mf))
            return;
        fi = mf.finder_info;
        type = mf.has_finder_info ? (uint32_t)fi[0] << 24 | fi[1] << 16 | fi[2] << 8 | fi[3] : 0;
        mac_file_free(&mf);
        snprintf(path, sizeof path, "%s", target);
    }
    if (type != 0x636D7069u /* cmpi */ || nplugins >= CM_MAX_PLUGINS)
        return;
    cm_plugin *p = &plugins[nplugins++];
    memset(p, 0, sizeof *p);
    snprintf(p->file, sizeof p->file, "%s", file);
    char cls[64], err[256];
    if (cfm_load_plugin_file(path, cls, sizeof cls, err, sizeof err) < 0) {
        LOGF(LOG_UNIMPL, "Contextual Menu Manager: plug-in %s not loaded: %s\n", file, err);
        return;
    }
    gaddr obj = som_new_object_named(cls);
    if (!obj || !som_is_a_cm_plugin(obj)) {
        LOGF(LOG_UNIMPL, "Contextual Menu Manager: plug-in %s: no AbstractCMPlugin %s\n", file, cls);
        if (obj)
            som_free_object(obj);
        return;
    }
    p->spec = tb_NewPtr(70, true, true);
    if (p->spec)
        fm_spec_for_path(path, p->spec);
    int32_t r = (int32_t)call(obj, SOM_CM_INITIALIZE, (uint32_t[]){ p->spec }, 1);
    if (r) {
        LOGF(LOG_UNIMPL, "Contextual Menu Manager: plug-in %s's Initialize said %d: left out\n", file, (int)r);
        som_free_object(obj);
        return;
    }
    p->obj = obj;
    LOGF(LOG_SEG, "Contextual Menu Manager: plug-in %s (class %s)\n", file, cls);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The folder's plug-ins loaded, in the order of their names. */
static void scan(void)
{
    if (scanned)
        return;
    scanned = true;
    if (!cfm_ppc_cpu())
        return;
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/Contextual Menu Items", fm_system_folder_host());
    DIR *d = opendir(dir);
    if (!d)
        return;
    char *names[CM_MAX_PLUGINS * 2];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < CM_MAX_PLUGINS * 2)
        if (e->d_name[0] != '.' && !known(e->d_name))
            names[n++] = bb_strdup(e->d_name);
    closedir(d);
    qsort(names, (size_t)n, sizeof names[0], by_name);
    for (int i = 0; i < n; i++) {
        if (names[i])
            load_plugin(dir, names[i]);
        bb_free(names[i]);
    }
}

static gaddr pstr(const char *s, size_t n)
{
    gaddr p = tb_NewPtr(256, false, true);
    if (!p)
        return 0;
    if (n > 255)
        n = 255;
    wr8(p, (uint8_t)n);
    gput(p + 1, s, (uint32_t)n);
    return p;
}

/* A menu's ID: its MenuInfo's first field. */
static int16_t menu_id(gaddr mh) { return (int16_t)rd16(mem_strip(rd32(mh))); }

static int16_t free_menu_id(void)
{
    for (int16_t id = CM_SUBMENU_ID; id < CM_SUBMENU_ID + 512; id++) {
        bool ours = false;
        for (int i = 0; i < nsubmenus && !ours; i++)
            ours = submenus[i] && menu_id(submenus[i]) == id;
        if (!ours && !tb_GetMenuHandle(id))
            return id;
    }
    return 0;
}

static void add_commands(gaddr menu, gaddr list, int plugin, int depth);

/* One command record put at the menu's end. */
static void add_command(gaddr menu, gaddr rec, int plugin, int depth)
{
    gaddr buf = tb_NewPtr(260, false, true), type = tb_NewPtr(4, false, true), size = tb_NewPtr(4, false, true);
    gaddr sub = tb_NewPtr(8, false, true);
    if (!buf || !type || !size || !sub)
        goto out;
    char text[256] = "";
    if (!tb_AEGetParamPtr(rec, keyAEName, typeChar, type, buf, 255, size)) {
        uint32_t n = rd32(size) > 255 ? 255 : rd32(size);
        gget(text, buf, n);
        text[n] = 0;
    }
    int32_t attrs = 0, command = 0;
    if (!tb_AEGetParamPtr(rec, keyContextualMenuAttributes, typeLongInteger, type, buf, 4, size))
        attrs = (int32_t)rd32(buf);
    if (!tb_AEGetParamPtr(rec, keyContextualMenuCommandID, typeLongInteger, type, buf, 4, size))
        command = (int32_t)rd32(buf);
    bool has_sub = depth < 4 && !tb_AEGetParamDesc(rec, keyContextualMenuSubmenu, typeAEList, sub);
    int16_t at = (int16_t)tb_CountMItems(menu);
    bool line = (attrs & kMenuItemAttrSeparator) || !strcmp(text, "-");
    gaddr s = pstr(line ? "(-" : "x", line ? 2 : 1);
    if (s) {
        tb_InsertMenuItem(menu, s, at);
        if (!line) {
            gaddr t = pstr(text, strlen(text));
            if (t) {
                tb_SetMenuItemText(menu, at + 1, t);
                tb_DisposePtr(t);
            }
        }
        tb_DisposePtr(s);
    }
    int16_t item = at + 1;
    if (line || (attrs & (kMenuItemAttrDisabled | kMenuItemAttrSectionHeader)))
        tb_DisableItem(menu, item);
    if (has_sub) {
        int16_t id = nsubmenus < CM_MAX_SUBMENUS ? free_menu_id() : 0;
        gaddr title = pstr(text, strlen(text));
        gaddr m = id && title ? tb_NewMenu(id, title) : 0;
        if (title)
            tb_DisposePtr(title);
        if (m) {
            submenus[nsubmenus++] = m;
            tb_InsertMenu(m, -1);
            add_commands(m, sub, plugin, depth + 1);
            tb_CalcMenuSize(m);
            tb_SetMenuItemHierarchicalID(menu, item, id);
        }
        tb_AEDisposeDesc(sub);
    } else if (!line && nitems < CM_MAX_ITEMS) {
        items[nitems].menu = menu_id(menu);
        items[nitems].item = item;
        items[nitems].plugin = (int16_t)plugin;
        items[nitems].command = command;
        nitems++;
    }
out:
    if (buf)
        tb_DisposePtr(buf);
    if (type)
        tb_DisposePtr(type);
    if (size)
        tb_DisposePtr(size);
    if (sub)
        tb_DisposePtr(sub);
}

static void add_commands(gaddr menu, gaddr list, int plugin, int depth)
{
    gaddr count = tb_NewPtr(4, false, true), rec = tb_NewPtr(8, false, true), kw = tb_NewPtr(4, false, true);
    if (count && rec && kw && !tb_AECountItems(list, count))
        for (int32_t i = 1; i <= (int32_t)rd32(count); i++)
            if (!tb_AEGetNthDesc(list, i, typeWildCard, kw, rec)) {
                add_command(menu, rec, plugin, depth);
                tb_AEDisposeDesc(rec);
            }
    if (count)
        tb_DisposePtr(count);
    if (rec)
        tb_DisposePtr(rec);
    if (kw)
        tb_DisposePtr(kw);
}

/* Each plug-in examines the selection; their commands are put after the
 * program's items, under a line.  The number of items added. */
int cm_plugins_add(gaddr menu, gaddr selection)
{
    nitems = nsubmenus = 0;
    first_added = added = 0;
    scan();
    if (!menu || !rd32(menu))
        return 0;
    int16_t before = (int16_t)tb_CountMItems(menu);
    gaddr more = tb_NewPtr(2, false, true);
    for (int i = 0; i < nplugins; i++) {
        cm_plugin *p = &plugins[i];
        if (!p->obj)
            continue;
        p->commands = tb_NewPtr(8, true, true);
        if (!p->commands || tb_AECreateList(0, 0, 0, p->commands)) {
            p->commands = 0;
            continue;
        }
        /* A time to examine in, as the Manager gave (Trygve's plug-ins
         * take 0 as none and ask for more); asked again while a plug-in
         * wants more, up to a few times. */
        int32_t r = 0;
        for (int round = 0; round < CM_EXAMINE_ROUNDS; round++) {
            if (more)
                wr8(more, 0);
            r = (int32_t)call(p->obj, SOM_CM_EXAMINE_CONTEXT,
                              (uint32_t[]){ selection, CM_EXAMINE_TICKS, p->commands, more }, 4);
            if (r || !more || !rd8(more))
                break;
        }
        if (r)
            LOGF(LOG_UNIMPL, "Contextual Menu Manager: plug-in %s's ExamineContext said %d\n", p->file, (int)r);
        gaddr n = tb_NewPtr(4, false, true);
        if (!r && n && !tb_AECountItems(p->commands, n) && rd32(n)) {
            if (tb_CountMItems(menu) == before && before > 0) {
                gaddr line = pstr("(-", 2);
                if (line) {
                    tb_InsertMenuItem(menu, line, before);
                    tb_DisposePtr(line);
                }
            }
            add_commands(menu, p->commands, i, 0);
        }
        if (n)
            tb_DisposePtr(n);
    }
    if (more)
        tb_DisposePtr(more);
    first_added = (int16_t)(before + 1);
    added = (int16_t)(tb_CountMItems(menu) - before);
    return added;
}

/* After the pop-up: the menu as the program made it, the plug-in whose
 * item was chosen (result as PopUpMenuSelect gave it) told to carry it
 * out, and every plug-in that examined told to clean up.  Whether a
 * plug-in's item was chosen. */
bool cm_plugins_done(gaddr menu, uint32_t result, gaddr selection)
{
    int16_t id = (int16_t)(result >> 16), item = (int16_t)(result & 0xFFFF);
    int chosen = -1;
    if (item)
        for (int i = 0; i < nitems; i++)
            if (items[i].menu == id && items[i].item == item)
                chosen = i;
    for (int i = 0; menu && i < added; i++)
        tb_DeleteMenuItem(menu, first_added);
    if (menu && added)
        tb_CalcMenuSize(menu);
    for (int i = nsubmenus - 1; i >= 0; i--)
        if (submenus[i]) {
            tb_DeleteMenu(menu_id(submenus[i]));
            tb_DisposeMenu(submenus[i]);
        }
    nsubmenus = 0;
    added = 0;
    if (chosen >= 0) {
        cm_plugin *p = &plugins[items[chosen].plugin];
        if (p->obj)
            call(p->obj, SOM_CM_HANDLE_SELECTION, (uint32_t[]){ selection, (uint32_t)items[chosen].command }, 2);
    }
    for (int i = 0; i < nplugins; i++)
        if (plugins[i].commands) {
            if (plugins[i].obj)
                call(plugins[i].obj, SOM_CM_POST_MENU_CLEANUP, NULL, 0);
            tb_AEDisposeDesc(plugins[i].commands);
            tb_DisposePtr(plugins[i].commands);
            plugins[i].commands = 0;
        }
    nitems = 0;
    return chosen >= 0;
}

/* How many plug-ins are loaded and working. */
int cm_plugins_count(void)
{
    int n = 0;
    for (int i = 0; i < nplugins; i++)
        n += plugins[i].obj != 0;
    return n;
}
