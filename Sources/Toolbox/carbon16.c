/*
 * CarbonLib 1.3 to 1.6's additions that no other Carbon file takes: the
 * Apple Event Manager's flattened descriptors (aem.c keeps the data), the
 * folder notifications, the Code Fragment Manager's bundle pre-locator,
 * control kinds and the Data Browser's header descriptions and edit text
 * (carbon_databrowser.c).  Those of a manager with a file of its own are
 * there: scraps by name (carbon_scrap.c), help tags and the theme's
 * identifier (carbon_ui.c), window groups (carbon_wgroup.c) and the rest.
 * And Mac OS 9's Power Manager 2.1 device and power source calls.
 */
#include <stdint.h>
#include <string.h>

#include "ppc_bridge.h"
#include "tb_internal.h"

#define R(n) (c->gpr[3 + (n)])
#define RETURN(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; } while (0)

#define TAG(a, b, d, e) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(d) << 8 | (uint32_t)(e))

/* ---- AEDataModel.h (CarbonLib 1.6) ---- */

static void AEInitializeDesc(ppc_cpu *c)
{
    if (R(0))
        tb_AEInitializeDesc(R(0));
    c->pc = c->lr;
}

static void AECheckIsRecord(ppc_cpu *c) { RETURN(R(0) && tb_AECheckIsRecord(R(0))); }
static void AESizeOfFlattenedDesc(ppc_cpu *c) { RETURN(tb_AESizeOfFlattenedDesc(R(0))); }
static void AEFlattenDesc(ppc_cpu *c) { RETURN((int32_t)tb_AEFlattenDesc(R(0), R(1), (int32_t)R(2), R(3))); }
static void AEUnflattenDesc(ppc_cpu *c) { RETURN((int32_t)tb_AEUnflattenDesc(R(0), R(1))); }

/* ---- Folders.h: folder notifications (CarbonLib 1.5) ----
 * FNNotify(ref, message, flags), FNNotifyByPath(path, message, flags) and
 * FNNotifyAll(message, flags) tell those watching that a folder changed.
 * Mac OS 9 had no subscriptions (FNSubscribe is Mac OS X's), so there is
 * no one to tell; the arguments are checked as CarbonLib checked them.
 * kFNDirectoryModifiedMessage is the only message. */
enum { kFNDirectoryModifiedMessage = 1 };

static void FNNotify(ppc_cpu *c) { RETURN(!R(0) || R(1) != kFNDirectoryModifiedMessage ? paramErr : noErr); }
static void FNNotifyByPath(ppc_cpu *c) { RETURN(!R(0) || R(1) != kFNDirectoryModifiedMessage ? paramErr : noErr); }
static void FNNotifyAll(ppc_cpu *c) { RETURN(R(0) != kFNDirectoryModifiedMessage ? paramErr : noErr); }

/* ---- CodeFragments.h (CarbonLib 1.1) ----
 * ConvertBundlePreLocator(initBlock): a fragment loaded from a CFBundle
 * on Mac OS X has a pre-locator its initialization routine converts to a
 * locator it can use.  Fragments here come from data forks and resources,
 * whose locators are usable as they are: nothing to convert. */
static void ConvertBundlePreLocator(ppc_cpu *c) { RETURN(R(0) ? noErr : paramErr); }

/* ---- Controls.h: GetControlKind (CarbonLib 1.5) ----
 * The kind of a control by its definition: Apple's ('appl') kinds, by
 * the CDEF its procID names, for the standard ones; a definition of the
 * program's own has signature and kind 0. */
