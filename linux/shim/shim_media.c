// AMediaCodec / AMediaFormat on Linux: H.264 ("video/avc") and AAC ("audio/mp4a-latm") decoded by the system's FFmpeg (libavcodec), so the host's Android
// decoders (dm/host/plat/movie_avc_android.c, dm/host/android/aac_android.c) run unchanged. libavcodec is opened at run time with the major version it was
// built against (as vka_dev.c opens libvulkan): a host built without FFmpeg's headers, or run where that libavcodec is missing, gives NULL from
// AMediaCodec_createDecoderByType, as for a type the device has no decoder for, and the host's own paths run (dav1d and libvpx for AV1 / VP9).
// The codec is synchronous inside: a queued input goes to the decoder at once, and its pictures or samples wait in a few output buffers until taken.
// Pictures come out as NV12 (COLOR_FormatYUV420SemiPlanar, 21) with the stride and slice height of the picture itself, samples as 16-bit PCM.
#include <media/NdkMediaCodec.h>
#include <stdlib.h>
#include <string.h>
#include "dm.h"
struct AMediaFormat {
    struct { char name[40]; int32_t v; } i[32]; int n;
    struct { char name[16]; void *d; size_t size; } b[4]; int nb;   // csd-0 / csd-1
    char mime[32];
};
#define K(n, s) const char *AMEDIAFORMAT_KEY_##n = s
K(CHANNEL_COUNT, "channel-count"); K(COLOR_FORMAT, "color-format"); K(COLOR_RANGE, "color-range"); K(COLOR_STANDARD, "color-standard"); K(DISPLAY_CROP, "crop"); K(HEIGHT, "height");
K(IS_ADTS, "is-adts"); K(MAX_INPUT_SIZE, "max-input-size"); K(MIME, "mime"); K(PCM_ENCODING, "pcm-encoding"); K(SAMPLE_RATE, "sample-rate"); K(SLICE_HEIGHT, "slice-height");
K(STRIDE, "stride"); K(WIDTH, "width");
AMediaFormat *AMediaFormat_new(void) { return calloc(1, sizeof(AMediaFormat)); }
media_status_t AMediaFormat_delete(AMediaFormat *f) { if (f) for (int k = 0; k < f->nb; k++) free(f->b[k].d); free(f); return AMEDIA_OK; }
const char *AMediaFormat_toString(AMediaFormat *f) { (void)f; return "{}"; }
bool AMediaFormat_getInt32(AMediaFormat *f, const char *name, int32_t *out) { for (int k = 0; f && k < f->n; k++) if (!strcmp(f->i[k].name, name)) { *out = f->i[k].v; return true; } return false; }
bool AMediaFormat_getRect(AMediaFormat *f, const char *name, int32_t *l, int32_t *t, int32_t *r, int32_t *b) { (void)f; (void)name; (void)l; (void)t; (void)r; (void)b; return false; }
void AMediaFormat_setInt32(AMediaFormat *f, const char *name, int32_t v) {
    if (!f) return;
    for (int k = 0; k < f->n; k++) if (!strcmp(f->i[k].name, name)) { f->i[k].v = v; return; }
    if (f->n < 32) { strncpy(f->i[f->n].name, name, sizeof f->i[0].name - 1); f->i[f->n++].v = v; }
}
void AMediaFormat_setString(AMediaFormat *f, const char *name, const char *value) { if (f && !strcmp(name, "mime")) snprintf(f->mime, sizeof f->mime, "%s", value); }
void AMediaFormat_setBuffer(AMediaFormat *f, const char *name, const void *data, size_t size) {
    if (!f || f->nb == 4 || !(f->b[f->nb].d = malloc(size ? size : 1))) return;
    memcpy(f->b[f->nb].d, data, size); f->b[f->nb].size = size; snprintf(f->b[f->nb].name, sizeof f->b[0].name, "%s", name); f->nb++;
}
static const void *format_buffer(const AMediaFormat *f, const char *name, size_t *size) {
    for (int k = 0; k < f->nb; k++) if (!strcmp(f->b[k].name, name)) { *size = f->b[k].size; return f->b[k].d; }
    *size = 0; return NULL;
}

