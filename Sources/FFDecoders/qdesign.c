/*
 * QDesign Music 1 and 2 behind ff_decoders.h: the decoder chosen by the
 * 'frma' atom, each packet copied with the padding the bit reader wants.
 *
 * This file is part of Blue Box's FFDecoders target, which is licensed
 * under the GNU Lesser General Public License 2.1 or later (see
 * COPYING.LGPLv2.1).
 */
#include "codec.h"
#include "ff_decoders.h"

struct qdesign_decoder {
    AVCodecContext avctx;
    qdesign_info info;
    uint8_t *wave; /* the parameters, kept to start again */
    size_t wave_len;
    uint8_t *packet; /* bytes_per_packet and the padding */
};

/* Which format the parameters are for: the 'frma' atom's. */
static int format_of(const uint8_t *wave, size_t len)
{
    for (size_t i = 0; i + 12 <= len; i++)
        if (!memcmp(wave + i + 4, "frma", 4)) {
            if (!memcmp(wave + i + 8, "QDM2", 4))
                return 2;
            if (!memcmp(wave + i + 8, "QDMC", 4))
                return 1;
        }
    return 0;
}

static bool start(qdesign_decoder *d)
{
    void *priv = calloc(1, d->info.qdm2 ? ff_qdm2_context_size() : ff_qdmc_context_size());
    if (!priv)
        return false;
    memset(&d->avctx, 0, sizeof d->avctx);
    d->avctx.priv_data = priv;
    d->avctx.extradata = d->wave;
    d->avctx.extradata_size = (int)d->wave_len;
    if ((d->info.qdm2 ? ff_qdm2_init : ff_qdmc_init)(&d->avctx) < 0) {
        (d->info.qdm2 ? ff_qdm2_close : ff_qdmc_close)(&d->avctx);
        free(priv);
        d->avctx.priv_data = NULL;
        return false;
    }
    return true;
}

static void stop(qdesign_decoder *d)
{
    if (!d->avctx.priv_data)
        return;
    (d->info.qdm2 ? ff_qdm2_close : ff_qdmc_close)(&d->avctx);
    free(d->avctx.priv_data);
    d->avctx.priv_data = NULL;
}

qdesign_decoder *qdesign_open(const uint8_t *wave, size_t len, qdesign_info *info)
{
    int format = format_of(wave, len);
    if (!format || len > 1 << 20)
        return NULL;
    qdesign_decoder *d = calloc(1, sizeof *d);
    if (!d)
        return NULL;
    d->info.qdm2 = format == 2;
    d->wave = malloc(len);
    d->wave_len = len;
    if (d->wave)
        memcpy(d->wave, wave, len);
    if (!d->wave || !start(d)) {
        qdesign_close(d);
        return NULL;
    }
    (d->info.qdm2 ? ff_qdm2_packet : ff_qdmc_packet)(&d->avctx, &d->info.frames_per_packet, &d->info.bytes_per_packet);
    d->info.channels = d->avctx.ch_layout.nb_channels;
    d->info.rate = d->avctx.sample_rate;
    d->packet = calloc(1, (size_t)d->info.bytes_per_packet + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!d->packet || d->info.channels < 1 || d->info.channels > 2 || d->info.frames_per_packet <= 0 ||
        d->info.frames_per_packet > 1 << 16 || d->info.bytes_per_packet <= 0) {
        qdesign_close(d);
        return NULL;
    }
    if (info)
        *info = d->info;
    return d;
}

int qdesign_decode(qdesign_decoder *d, const uint8_t *packet, size_t len, int16_t *out)
{
    size_t n = (size_t)d->info.frames_per_packet * (size_t)d->info.channels;
    if (len < (size_t)d->info.bytes_per_packet || (!d->avctx.priv_data && !start(d))) {
        memset(out, 0, n * sizeof *out);
        return -1;
    }
    memcpy(d->packet, packet, (size_t)d->info.bytes_per_packet);
    int r = (d->info.qdm2 ? ff_qdm2_decode : ff_qdmc_decode)(&d->avctx, d->packet, out);
    if (r < 0) {
        memset(out, 0, n * sizeof *out);
        qdesign_reset(d);
        return -1;
    }
    return d->info.frames_per_packet;
}

void qdesign_reset(qdesign_decoder *d)
{
    stop(d);
    start(d);
}

void qdesign_close(qdesign_decoder *d)
{
    if (!d)
        return;
    stop(d);
    free(d->wave);
    free(d->packet);
    free(d);
}