static const struct { int16_t cdef, var; uint32_t kind; } kinds[] = {
    { 0, 0, TAG('p', 'u', 's', 'h') }, { 0, 1, TAG('c', 'h', 'e', 'k') }, { 0, 2, TAG('r', 'd', 'i', 'o') },
    { 1, -1, TAG('s', 'b', 'a', 'r') }, { 63, -1, TAG('p', 'o', 'p', 'b') }, { 2, -1, TAG('b', 'e', 'v', 'l') },
    { 3, -1, TAG('s', 'l', 'd', 'r') }, { 4, -1, TAG('d', 'i', 's', 'c') }, { 5, 0, TAG('p', 'r', 'g', 'b') },
    { 5, 1, TAG('r', 'e', 'l', 'b') }, { 6, -1, TAG('l', 'a', 'r', 'r') }, { 7, -1, TAG('c', 'a', 'r', 'r') },
    { 8, -1, TAG('t', 'a', 'b', 's') }, { 9, -1, TAG('s', 'e', 'p', 'a') }, { 10, 0, TAG('g', 'r', 'p', 'b') },
    { 10, 1, TAG('c', 'g', 'r', 'p') }, { 10, 2, TAG('p', 'g', 'r', 'p') }, { 10, 4, TAG('g', 'r', 'p', 'b') },
    { 10, 5, TAG('c', 'g', 'r', 'p') }, { 10, 6, TAG('p', 'g', 'r', 'p') }, { 11, -1, TAG('w', 'e', 'l', 'l') },
    { 12, -1, TAG('p', 'a', 'r', 'r') }, { 14, -1, TAG('p', 'l', 'a', 'c') }, { 15, -1, TAG('c', 'l', 'c', 'k') },
    { 16, -1, TAG('u', 'p', 'a', 'n') }, { 17, -1, TAG('e', 't', 'x', 't') }, { 18, -1, TAG('s', 't', 'x', 't') },
    { 19, -1, TAG('p', 'i', 'c', 't') }, { 20, -1, TAG('i', 'c', 'o', 'n') }, { 21, -1, TAG('w', 'h', 'e', 'd') },
    { 22, -1, TAG('l', 'b', 'o', 'x') }, { 23, 0, TAG('p', 'u', 's', 'h') }, { 23, 1, TAG('c', 'h', 'e', 'k') },
    { 23, 2, TAG('r', 'd', 'i', 'o') }, { 23, 6, TAG('p', 'u', 's', 'h') }, { 23, 7, TAG('p', 'u', 's', 'h') },
    { 24, -1, TAG('s', 'b', 'a', 'r') }, { 25, -1, TAG('p', 'o', 'p', 'b') }, { 26, -1, TAG('r', 'g', 'r', 'p') },
};

bool databrowser_is(gaddr ch);

static void GetControlKind(ppc_cpu *c)
{
    gaddr ch = R(0), out = R(1);
    ctl_info *ci = ch ? ctl_find(ch) : NULL;
    if (!ci) {
        RETURN(-30584); /* errUnknownControl */
        return;
    }
    if (!out) {
        RETURN(paramErr);
        return;
    }
    uint32_t sig = 0, kind = 0;
    if (databrowser_is(ch)) {
        sig = TAG('a', 'p', 'p', 'l'), kind = TAG('d', 'a', 't', 'b');
    } else {
        int var = ci->var & 7;
        for (unsigned i = 0; i < sizeof kinds / sizeof kinds[0] && !kind; i++)
            if (kinds[i].cdef == ci->cdef && (kinds[i].var < 0 || kinds[i].var == (ci->cdef == 0 ? var & 3 : var)))
                sig = TAG('a', 'p', 'p', 'l'), kind = kinds[i].kind;
    }
    wr32(out, sig);
    wr32(out + 4, kind);
    RETURN(noErr);
}

/* ---- The Data Browser (CarbonLib 1.5) ---- */

int32_t tb_GetDataBrowserListViewHeaderDesc(gaddr ch, uint32_t prop, gaddr desc);
int32_t tb_SetDataBrowserListViewHeaderDesc(gaddr ch, uint32_t prop, gaddr desc);
int32_t tb_CopyDataBrowserEditText(gaddr ch, gaddr out);

static void GetDataBrowserListViewHeaderDesc(ppc_cpu *c) { RETURN(tb_GetDataBrowserListViewHeaderDesc(R(0), R(1), R(2))); }
static void SetDataBrowserListViewHeaderDesc(ppc_cpu *c) { RETURN(tb_SetDataBrowserListViewHeaderDesc(R(0), R(1), R(2))); }
static void CopyDataBrowserEditText(ppc_cpu *c) { RETURN(tb_CopyDataBrowserEditText(R(0), R(1))); }