#ifdef NX_AVCODEC
#include <dlfcn.h>
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#define STR_(x) #x
#define STR(x) STR_(x)
static struct {   // libavcodec / libavutil of the major versions this file was compiled against
    const AVCodec *(*find_decoder)(enum AVCodecID);
    AVCodecContext *(*alloc_context3)(const AVCodec *);
    int (*open2)(AVCodecContext *, const AVCodec *, AVDictionary **);
    int (*send_packet)(AVCodecContext *, const AVPacket *);
    int (*receive_frame)(AVCodecContext *, AVFrame *);
    void (*flush_buffers)(AVCodecContext *);
    void (*free_context)(AVCodecContext **);
    AVPacket *(*packet_alloc)(void);
    void (*packet_free)(AVPacket **);
    AVFrame *(*frame_alloc)(void);
    void (*frame_free)(AVFrame **);
    void (*frame_unref)(AVFrame *);
    void *(*mallocz)(size_t);
    int loaded;   // 1 loaded, -1 missing
} av;
static int av_load(void) {
    if (av.loaded) return av.loaded > 0;
    const char *codec_so = "libavcodec.so." STR(LIBAVCODEC_VERSION_MAJOR), *util_so = "libavutil.so." STR(LIBAVUTIL_VERSION_MAJOR);
    void *c = dlopen(codec_so, RTLD_NOW | RTLD_LOCAL), *u = dlopen(util_so, RTLD_NOW | RTLD_LOCAL);
    av.loaded = -1;
    if (!c || !u) { LOG("[RED] movie: %s / %s not found (FFmpeg): H.264 and AAC stay off", codec_so, util_so); return 0; }
#define SYM(lib, field, name) if (!(*(void **)&av.field = dlsym(lib, name))) { LOG("[RED] movie: %s has no %s: H.264 and AAC stay off", #lib, name); return 0; }
    SYM(c, find_decoder, "avcodec_find_decoder") SYM(c, alloc_context3, "avcodec_alloc_context3") SYM(c, open2, "avcodec_open2")
    SYM(c, send_packet, "avcodec_send_packet") SYM(c, receive_frame, "avcodec_receive_frame") SYM(c, flush_buffers, "avcodec_flush_buffers")
    SYM(c, free_context, "avcodec_free_context") SYM(c, packet_alloc, "av_packet_alloc") SYM(c, packet_free, "av_packet_free")
    SYM(u, frame_alloc, "av_frame_alloc") SYM(u, frame_free, "av_frame_free") SYM(u, frame_unref, "av_frame_unref") SYM(u, mallocz, "av_mallocz")
#undef SYM
    av.loaded = 1; LOG("[movie] H.264 and AAC through %s", codec_so);
    return 1;
}

