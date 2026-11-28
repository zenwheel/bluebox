/*
 * SoundSprocket's library (SoundSprocketLib, Game Sprockets 1.7): the
 * listener and source objects a game places in its 3D world, and
 * SSpSource_CalcLocalization, which turns a source and a listener into
 * the SSpLocalizationData the game hands its sound channel with
 * SndSetInfo(siSSpLocalization).  The filter that hears it is the sound
 * channel's own (sound.c: distance, cone and azimuth panning).
 *
 * The objects live in guest memory (a pointer each, in the system heap),
 * so a hibernated game's listener and sources come back with it.  Every
 * float is a big-endian single, as the game's own:
 *   0 magic ('SSpL' or 'SSpS'), 4 position, 16 orientation, 28 up vector,
 *   40 velocity (as set), 52 the position at the last tick it changed,
 *   64 that tick, 68 whether there is one, 72 the velocity those changes
 *   make (what GetActualVelocity answers while no velocity is set);
 *   a listener's 84 medium, 88 humidity, 92 room size, 96 reflectivity,
 *   100 reverb attenuation, 104 meters per unit;
 *   a source's 84 CPU load, 88 mode, 92 reference distance, 96 length,
 *   100 width, 104 height, 108 cone angle, 112 cone attenuation (dB).
 *
 * The object's own frame is QuickDraw 3D's camera's: it faces -z with +y
 * up, and a transform (row vectors, translation in the last row) moves
 * it, so the transform's rows are the right, up and back axes and the
 * position.  Azimuth is positive to the listener's left, elevation up,
 * distance in meters (units times meters per unit) to the nearest point
 * of a source's box.
 */
#include <math.h>
#include <string.h>

#include "machine.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

#define R(n) (c->gpr[3 + (n)])
#define F(n) ((float)ppc_fpr(c, 1 + (n)))
#define RETURN(v) do { c->gpr[3] = (uint32_t)(int32_t)(v); c->pc = c->lr; return; } while (0)

enum {
    kSSpInternalErr = -30340, kSSpParallelUpVectorErr = -30343, kSSpScaleToZeroErr = -30344,
    MAGIC_L = 0x5353704Cu, MAGIC_S = 0x53537053u,
    O_POS = 4, O_ORIENT = 16, O_UP = 28, O_VEL = 40, O_LASTPOS = 52, O_LASTTICK = 64, O_HAVELAST = 68,
    O_CALCVEL = 72,
    L_MEDIUM = 84, L_HUMIDITY = 88, L_ROOM = 92, L_REFLECT = 96, L_REVERB = 100, L_MPU = 104, L_SIZE = 108,
    S_CPU = 84, S_MODE = 88, S_REFDIST = 92, S_LEN = 96, S_WIDTH = 100, S_HEIGHT = 104, S_CONE = 108,
    S_CONEATT = 112, S_SIZE = 116,
};

typedef struct { float x, y, z; } v3;