/* ---- Power.h: Power Manager 2.1's device and power source calls
 * (PowerMgrLib, DriverServicesLib; Mac OS 9) ----
 * The machine is a desktop with nothing to power manage (power.c): no
 * batteries, a processor that reports no temperature.  Device power
 * handlers and the levels set are kept by the device's registry entry;
 * power sources (a UPS's driver adds one) are kept and numbered; the
 * server mode, PCI power-off and wake-on-network switches are kept and
 * read back. */
enum { kPowerLevelOn = 0, MAX_POWER_DEVICES = 16, MAX_POWER_SOURCES = 8, PS_SIZE = 116 };
static struct {
    uint8_t entry[16]; /* RegEntryID */
    gaddr handler;
    uint32_t refcon;
    uint8_t level;
    bool used;
} power_devices[MAX_POWER_DEVICES];
static struct {
    int32_t id;
    uint8_t pb[PS_SIZE];
} power_sources[MAX_POWER_SOURCES];
static int32_t next_source;
static bool server_mode, pci_power_off_disabled;
static uint32_t wake_on_network;

static int power_device(gaddr entry)
{
    uint8_t e[16];
    if (!entry)
        return -1;
    gget(e, entry, 16);
    for (int i = 0; i < MAX_POWER_DEVICES; i++)
        if (power_devices[i].used && !memcmp(power_devices[i].entry, e, 16))
            return i;
    return -1;
}

/* AddDevicePowerHandler(regEntryID, handler, refCon, deviceType) */
static void AddDevicePowerHandler(ppc_cpu *c)
{
    if (!R(0) || !R(1)) {
        RETURN(paramErr);
        return;
    }
    int i = power_device(R(0));
    for (int k = 0; i < 0 && k < MAX_POWER_DEVICES; k++)
        if (!power_devices[k].used)
            i = k;
    if (i < 0) {
        RETURN(memFullErr);
        return;
    }
    gget(power_devices[i].entry, R(0), 16);
    power_devices[i].handler = R(1);
    power_devices[i].refcon = R(2);
    power_devices[i].used = true;
    RETURN(noErr);
}

static void RemoveDevicePowerHandler(ppc_cpu *c)
{
    int i = power_device(R(0));
    if (i >= 0)
        power_devices[i].used = false;
    RETURN(i >= 0 ? noErr : paramErr);
}

static void RemoveDevicePowerHandlerForProc(ppc_cpu *c)
{
    bool any = false;
    for (int i = 0; i < MAX_POWER_DEVICES; i++)
        if (power_devices[i].used && power_devices[i].handler == R(0))
            power_devices[i].used = false, any = true;
    RETURN(any ? noErr : paramErr);
}

static void GetDevicePowerLevel(ppc_cpu *c)
{
    int i = power_device(R(0));
    if (!R(1)) {
        RETURN(paramErr);
        return;
    }
    wr8(R(1), i >= 0 ? power_devices[i].level : kPowerLevelOn);
    RETURN(noErr);
}

static void SetDevicePowerLevel(ppc_cpu *c)
{
    int i = power_device(R(0));
    if (i < 0) {
        RETURN(paramErr);
        return;
    }
    power_devices[i].level = (uint8_t)R(1);
    RETURN(noErr);
}

/* UpdateDeviceActivity(regEntryID): the device is in use; nothing here
 * powers down for idleness. */
static void UpdateDeviceActivity(ppc_cpu *c) { RETURN(R(0) ? noErr : paramErr); }
static void IsPCIPowerOffDisabled(ppc_cpu *c) { RETURN(pci_power_off_disabled); }
static void EnablePCIPowerOff(ppc_cpu *c)
{
    pci_power_off_disabled = !(R(0) & 0xFF);
    c->pc = c->lr;
}
static void EnableServerMode(ppc_cpu *c)
{
    server_mode = (R(0) & 0xFF) != 0;
    c->pc = c->lr;
}
static void IsServerModeEnabled(ppc_cpu *c) { RETURN(server_mode); }
static void NumBatteriesInstalled(ppc_cpu *c) { RETURN(0); }
static void GetCoreProcessorTemperature(ppc_cpu *c) { RETURN(0); } /* no sensor */
static void GetWakeOnNetworkOptions(ppc_cpu *c) { RETURN(wake_on_network); }
static void SetWakeOnNetworkOptions(ppc_cpu *c)
{
    wake_on_network = R(0);
    c->pc = c->lr;
}
/* InPrivilegedMode(): application code is not supervisor code. */
static void InPrivilegedMode(ppc_cpu *c) { RETURN(0); }