#define NIN 4    // input buffers
#define NOUT 8   // output buffers: decoded pictures or sample blocks waiting to be taken
enum { OUT_FREE, OUT_READY, OUT_TAKEN };
struct AMediaCodec {
    int video; char name[64];
    AVCodecContext *ctx; AVPacket *pkt; AVFrame *frm; int frame_held;   // frame_held: a picture of a new size waits until the old ones are taken
    uint8_t *in[NIN]; size_t incap; int in_taken[NIN];
    int pending;   // an input the decoder did not take yet (AVERROR(EAGAIN)): in[pend_idx], resent once outputs are taken
    size_t pend_idx, pend_n; int64_t pend_pts;
    struct { uint8_t *d; size_t n, cap; int64_t pts; uint32_t flags; int state; uint64_t seq; } out[NOUT]; uint64_t seq;
    int w, h, full, bt709, ch, rate, format_changed;   // the output format the consumer last saw (format_changed: still to report)
    int eos_in, eos_out;   // end of stream: sent to the decoder / handed out
    int red;
};
AMediaCodec *AMediaCodec_createDecoderByType(const char *mime) {
    int video = !strcmp(mime, "video/avc");
    if (!video && strcmp(mime, "audio/mp4a-latm")) return NULL;   // the host's own decoders (dav1d, libvpx) for the rest
    if (!av_load()) return NULL;
    const AVCodec *codec = av.find_decoder(video ? AV_CODEC_ID_H264 : AV_CODEC_ID_AAC);
    if (!codec) { LOG("[RED] movie: this FFmpeg has no %s decoder", video ? "H.264" : "AAC"); return NULL; }
    AMediaCodec *c = calloc(1, sizeof *c); if (!c) return NULL;
    c->video = video; snprintf(c->name, sizeof c->name, "libavcodec %s", codec->name);
    c->ctx = av.alloc_context3(codec); c->pkt = av.packet_alloc(); c->frm = av.frame_alloc();
    if (!c->ctx || !c->pkt || !c->frm) { LOG("[RED] movie: libavcodec allocation failed"); AMediaCodec_delete(c); return NULL; }
    return c;
}
static void outputs_clear(AMediaCodec *c) { for (int k = 0; k < NOUT; k++) c->out[k].state = OUT_FREE; c->frame_held = 0; c->pending = 0; c->eos_in = c->eos_out = 0; memset(c->in_taken, 0, sizeof c->in_taken); }
media_status_t AMediaCodec_delete(AMediaCodec *c) {
    if (!c) return AMEDIA_OK;
    av.free_context(&c->ctx); av.packet_free(&c->pkt); av.frame_free(&c->frm);
    for (int k = 0; k < NIN; k++) free(c->in[k]);
    for (int k = 0; k < NOUT; k++) free(c->out[k].d);
    free(c);
    return AMEDIA_OK;
}
media_status_t AMediaCodec_configure(AMediaCodec *c, const AMediaFormat *f, ANativeWindow *s, AMediaCrypto *y, uint32_t flags) {
    (void)s; (void)y; (void)flags;
    if (!c || !f) return AMEDIA_ERROR_INVALID_OBJECT;
    // codec-specific data as libavcodec's extradata: H.264 SPS and PPS in Annex B (csd-0 then csd-1), AAC the AudioSpecificConfig (csd-0)
    size_t n0, n1; const void *csd0 = format_buffer(f, "csd-0", &n0), *csd1 = format_buffer(f, "csd-1", &n1);
    if (n0 + n1) {
        uint8_t *x = av.mallocz(n0 + n1 + AV_INPUT_BUFFER_PADDING_SIZE); if (!x) return AMEDIA_ERROR_UNKNOWN;
        if (n0) memcpy(x, csd0, n0);
        if (n1) memcpy(x + n0, csd1, n1);
        c->ctx->extradata = x; c->ctx->extradata_size = (int)(n0 + n1);
    }
    int32_t v = 0; size_t cap = 1 << 20;
    if (AMediaFormat_getInt32((AMediaFormat *)f, "max-input-size", &v) && v > 0) cap = (size_t)v;
    for (int k = 0; k < NIN; k++) if (!(c->in[k] = malloc(cap + AV_INPUT_BUFFER_PADDING_SIZE))) return AMEDIA_ERROR_UNKNOWN;
    c->incap = cap;
    c->ctx->pkt_timebase = (AVRational){1, 1000000};   // the packets' times are MediaCodec's microseconds
    if (c->video) {
        c->ctx->thread_count = 4;
        // MediaCodec's low latency (movie_avc_android.c: a stream whose output order is its decode order): each picture as soon as it is decoded, so no frame threads
        if (AMediaFormat_getInt32((AMediaFormat *)f, "low-latency", &v) && v) { c->ctx->flags |= AV_CODEC_FLAG_LOW_DELAY; c->ctx->thread_type = FF_THREAD_SLICE; }
    }
    if (av.open2(c->ctx, NULL, NULL) < 0) return AMEDIA_ERROR_UNSUPPORTED;
    return AMEDIA_OK;
}
media_status_t AMediaCodec_start(AMediaCodec *c) { return c ? AMEDIA_OK : AMEDIA_ERROR_INVALID_OBJECT; }
media_status_t AMediaCodec_stop(AMediaCodec *c) { if (c) { av.flush_buffers(c->ctx); outputs_clear(c); } return AMEDIA_OK; }
media_status_t AMediaCodec_flush(AMediaCodec *c) { if (c) { av.flush_buffers(c->ctx); av.frame_unref(c->frm); outputs_clear(c); } return AMEDIA_OK; }