static float rdf(gaddr a)
{
    uint32_t w = rd32(a);
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static void wrf(gaddr a, float f)
{
    uint32_t w;
    memcpy(&w, &f, 4);
    wr32(a, w);
}

static v3 rdv(gaddr a) { return (v3){ rdf(a), rdf(a + 4), rdf(a + 8) }; }
static void wrv(gaddr a, v3 v) { wrf(a, v.x), wrf(a + 4, v.y), wrf(a + 8, v.z); }
static v3 sub(v3 a, v3 b) { return (v3){ a.x - b.x, a.y - b.y, a.z - b.z }; }
static v3 scale(v3 a, float k) { return (v3){ a.x * k, a.y * k, a.z * k }; }
static float dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float len(v3 a) { return sqrtf(dot(a, a)); }
static v3 cross(v3 a, v3 b) { return (v3){ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static v3 unit(v3 a)
{
    float l = len(a);
    return l > 0 ? scale(a, 1 / l) : a;
}

static bool is(gaddr o, uint32_t magic) { return o && rd32(o) == magic; }

static gaddr make(uint32_t magic, uint32_t size)
{
    gaddr o = tb_NewPtr((int32_t)size, true, true);
    if (!o)
        return 0;
    wr32(o, magic);
    wrv(o + O_ORIENT, (v3){ 0, 0, -1 });
    wrv(o + O_UP, (v3){ 0, 1, 0 });
    return o;
}

/* A new position, and the velocity its change since the last tick makes
 * (ticks at 60.15 a second, the machine's own clock, so a headless run
 * hears the same each time). */
static void place(gaddr o, v3 p)
{
    uint32_t now = rd32(LM_Ticks);
    if (rd32(o + O_HAVELAST) && now != rd32(o + O_LASTTICK)) {
        float secs = (float)(now - rd32(o + O_LASTTICK)) / 60.15f;
        wrv(o + O_CALCVEL, scale(sub(p, rdv(o + O_LASTPOS)), 1 / secs));
    }
    if (!rd32(o + O_HAVELAST) || now != rd32(o + O_LASTTICK)) {
        wrv(o + O_LASTPOS, p);
        wr32(o + O_LASTTICK, now);
        wr32(o + O_HAVELAST, 1);
    }
    wrv(o + O_POS, p);
}

static v3 actual_velocity(gaddr o)
{
    v3 v = rdv(o + O_VEL);
    return v.x || v.y || v.z ? v : rdv(o + O_CALCVEL);
}

/* The object's right, up and forward axes, or false when its up vector
 * is parallel to where it faces (or either is nothing). */
static bool frame(gaddr o, v3 *right, v3 *up, v3 *fwd)
{
    v3 f = unit(rdv(o + O_ORIENT)), u = rdv(o + O_UP);
    v3 r = cross(f, u);
    if (len(f) == 0 || len(r) < 1e-6f * len(u))
        return false;
    *fwd = f;
    *right = unit(r);
    *up = cross(*right, f);
    return true;
}

/* SetTransform: the rows (row vectors) move the origin, -z and +y. */
static int32_t set_transform(gaddr o, const float m[16])
{
    float w = m[15] ? m[15] : 1;
    v3 back = { m[8], m[9], m[10] }, up = { m[4], m[5], m[6] };
    if (len(back) == 0 || len(up) == 0)
        return kSSpScaleToZeroErr;
    wrv(o + O_ORIENT, scale(back, -1));
    wrv(o + O_UP, up);
    place(o, (v3){ m[12] / w, m[13] / w, m[14] / w });
    return noErr;
}

static int32_t get_transform(gaddr o, float m[16])
{
    v3 r, u, f;
    if (!frame(o, &r, &u, &f))
        return kSSpParallelUpVectorErr;
    v3 p = rdv(o + O_POS);
    float rows[16] = { r.x, r.y, r.z, 0, u.x, u.y, u.z, 0, -f.x, -f.y, -f.z, 0, p.x, p.y, p.z, 1 };
    memcpy(m, rows, sizeof rows);
    return noErr;
}

static void set_camera(gaddr o, v3 at, v3 poi, v3 up)
{
    wrv(o + O_ORIENT, sub(poi, at));
    wrv(o + O_UP, up);
    place(o, at);
}

static void get_camera(gaddr o, gaddr at, gaddr poi, gaddr up)
{
    v3 p = rdv(o + O_POS), f = rdv(o + O_ORIENT);
    if (at)
        wrv(at, p);
    if (poi) /* where it was given, or as far ahead as its orientation says */
        wrv(poi, (v3){ p.x + f.x, p.y + f.y, p.z + f.z });
    if (up)
        wrv(up, rdv(o + O_UP));
}

static void read_matrix(gaddr a, float m[16])
{
    for (int i = 0; i < 16; i++)
        m[i] = rdf(a + 4 * (gaddr)i);
}

static void write_matrix(gaddr a, const float m[16])
{
    for (int i = 0; i < 16; i++)
        wrf(a + 4 * (gaddr)i, m[i]);
}

/* ---- The calls both objects have, by the object's kind ---- */

#define OBJ(magic)                     \
    gaddr o = R(0);                    \
    if (!is(o, magic))                 \
        RETURN(paramErr)

#define PTR_ARG(n)            \
    gaddr p = R(n);           \
    if (!p)                   \
        RETURN(paramErr)

#define COMMON(Kind, magic)                                                                       \
    static void Kind##_SetTransform(ppc_cpu *c)                                                   \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        float m[16];                                                                              \
        read_matrix(p, m);                                                                        \
        RETURN(set_transform(o, m));                                                              \
    }                                                                                             \
    static void Kind##_GetTransform(ppc_cpu *c)                                                   \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        float m[16];                                                                              \
        int32_t err = get_transform(o, m);                                                        \
        if (!err)                                                                                 \
            write_matrix(p, m);                                                                   \
        RETURN(err);                                                                              \
    }                                                                                             \
    static void Kind##_SetPosition(ppc_cpu *c)                                                    \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        place(o, rdv(p));                                                                         \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_SetPosition3f(ppc_cpu *c)                                                  \
    {                                                                                             \
        OBJ(magic);                                                                               \
        place(o, (v3){ F(0), F(1), F(2) });                                                       \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_GetPosition(ppc_cpu *c)                                                    \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        wrv(p, rdv(o + O_POS));                                                                   \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_SetVector(ppc_cpu *c, gaddr off)                                           \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        wrv(o + off, rdv(p));                                                                     \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_SetVector3f(ppc_cpu *c, gaddr off)                                         \
    {                                                                                             \
        OBJ(magic);                                                                               \
        wrv(o + off, (v3){ F(0), F(1), F(2) });                                                   \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_GetVector(ppc_cpu *c, gaddr off)                                           \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        wrv(p, rdv(o + off));                                                                     \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_SetOrientation(ppc_cpu *c) { Kind##_SetVector(c, O_ORIENT); }              \
    static void Kind##_SetOrientation3f(ppc_cpu *c) { Kind##_SetVector3f(c, O_ORIENT); }          \
    static void Kind##_GetOrientation(ppc_cpu *c) { Kind##_GetVector(c, O_ORIENT); }              \
    static void Kind##_SetUpVector(ppc_cpu *c) { Kind##_SetVector(c, O_UP); }                     \
    static void Kind##_SetUpVector3f(ppc_cpu *c) { Kind##_SetVector3f(c, O_UP); }                 \
    static void Kind##_GetUpVector(ppc_cpu *c) { Kind##_GetVector(c, O_UP); }                     \
    static void Kind##_SetVelocity(ppc_cpu *c) { Kind##_SetVector(c, O_VEL); }                    \
    static void Kind##_SetVelocity3f(ppc_cpu *c) { Kind##_SetVector3f(c, O_VEL); }                \
    static void Kind##_GetVelocity(ppc_cpu *c) { Kind##_GetVector(c, O_VEL); }                    \
    static void Kind##_GetActualVelocity(ppc_cpu *c)                                              \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        wrv(p, actual_velocity(o));                                                               \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_SetCameraPlacement(ppc_cpu *c)                                             \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        set_camera(o, rdv(p), rdv(p + 12), rdv(p + 24));                                          \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_GetCameraPlacement(ppc_cpu *c)                                             \
    {                                                                                             \
        OBJ(magic);                                                                               \
        PTR_ARG(1);                                                                               \
        get_camera(o, p, p + 12, p + 24);                                                         \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_SetCameraPlacementfv(ppc_cpu *c)                                           \
    {                                                                                             \
        OBJ(magic);                                                                               \
        if (!R(1) || !R(2) || !R(3))                                                              \
            RETURN(paramErr);                                                                     \
        set_camera(o, rdv(R(1)), rdv(R(2)), rdv(R(3)));                                           \
        RETURN(noErr);                                                                            \
    }                                                                                             \
    static void Kind##_GetCameraPlacementfv(ppc_cpu *c)                                           \
    {                                                                                             \
        OBJ(magic);                                                                               \
        get_camera(o, R(1), R(2), R(3));                                                          \
        RETURN(noErr);                                                                            \
    }

COMMON(lsn, MAGIC_L)
COMMON(src, MAGIC_S)

/* The fv forms are the same calls on a float array laid out as the
 * structure is (TQ3Point3D, TQ3Vector3D, TQ3Matrix4x4). */
#define FV_NAMES(Prefix, kind)                                                                    \
    { Prefix "_SetTransform", kind##_SetTransform }, { Prefix "_SetTransformfv", kind##_SetTransform },       \
    { Prefix "_GetTransform", kind##_GetTransform }, { Prefix "_GetTransformfv", kind##_GetTransform },       \
    { Prefix "_SetPosition", kind##_SetPosition }, { Prefix "_SetPositionfv", kind##_SetPosition },           \
    { Prefix "_SetPosition3f", kind##_SetPosition3f },                                                        \
    { Prefix "_GetPosition", kind##_GetPosition }, { Prefix "_GetPositionfv", kind##_GetPosition },           \
    { Prefix "_SetOrientation", kind##_SetOrientation }, { Prefix "_SetOrientationfv", kind##_SetOrientation }, \
    { Prefix "_SetOrientation3f", kind##_SetOrientation3f },                                                  \
    { Prefix "_GetOrientation", kind##_GetOrientation }, { Prefix "_GetOrientationfv", kind##_GetOrientation }, \
    { Prefix "_SetUpVector", kind##_SetUpVector }, { Prefix "_SetUpVectorfv", kind##_SetUpVector },           \
    { Prefix "_SetUpVector3f", kind##_SetUpVector3f },                                                        \
    { Prefix "_GetUpVector", kind##_GetUpVector }, { Prefix "_GetUpVectorfv", kind##_GetUpVector },           \
    { Prefix "_SetVelocity", kind##_SetVelocity }, { Prefix "_SetVelocityfv", kind##_SetVelocity },           \
    { Prefix "_SetVelocity3f", kind##_SetVelocity3f },                                                        \
    { Prefix "_GetVelocity", kind##_GetVelocity }, { Prefix "_GetVelocityfv", kind##_GetVelocity },           \
    { Prefix "_GetActualVelocity", kind##_GetActualVelocity },                                                \
    { Prefix "_GetActualVelocityfv", kind##_GetActualVelocity },                                              \
    { Prefix "_SetCameraPlacement", kind##_SetCameraPlacement },                                              \
    { Prefix "_SetCameraPlacementfv", kind##_SetCameraPlacementfv },                                          \
    { Prefix "_GetCameraPlacement", kind##_GetCameraPlacement },                                              \
    { Prefix "_GetCameraPlacementfv", kind##_GetCameraPlacementfv }

/* ---- Listeners ---- */

static void lsn_New(ppc_cpu *c)
{
    if (!R(0))
        RETURN(paramErr);
    gaddr o = make(MAGIC_L, L_SIZE);
    wr32(R(0), o);
    if (!o)
        RETURN(memFullErr);
    wrf(o + L_MPU, 1);
    RETURN(noErr);
}

static void lsn_Dispose(ppc_cpu *c)
{
    OBJ(MAGIC_L);
    wr32(o, 0);
    tb_DisposePtr(o);
    RETURN(noErr);
}

/* SetMedium(listener, medium, humidity): the humidity in GPR slot 2's
 * place, f1. */
static void lsn_SetMedium(ppc_cpu *c)
{
    OBJ(MAGIC_L);
    if (R(1) > 1)
        RETURN(paramErr);
    wr32(o + L_MEDIUM, R(1));
    wrf(o + L_HUMIDITY, F(0));
    RETURN(noErr);
}

static void lsn_GetMedium(ppc_cpu *c)
{
    OBJ(MAGIC_L);
    if (R(1))
        wr32(R(1), rd32(o + L_MEDIUM));
    if (R(2))
        wrf(R(2), rdf(o + L_HUMIDITY));
    RETURN(noErr);
}

static void lsn_SetReverb(ppc_cpu *c)
{
    OBJ(MAGIC_L);
    wrf(o + L_ROOM, F(0));
    wrf(o + L_REFLECT, F(1));
    wrf(o + L_REVERB, F(2));
    RETURN(noErr);
}

static void lsn_GetReverb(ppc_cpu *c)
{
    OBJ(MAGIC_L);
    for (int i = 0; i < 3; i++)
        if (R(1 + i))
            wrf(R(1 + i), rdf(o + L_ROOM + 4 * (gaddr)i));
    RETURN(noErr);
}

static void lsn_SetMetersPerUnit(ppc_cpu *c)
{
    OBJ(MAGIC_L);
    if (!(F(0) > 0))
        RETURN(paramErr);
    wrf(o + L_MPU, F(0));
    RETURN(noErr);
}

static void lsn_GetMetersPerUnit(ppc_cpu *c)
{
    OBJ(MAGIC_L);
    PTR_ARG(1);
    wrf(p, rdf(o + L_MPU));
    RETURN(noErr);
}

/* ---- Sources ---- */

static void src_New(ppc_cpu *c)
{
    if (!R(0))
        RETURN(paramErr);
    gaddr o = make(MAGIC_S, S_SIZE);
    wr32(R(0), o);
    if (!o)
        RETURN(memFullErr);
    wr32(o + S_MODE, 1); /* kSSpSourceMode_Localized */
    wrf(o + S_REFDIST, 1);
    wrf(o + S_CONE, 6.2831853f); /* all round: no cone */
    RETURN(noErr);
}

static void src_Dispose(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    wr32(o, 0);
    tb_DisposePtr(o);
    RETURN(noErr);
}

static void src_SetCPULoad(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    wr32(o + S_CPU, R(1));
    RETURN(noErr);
}

static void src_GetCPULoad(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    PTR_ARG(1);
    wr32(p, rd32(o + S_CPU));
    RETURN(noErr);
}

static void src_SetMode(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    if (R(1) > 3)
        RETURN(paramErr);
    wr32(o + S_MODE, R(1));
    RETURN(noErr);
}

static void src_GetMode(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    PTR_ARG(1);
    wr32(p, rd32(o + S_MODE));
    RETURN(noErr);
}

static void src_SetReferenceDistance(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    if (!(F(0) > 0))
        RETURN(paramErr);
    wrf(o + S_REFDIST, F(0));
    RETURN(noErr);
}

static void src_GetReferenceDistance(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    PTR_ARG(1);
    wrf(p, rdf(o + S_REFDIST));
    RETURN(noErr);
}

static void src_SetSize(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    if (F(0) < 0 || F(1) < 0 || F(2) < 0)
        RETURN(paramErr);
    wrf(o + S_LEN, F(0));
    wrf(o + S_WIDTH, F(1));
    wrf(o + S_HEIGHT, F(2));
    RETURN(noErr);
}

static void src_GetSize(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    for (int i = 0; i < 3; i++)
        if (R(1 + i))
            wrf(R(1 + i), rdf(o + S_LEN + 4 * (gaddr)i));
    RETURN(noErr);
}

static void src_SetAngularAttenuation(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    wrf(o + S_CONE, F(0));
    wrf(o + S_CONEATT, F(1));
    RETURN(noErr);
}

static void src_GetAngularAttenuation(ppc_cpu *c)
{
    OBJ(MAGIC_S);
    if (R(1))
        wrf(R(1), rdf(o + S_CONE));
    if (R(2))
        wrf(R(2), rdf(o + S_CONEATT));
    RETURN(noErr);
}

/* SSpSource_CalcLocalization(source, listener, SSpLocalizationData *):
 * cpuLoad 0, medium 4, humidity 8, roomSize 12, roomReflectivity 16,
 * reverbAttenuation 20, sourceMode 24, referenceDistance 28, coneAngleCos
 * 32, coneAttenuation 36, currentLocation 40 (elevation, azimuth,
 * distance, projectionAngle, sourceVelocity, listenerVelocity), four
 * reserved longs 64, virtualSourceCount 80, four virtual sources 84 (28
 * bytes each: no reflections are made); 196 bytes. */
static void src_CalcLocalization(ppc_cpu *c)
{
    gaddr s = R(0), l = R(1), d = R(2);
    if (!is(s, MAGIC_S) || !is(l, MAGIC_L) || !d)
        RETURN(paramErr);
    v3 right, up, fwd;
    if (!frame(l, &right, &up, &fwd))
        RETURN(kSSpParallelUpVectorErr);
    float mpu = rdf(l + L_MPU) > 0 ? rdf(l + L_MPU) : 1;
    v3 to = sub(rdv(s + O_POS), rdv(l + O_POS)); /* listener to source */
    float lx = dot(to, right), ly = dot(to, up), lz = dot(to, fwd);
    float azimuth = lx || lz ? atan2f(-lx, lz) : 0;
    float elevation = ly || lx || lz ? atan2f(ly, sqrtf(lx * lx + lz * lz)) : 0;

    /* The distance to the source's box: the listener in the source's own
     * frame, outside half of each extent. */
    float dist = len(to);
    v3 sr, su, sf;
    float slen = rdf(s + S_LEN), swid = rdf(s + S_WIDTH), shgt = rdf(s + S_HEIGHT);
    if ((slen > 0 || swid > 0 || shgt > 0) && frame(s, &sr, &su, &sf)) {
        v3 back = scale(to, -1); /* source to listener */
        float ex = fabsf(dot(back, sr)) - swid / 2, ey = fabsf(dot(back, su)) - shgt / 2,
              ez = fabsf(dot(back, sf)) - slen / 2;
        ex = ex > 0 ? ex : 0, ey = ey > 0 ? ey : 0, ez = ez > 0 ? ez : 0;
        dist = sqrtf(ex * ex + ey * ey + ez * ez);
    }

    v3 so = rdv(s + O_ORIENT);
    float projection = 1;
    if (len(so) > 0 && len(to) > 0)
        projection = dot(unit(so), scale(unit(to), -1));
    v3 dir = unit(to);
    float source_speed = len(to) > 0 ? -dot(actual_velocity(s), dir) * mpu : 0;
    float listener_speed = len(to) > 0 ? dot(actual_velocity(l), dir) * mpu : 0;

    wr32(d + 0, rd32(s + S_CPU));
    wr32(d + 4, rd32(l + L_MEDIUM));
    wrf(d + 8, rdf(l + L_HUMIDITY));
    wrf(d + 12, rdf(l + L_ROOM));
    wrf(d + 16, rdf(l + L_REFLECT));
    wrf(d + 20, rdf(l + L_REVERB));
    wr32(d + 24, rd32(s + S_MODE));
    wrf(d + 28, rdf(s + S_REFDIST) * mpu);
    float cone = rdf(s + S_CONE);
    wrf(d + 32, cone >= 6.2831853f ? -1 : cosf(cone / 2));
    wrf(d + 36, rdf(s + S_CONEATT));
    wrf(d + 40, elevation);
    wrf(d + 44, azimuth);
    wrf(d + 48, dist * mpu);
    wrf(d + 52, projection);
    wrf(d + 56, source_speed);
    wrf(d + 60, listener_speed);
    for (gaddr i = 64; i < 196; i += 4)
        wr32(d + i, 0);
    RETURN(noErr);
}

/* SSpConfigureSpeakerSetup(eventProc): SoundSprocket's dialog of speakers
 * and their angle; the host's own output is what plays, so there is
 * nothing to choose and the setup stands as it is. */
static void ssp_ConfigureSpeakerSetup(ppc_cpu *c) { RETURN(noErr); }

/* SSpGetCPULoadLimit(&limit): the best quality is allowed. */
static void ssp_GetCPULoadLimit(ppc_cpu *c)
{
    if (!R(0))
        RETURN(paramErr);
    wr32(R(0), 0);
    RETURN(noErr);
}

const ppc_export sndsprocket_exports[] = {
    { "SSpConfigureSpeakerSetup", ssp_ConfigureSpeakerSetup },
    { "SSpGetCPULoadLimit", ssp_GetCPULoadLimit },
    { "SSpListener_New", lsn_New },
    { "SSpListener_Dispose", lsn_Dispose },
    { "SSpListener_SetMedium", lsn_SetMedium },
    { "SSpListener_GetMedium", lsn_GetMedium },
    { "SSpListener_SetReverb", lsn_SetReverb },
    { "SSpListener_GetReverb", lsn_GetReverb },
    { "SSpListener_SetMetersPerUnit", lsn_SetMetersPerUnit },
    { "SSpListener_GetMetersPerUnit", lsn_GetMetersPerUnit },
    FV_NAMES("SSpListener", lsn),
    { "SSpSource_New", src_New },
    { "SSpSource_Dispose", src_Dispose },
    { "SSpSource_CalcLocalization", src_CalcLocalization },
    { "SSpSource_SetCPULoad", src_SetCPULoad },
    { "SSpSource_GetCPULoad", src_GetCPULoad },
    { "SSpSource_SetMode", src_SetMode },
    { "SSpSource_GetMode", src_GetMode },
    { "SSpSource_SetReferenceDistance", src_SetReferenceDistance },
    { "SSpSource_GetReferenceDistance", src_GetReferenceDistance },
    { "SSpSource_SetSize", src_SetSize },
    { "SSpSource_GetSize", src_GetSize },
    { "SSpSource_SetAngularAttenuation", src_SetAngularAttenuation },
    { "SSpSource_GetAngularAttenuation", src_GetAngularAttenuation },
    FV_NAMES("SSpSource", src),
};
const unsigned sndsprocket_export_count = sizeof sndsprocket_exports / sizeof sndsprocket_exports[0];