/* AddPowerSource(pb): the source kept, its ID in the block's first word. */
static void AddPowerSource(ppc_cpu *c)
{
    if (!R(0)) {
        RETURN(paramErr);
        return;
    }
    for (int i = 0; i < MAX_POWER_SOURCES; i++)
        if (!power_sources[i].id) {
            power_sources[i].id = ++next_source;
            wr32(R(0), (uint32_t)power_sources[i].id);
            gget(power_sources[i].pb, R(0), PS_SIZE);
            RETURN(noErr);
            return;
        }
    RETURN(memFullErr);
}

static void RemovePowerSource(ppc_cpu *c)
{
    for (int i = 0; i < MAX_POWER_SOURCES; i++)
        if (power_sources[i].id && power_sources[i].id == (int32_t)R(0)) {
            power_sources[i].id = 0;
            RETURN(noErr);
            return;
        }
    RETURN(paramErr);
}

static void UpdatePowerSource(ppc_cpu *c)
{
    for (int i = 0; R(0) && i < MAX_POWER_SOURCES; i++)
        if (power_sources[i].id && power_sources[i].id == (int32_t)rd32(R(0))) {
            gget(power_sources[i].pb, R(0), PS_SIZE);
            RETURN(noErr);
            return;
        }
    RETURN(paramErr);
}

void carbon16_reset(void)
{
    memset(power_devices, 0, sizeof power_devices);
    memset(power_sources, 0, sizeof power_sources);
    next_source = 0;
    server_mode = pci_power_off_disabled = false;
    wake_on_network = 0;
}

const ppc_export carbon16_exports[] = {
    { "AECheckIsRecord", AECheckIsRecord },
    { "AddDevicePowerHandler", AddDevicePowerHandler },
    { "AddPowerSource", AddPowerSource },
    { "EnablePCIPowerOff", EnablePCIPowerOff },
    { "EnableServerMode", EnableServerMode },
    { "GetCoreProcessorTemperature", GetCoreProcessorTemperature },
    { "GetDevicePowerLevel", GetDevicePowerLevel },
    { "GetWakeOnNetworkOptions", GetWakeOnNetworkOptions },
    { "InPrivilegedMode", InPrivilegedMode },
    { "IsPCIPowerOffDisabled", IsPCIPowerOffDisabled },
    { "IsServerModeEnabled", IsServerModeEnabled },
    { "NumBatteriesInstalled", NumBatteriesInstalled },
    { "RemoveDevicePowerHandler", RemoveDevicePowerHandler },
    { "RemoveDevicePowerHandlerForProc", RemoveDevicePowerHandlerForProc },
    { "RemovePowerSource", RemovePowerSource },
    { "SetDevicePowerLevel", SetDevicePowerLevel },
    { "SetWakeOnNetworkOptions", SetWakeOnNetworkOptions },
    { "UpdateDeviceActivity", UpdateDeviceActivity },
    { "UpdatePowerSource", UpdatePowerSource },
    { "AEFlattenDesc", AEFlattenDesc },
    { "AEInitializeDesc", AEInitializeDesc },
    { "AESizeOfFlattenedDesc", AESizeOfFlattenedDesc },
    { "AEUnflattenDesc", AEUnflattenDesc },
    { "ConvertBundlePreLocator", ConvertBundlePreLocator },
    { "CopyDataBrowserEditText", CopyDataBrowserEditText },
    { "FNNotify", FNNotify },
    { "FNNotifyAll", FNNotifyAll },
    { "FNNotifyByPath", FNNotifyByPath },
    { "GetControlKind", GetControlKind },
    { "GetDataBrowserListViewHeaderDesc", GetDataBrowserListViewHeaderDesc },
    { "SetDataBrowserListViewHeaderDesc", SetDataBrowserListViewHeaderDesc },
};
const unsigned carbon16_export_count = sizeof carbon16_exports / sizeof carbon16_exports[0];