static int out_free_slot(AMediaCodec *c) { for (int k = 0; k < NOUT; k++) if (c->out[k].state == OUT_FREE) return k; return -1; }
static int outs_waiting(const AMediaCodec *c) { int n = 0; for (int k = 0; k < NOUT; k++) n += c->out[k].state != OUT_FREE; return n; }
static uint8_t *out_room(AMediaCodec *c, int k, size_t n) {
    if (c->out[k].cap < n) { uint8_t *d = realloc(c->out[k].d, n); if (!d) return NULL; c->out[k].d = d; c->out[k].cap = n; }
    return c->out[k].d;
}
static void out_ready(AMediaCodec *c, int k, size_t n, int64_t pts, uint32_t flags) { c->out[k].n = n; c->out[k].pts = pts; c->out[k].flags = flags; c->out[k].state = OUT_READY; c->out[k].seq = c->seq++; }
// The frame's packet time, reordered with the picture by the decoder (its guess, best_effort_timestamp, mixes in packets without times)
static int64_t frame_time(const AVFrame *f) { return f->pts != AV_NOPTS_VALUE ? f->pts : f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : 0; }
// A picture as NV12 with even width and height (the host's own pictures are), stride = width and slice height = height
static int picture_out(AMediaCodec *c, int k, const AVFrame *f) {
    int W = (f->width + 1) & ~1, H = (f->height + 1) & ~1, cw = f->width, chh = f->height;
    uint8_t *o = out_room(c, k, (size_t)W * H * 3 / 2); if (!o) return 0;
    for (int r = 0; r < chh; r++) memcpy(o + (size_t)r * W, f->data[0] + (ptrdiff_t)r * f->linesize[0], (size_t)cw);
    uint8_t *uv = o + (size_t)W * H;
    if (f->format == AV_PIX_FMT_NV12) for (int r = 0; r < (chh + 1) / 2; r++) memcpy(uv + (size_t)r * W, f->data[1] + (ptrdiff_t)r * f->linesize[1], (size_t)((cw + 1) & ~1));
    else for (int r = 0; r < (chh + 1) / 2; r++) {
        const uint8_t *u = f->data[1] + (ptrdiff_t)r * f->linesize[1], *v = f->data[2] + (ptrdiff_t)r * f->linesize[2]; uint8_t *d = uv + (size_t)r * W;
        for (int x = 0; x < (cw + 1) / 2; x++) { d[2 * x] = u[x]; d[2 * x + 1] = v[x]; }
    }
    out_ready(c, k, (size_t)W * H * 3 / 2, frame_time(f), 0);
    return 1;
}
static inline int16_t s16_of(float x) { x *= 32767.f; return (int16_t)(x > 32767.f ? 32767 : x < -32768.f ? -32768 : x); }
static int samples_out(AMediaCodec *c, int k, const AVFrame *f) {   // interleaved 16-bit
    int ch = f->ch_layout.nb_channels, n = f->nb_samples, planar = f->format == AV_SAMPLE_FMT_FLTP || f->format == AV_SAMPLE_FMT_S16P;
    int16_t *o = (int16_t *)out_room(c, k, (size_t)n * ch * 2); if (!o) return 0;
    for (int s = 0; s < n; s++) for (int h = 0; h < ch; h++) {
        const uint8_t *p = planar ? f->extended_data[h] : f->extended_data[0]; int i = planar ? s : s * ch + h;
        o[s * ch + h] = f->format == AV_SAMPLE_FMT_FLTP || f->format == AV_SAMPLE_FMT_FLT ? s16_of(((const float *)p)[i]) : ((const int16_t *)p)[i];
    }
    out_ready(c, k, (size_t)n * ch * 2, frame_time(f), 0);
    return 1;
}
static int frame_supported(AMediaCodec *c, const AVFrame *f) {
    int ok = c->video ? f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P || f->format == AV_PIX_FMT_NV12
                      : f->format == AV_SAMPLE_FMT_FLTP || f->format == AV_SAMPLE_FMT_FLT || f->format == AV_SAMPLE_FMT_S16P || f->format == AV_SAMPLE_FMT_S16;
    if (!ok && !c->red++) LOG("[RED] movie: %s gives format %d, which this shim does not convert: dropped", c->name, f->format);
    return ok;
}
// The output format a frame needs. 1 when it differs from the one the consumer has (then reported before the frame)
static int format_of(AMediaCodec *c, const AVFrame *f) {
    if (c->video) {
        int full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P, bt709 = f->colorspace == AVCOL_SPC_BT709;
        if (c->w == f->width && c->h == f->height && c->full == full && c->bt709 == bt709) return 0;
        c->w = f->width; c->h = f->height; c->full = full; c->bt709 = bt709;
    } else {
        if (c->ch == f->ch_layout.nb_channels && c->rate == f->sample_rate) return 0;
        c->ch = f->ch_layout.nb_channels; c->rate = f->sample_rate;
    }
    return 1;
}
// Decoded frames into free output buffers, and a pending input into the decoder once it has room
static void pump(AMediaCodec *c) {
    for (;;) {
        if (!c->frame_held) {
            int r = av.receive_frame(c->ctx, c->frm);
            if (r == AVERROR_EOF) { if (c->eos_in && !c->eos_out) { int k = out_free_slot(c); if (k >= 0) { out_ready(c, k, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM); c->eos_out = 1; } } return; }
            if (r < 0) {   // AVERROR(EAGAIN): the decoder wants input, so the pending packet goes now
                if (!c->pending) return;
                c->pkt->data = c->in[c->pend_idx]; c->pkt->size = (int)c->pend_n; c->pkt->pts = c->pend_pts;
                r = av.send_packet(c->ctx, c->pkt);
                if (r == AVERROR(EAGAIN)) return;
                if (r < 0 && !c->red++) LOG("[RED] movie: %s refused a packet (%d)", c->name, r);
                c->pending = 0; c->in_taken[c->pend_idx] = 0;
                continue;
            }
            if (!frame_supported(c, c->frm)) { av.frame_unref(c->frm); continue; }
            c->frame_held = 1;
        }
        int k = out_free_slot(c);
        if (k < 0) return;   // the frame waits for a free output buffer
        if (c->format_changed || (outs_waiting(c) && c->video && (c->frm->width != c->w || c->frm->height != c->h))) return;   // a new size after the old pictures are taken
        if (format_of(c, c->frm)) c->format_changed = 1;
        if (!(c->video ? picture_out(c, k, c->frm) : samples_out(c, k, c->frm)) && !c->red++) LOG("[RED] movie: %s output allocation failed: a frame is dropped", c->name);
        av.frame_unref(c->frm); c->frame_held = 0;
    }
}
uint8_t *AMediaCodec_getInputBuffer(AMediaCodec *c, size_t idx, size_t *n) { if (n) *n = c && idx < NIN ? c->incap : 0; return c && idx < NIN ? c->in[idx] : NULL; }
ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec *c, int64_t us) {
    (void)us;
    if (!c) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    pump(c);
    if (c->pending || c->eos_in) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;   // a full decoder takes input again once its outputs are taken
    for (int k = 0; k < NIN; k++) if (!c->in_taken[k]) { c->in_taken[k] = 1; return k; }
    return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
}
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec *c, size_t idx, off_t off, size_t size, uint64_t t, uint32_t flags) {
    if (!c || idx >= NIN || off < 0 || (size_t)off + size > c->incap) return AMEDIA_ERROR_INVALID_PARAMETER;
    if (size) {
        if (off) memmove(c->in[idx], c->in[idx] + off, size);
        memset(c->in[idx] + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        c->pend_idx = idx; c->pend_n = size; c->pend_pts = (int64_t)t; c->pending = 1;
        pump(c);
    } else c->in_taken[idx] = 0;
    if (flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {   // after the pending packet, every picture still in the decoder comes out
        for (int k = 0; c->pending && k < 64; k++) pump(c);
        if (!c->pending) { av.send_packet(c->ctx, NULL); c->eos_in = 1; pump(c); }
    }
    return AMEDIA_OK;
}
ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec *c, AMediaCodecBufferInfo *info, int64_t us) {
    (void)us;
    if (!c) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    pump(c);
    if (c->format_changed) { c->format_changed = 0; return AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED; }
    int best = -1;
    for (int k = 0; k < NOUT; k++) if (c->out[k].state == OUT_READY && (best < 0 || c->out[k].seq < c->out[best].seq)) best = k;
    if (best < 0) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    c->out[best].state = OUT_TAKEN;
    info->offset = 0; info->size = (int32_t)c->out[best].n; info->presentationTimeUs = c->out[best].pts; info->flags = c->out[best].flags;
    return best;
}
uint8_t *AMediaCodec_getOutputBuffer(AMediaCodec *c, size_t idx, size_t *n) { if (n) *n = c && idx < NOUT ? c->out[idx].n : 0; return c && idx < NOUT ? c->out[idx].d : NULL; }
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec *c, size_t idx, bool render) { (void)render; if (!c || idx >= NOUT) return AMEDIA_ERROR_INVALID_PARAMETER; c->out[idx].state = OUT_FREE; pump(c); return AMEDIA_OK; }
AMediaFormat *AMediaCodec_getOutputFormat(AMediaCodec *c) {
    AMediaFormat *f = AMediaFormat_new(); if (!f || !c) return f;
    if (c->video) {
        int W = (c->w + 1) & ~1, H = (c->h + 1) & ~1;
        AMediaFormat_setInt32(f, "width", W); AMediaFormat_setInt32(f, "height", H); AMediaFormat_setInt32(f, "stride", W); AMediaFormat_setInt32(f, "slice-height", H);
        AMediaFormat_setInt32(f, "crop-left", 0); AMediaFormat_setInt32(f, "crop-top", 0); AMediaFormat_setInt32(f, "crop-right", c->w - 1); AMediaFormat_setInt32(f, "crop-bottom", c->h - 1);
        AMediaFormat_setInt32(f, "color-format", 21);
        AMediaFormat_setInt32(f, "color-range", c->full ? 1 : 2);   // COLOR_RANGE_FULL / _LIMITED
        if (c->bt709) AMediaFormat_setInt32(f, "color-standard", 1);   // COLOR_STANDARD_BT709. Otherwise the host decides by size
    } else {
        AMediaFormat_setInt32(f, "channel-count", c->ch); AMediaFormat_setInt32(f, "sample-rate", c->rate); AMediaFormat_setInt32(f, "pcm-encoding", 2);
    }
    return f;
}
media_status_t AMediaCodec_getName(AMediaCodec *c, char **name) { if (name) *name = c ? strdup(c->name) : NULL; return c ? AMEDIA_OK : AMEDIA_ERROR_INVALID_OBJECT; }
void AMediaCodec_releaseName(AMediaCodec *c, char *name) { (void)c; free(name); }
#else
// Built without FFmpeg's headers: no decoder (the host's paths for a device without one)
AMediaCodec *AMediaCodec_createDecoderByType(const char *mime) { (void)mime; return NULL; }
media_status_t AMediaCodec_delete(AMediaCodec *c) { (void)c; return AMEDIA_OK; }
media_status_t AMediaCodec_configure(AMediaCodec *c, const AMediaFormat *f, ANativeWindow *s, AMediaCrypto *y, uint32_t flags) { (void)c; (void)f; (void)s; (void)y; (void)flags; return AMEDIA_ERROR_INVALID_OBJECT; }
media_status_t AMediaCodec_start(AMediaCodec *c) { (void)c; return AMEDIA_ERROR_INVALID_OBJECT; }
media_status_t AMediaCodec_stop(AMediaCodec *c) { (void)c; return AMEDIA_OK; }
media_status_t AMediaCodec_flush(AMediaCodec *c) { (void)c; return AMEDIA_OK; }
uint8_t *AMediaCodec_getInputBuffer(AMediaCodec *c, size_t idx, size_t *n) { (void)c; (void)idx; if (n) *n = 0; return NULL; }
uint8_t *AMediaCodec_getOutputBuffer(AMediaCodec *c, size_t idx, size_t *n) { (void)c; (void)idx; if (n) *n = 0; return NULL; }
ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec *c, int64_t us) { (void)c; (void)us; return AMEDIACODEC_INFO_TRY_AGAIN_LATER; }
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec *c, size_t idx, off_t off, size_t size, uint64_t t, uint32_t flags) { (void)c; (void)idx; (void)off; (void)size; (void)t; (void)flags; return AMEDIA_ERROR_INVALID_OBJECT; }
ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec *c, AMediaCodecBufferInfo *info, int64_t us) { (void)c; (void)info; (void)us; return AMEDIACODEC_INFO_TRY_AGAIN_LATER; }
AMediaFormat *AMediaCodec_getOutputFormat(AMediaCodec *c) { (void)c; return NULL; }
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec *c, size_t idx, bool render) { (void)c; (void)idx; (void)render; return AMEDIA_ERROR_INVALID_OBJECT; }
media_status_t AMediaCodec_getName(AMediaCodec *c, char **name) { (void)c; if (name) *name = NULL; return AMEDIA_ERROR_INVALID_OBJECT; }
void AMediaCodec_releaseName(AMediaCodec *c, char *name) { (void)c; (void)name; }
#endif
