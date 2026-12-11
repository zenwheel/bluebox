/*
 * The host's decoders where there are none yet (Linux, until a GStreamer
 * implementation of hostvideo.h): nothing is decoded, so movies in codecs
 * Blue Box lacks fall back to libvlc, as before.  (Still images are
 * hostimage_linux.c's on Linux.)
 */
#ifndef __APPLE__
#include "hostvideo.h"

bool hostvideo_supported(uint32_t format) { return (void)format, false; }
hostvideo_dec *hostvideo_open(uint32_t format, int width, int height, const uint8_t *desc, size_t desc_len)
{
    (void)format, (void)width, (void)height, (void)desc, (void)desc_len;
    return NULL;
}
bool hostvideo_decode(hostvideo_dec *d, const uint8_t *data, size_t len, uint8_t *frame)
{
    (void)d, (void)data, (void)len, (void)frame;
    return false;
}
void hostvideo_close(hostvideo_dec *d) { (void)d; }
int hostvideo_live(void) { return 0; }

bool hostaudio_supported(uint32_t format) { return (void)format, false; }
hostaudio_dec *hostaudio_open(uint32_t format, int channels, double rate, const uint8_t *cookie, size_t cookie_len)
{
    (void)format, (void)channels, (void)rate, (void)cookie, (void)cookie_len;
    return NULL;
}
uint32_t hostaudio_decode(hostaudio_dec *d, const uint8_t *data, size_t len, const uint32_t *sizes, int npackets,
                          int16_t **pcm)
{
    (void)d, (void)data, (void)len, (void)sizes, (void)npackets;
    *pcm = NULL;
    return 0;
}
void hostaudio_close(hostaudio_dec *d) { (void)d; }

#if !defined(__linux__) /* Linux's are hostimage_linux.c's: JPEG and PNG */
bool hostimage_can_encode(uint32_t file_type) { return (void)file_type, false; }
bool hostimage_can_decode(uint32_t file_type) { return (void)file_type, false; }
bool hostimage_decode(const uint8_t *data, size_t len, uint8_t **rgba, int *w, int *h)
{
    (void)data, (void)len;
    *rgba = NULL;
    *w = *h = 0;
    return false;
}
bool hostimage_encode(uint32_t file_type, const uint8_t *rgba, int w, int h, double quality, double dpi, uint8_t **out,
                      size_t *len)
{
    (void)file_type, (void)rgba, (void)w, (void)h, (void)quality, (void)dpi;
    *out = NULL;
    *len = 0;
    return false;
}
#endif
#endif
