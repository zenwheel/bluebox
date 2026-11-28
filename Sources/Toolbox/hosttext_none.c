/*
 * The host's readers of word-processor documents where there are none
 * (Linux): the Translation Manager's host translators read RTF alone.
 */
#ifndef __APPLE__
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool hosttext_can_read(uint32_t format) { return (void)format, false; }

bool hosttext_to_rtf(const uint8_t *data, size_t len, uint32_t format, uint8_t **rtf, size_t *rtf_len)
{
    (void)data, (void)len, (void)format;
    *rtf = NULL;
    *rtf_len = 0;
    return false;
}
#endif
