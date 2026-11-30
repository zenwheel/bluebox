/*
 * ColorSync's shared parts: the profile reader and the transforms
 * (colorsync_xform.c) for the Manager's calls (colorsync.c).
 */
#ifndef COLORSYNC_H
#define COLORSYNC_H

#include <stdbool.h>
#include <stdint.h>

#include "mem.h"

/* CMApplication.h's errors. */
enum {
    cmProfileError = -170,
    cmMethodError = -171,
    cmMethodNotFound = -175,
    cmProfileNotFound = -176,
    cmProfilesIdentical = -177,
    cmCantConcatenateError = -178,
    cmCantXYZ = -179,
    cmCantDeleteProfile = -180,
    cmUnsupportedDataType = -181,
    cmNoCurrentProfile = -182,
    cmElementTagNotFound = -4200,
    cmIndexRangeErr = -4201,
    cmCantDeleteElement = -4202,
    cmFatalProfileErr = -4203,
    cmInvalidProfile = -4204,
    cmInvalidProfileLocation = -4205,
    cmInvalidSearch = -4206,
    cmSearchError = -4207,
    cmErrIncompatibleProfile = -4208,
    cmInvalidColorSpace = -4209,
    cmInvalidSrcMap = -4210,
    cmInvalidDstMap = -4211,
    cmNoGDevicesError = -4212,
    cmInvalidProfileComment = -4213,
    cmRangeOverFlow = -4214,
    cmCantCopyModifiedV1Profile = -4215,
    cmNamedColorNotFound = -4216,
    cmCantGamutCheckError = -4217,
};

#define CS_SIG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

/* colorsync.c for colorsync_image.c: a profile reference's bytes (a
 * handle; 0 if it isn't one), and a new reference holding a copy of these. */
gaddr cs_profile_handle(gaddr prof);
gaddr cs_profile_from_bytes(const uint8_t *p, uint32_t n);

/* A profile's bytes (an ICC profile, big-endian), read in place. */
typedef struct {
    const uint8_t *p;
    uint32_t n;
} cs_blob;

static inline uint32_t cs_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline uint16_t cs_be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* Whether the bytes are an ICC (ColorSync 2) profile: its header and tag
 * table in range. */
bool cs_blob_valid(cs_blob b);
/* A tag's data (its signature first), or false. */
bool cs_blob_tag(cs_blob b, uint32_t sig, cs_blob *out);
/* The number of channels of a color space signature (0 if none known). */
int cs_space_channels(uint32_t sig);

/* The steps of a color world: a profile used one way. */
enum {
    CS_STEP_TO_PCS = 1,   /* device to the connection space (A2B, the matrix and curves) */
    CS_STEP_FROM_PCS = 2, /* the connection space to the device (B2A, their inverse) */
    CS_STEP_PCS_PCS = 3,  /* an abstract profile's A2B */
    CS_STEP_LINK = 4,     /* a device link's A2B0 */
    CS_STEP_PROOF = 5,    /* to the device and back (B2A then A2B) */
};
enum { CS_MAX_STEPS = 8, CS_MAX_CHANNELS = 15 };

typedef struct {
    int kind;
    uint32_t intent;
    cs_blob blob;
} cs_step;

typedef struct cs_xform cs_xform;
/* A world's transform from its steps (src space first), or NULL for one
 * with nothing to do (the same profile both ends, or none it can make):
 * the colors stay as they are. */
cs_xform *cs_xform_new(const cs_step *steps, int nsteps);
/* (Host memory, pointing into the steps' bytes: made and freed within a
 * call, never kept.) */
void cs_xform_free(cs_xform *x);
uint32_t cs_xform_in_space(const cs_xform *x);
uint32_t cs_xform_out_space(const cs_xform *x);
/* One color: in its space's units (0..1, or L*a*b* and XYZ as they are)
 * to the out space's; returns whether it was out of the destination's
 * gamut. */
bool cs_xform_run(const cs_xform *x, const double *in, double *out);
/* Whether the out end can say a color is out of its gamut. */
bool cs_xform_checks_gamut(const cs_xform *x);

/* A color from one space to another without profiles (sRGB standing for
 * the device spaces): what a world that has nothing to do does when its
 * two ends' spaces differ. */
void cs_naive_convert(uint32_t from, const double *in, uint32_t to, double *out);

/* CMColor's 16-bit encodings of a space, to and from the transform's
 * units. */
void cs_decode16(uint32_t space, const uint16_t *v, int n, double *out);
void cs_encode16(uint32_t space, const double *in, int n, uint16_t *v);

/* Conversions between XYZ (Y 1 for white) and the others (CMConvert...). */
void cs_xyz_to_lab(const double *xyz, const double *white, double *lab);
void cs_lab_to_xyz(const double *lab, const double *white, double *xyz);
void cs_xyz_to_luv(const double *xyz, const double *white, double *luv);
void cs_luv_to_xyz(const double *luv, const double *white, double *xyz);
void cs_rgb_to_hsv(const double *rgb, double *hsv);
void cs_hsv_to_rgb(const double *hsv, double *rgb);
void cs_rgb_to_hls(const double *rgb, double *hls);
void cs_hls_to_rgb(const double *hls, double *rgb);
extern const double cs_d50[3];

/* A generated profile: Blue Box's own sRGB display profile and a gray one
 * (gamma 2.2), made in code; the bytes are the caller's to free (bb_host_free). */
uint8_t *cs_make_srgb(uint32_t *size);
uint8_t *cs_make_gray(uint32_t *size);

/* A device link profile of a world (cs_xform_new's, or NULL for the
 * conversion without profiles), for CWNewLinkProfile. */
uint8_t *cs_make_link(const cs_xform *x, uint32_t in_space, uint32_t out_space, uint32_t *size);

/* A ColorSync 1.0 profile (CMProfile) of a matrix and tone curve or gray
 * profile, named so (a Pascal string, its script); NULL for another kind.
 * The bytes are the caller's to free (bb_host_free). */
uint8_t *cs_make_cs1(cs_blob b, const uint8_t *name, int16_t script, uint32_t *size);

/* Whether bytes are a ColorSync 1.0 profile, and one as an ICC profile
 * (an RGB display's or a gray one; NULL for others), the caller's to free. */
bool cs_is_cs1(const uint8_t *p, uint32_t n);
uint8_t *cs_icc_of_cs1(const uint8_t *p, uint32_t n, uint32_t *size);

/* A named color profile's 'ncl2' tag: its colors' number and device
 * channels; a color's entry (its root name, 32 bytes, then its PCS value
 * and device values, 16 bits each), from 0. */
bool cs_named_info(cs_blob t, uint32_t *count, uint32_t *channels);
const uint8_t *cs_named_entry(cs_blob t, uint32_t index);

/* A profile file's bytes as an ICC profile, or the system profile's
 * for NULL; the caller's to free (bb_host_free), NULL if none. */
uint8_t *cs_profile_bytes(const char *path, uint32_t *size);

/* PostScript for a profile (CMGetPS2ColorSpace and the rest), as text the
 * caller frees (bb_host_free); NULL where the profile has no form for it. */
char *cs_ps_color_space(cs_blob b);
char *cs_ps_rendering(cs_blob src, cs_blob dst);

#endif
