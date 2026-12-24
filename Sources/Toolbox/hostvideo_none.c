/*
 * The host's decoders on a platform that has neither Apple's frameworks
 * (hostvideo_apple.m) nor GStreamer (hostvideo_gst.c, Linux): nothing is
 * decoded, so movies in codecs Blue Box lacks fall back to libvlc, as
 * before.  (On Linux still images are hostimage_linux.c's and the video and
 * sound codecs are GStreamer's, so none of this file is built there.)
 */
#if !defined(__APPLE__) && !defined(__linux__)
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
