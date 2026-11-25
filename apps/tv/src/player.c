#include "player.h"
#include <alsa/asoundlib.h>
#include <errno.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define AUDIO_RATE 48000
#define AUDIO_LATENCY_US 400000
/* Video may run ahead of the audio by the ALSA buffer; the stream itself carries video about 2 s ahead. */
#define MAX_QUEUED 75
#define IO_BUFFER (188 * 64)
/* Frames further than this from the clock mean a discontinuity: restart the clock. */
#define RESYNC_SECONDS 3.0
/* An audio clock older than this has stalled: follow the wall clock instead. */
#define AUDIO_STALE_US (G_USEC_PER_SEC)

typedef struct {
    cairo_surface_t *surface;
    double pts, aspect;
} Frame;

struct Player {
    void (*changed)(gpointer data);
    gpointer data;

    GPid pid;
    int out_fd;
    GIOChannel *err;
    guint err_watch, child_watch;
    GThread *thread;
    gint stopping;

    GMutex lock;
    /* Under lock. */
    GQueue frames;
    PlayerState state;
    char *detail;
    double audio_pts;          /* the audio being heard at audio_at */
    gint64 audio_at;
    gboolean audio_valid;
    /* Main context only. */
    double wall_pts;
    gint64 wall_at;
    gboolean wall_valid;
};

static void frame_free(Frame *frame)
{
    if (frame->surface) cairo_surface_destroy(frame->surface);
    g_free(frame);
}

static void set_state(Player *p, PlayerState state, const char *detail)
{
    g_mutex_lock(&p->lock);
    p->state = state;
    if (detail) { g_free(p->detail); p->detail = g_strdup(detail); }
    g_mutex_unlock(&p->lock);
}

Player *player_new(void (*changed)(gpointer data), gpointer data)
{
    Player *p = g_new0(Player, 1);
    /* A weak signal makes the decoders warn about every damaged packet. */
    av_log_set_level((g_getenv("BANANUI_TV_DEBUG") || g_getenv("KYF31_TV_DEBUG")) ? AV_LOG_WARNING : AV_LOG_FATAL);
    p->changed = changed;
    p->data = data;
    p->out_fd = -1;
    g_mutex_init(&p->lock);
    g_queue_init(&p->frames);
    return p;
}

void player_free(Player *p)
{
    if (!p) return;
    player_stop(p);
    g_mutex_clear(&p->lock);
    g_free(p->detail);
    g_free(p);
}

/* ------------------------------------------------------------------ decoding thread */

typedef struct {
    Player *p;
    snd_pcm_t *pcm;
    gboolean audio_failed;
    SwrContext *swr;
    int swr_rate, swr_format, swr_channels;
    int16_t *pcm_buf;
    int pcm_cap;
    struct SwsContext *sws;
    /* Debug statistics. */
    gboolean debug;
    unsigned video, audio, xruns, packets;
    gint64 stats_at;
} Decoder;

static int io_read(void *opaque, uint8_t *buf, int size)
{
    Player *p = opaque;
    for (;;) {
        ssize_t n = read(p->out_fd, buf, size);
        if (n > 0) return (int)n;
        if (n == 0) return AVERROR_EOF;
        if (errno != EINTR) return AVERROR(errno);
    }
}

static void video_frame(Decoder *d, AVFormatContext *fmt, AVStream *st, AVFrame *f)
{
    int w = f->width, h = f->height;
    if (w <= 0 || h <= 0) return;
    d->sws = sws_getCachedContext(d->sws, w, h, f->format, w, h, AV_PIX_FMT_BGR0, SWS_BILINEAR, NULL, NULL, NULL);
    if (!d->sws) return;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(s); return; }
    cairo_surface_flush(s);
    uint8_t *dst[4] = { cairo_image_surface_get_data(s) };
    int stride[4] = { cairo_image_surface_get_stride(s) };
    sws_scale(d->sws, (const uint8_t *const *)f->data, f->linesize, 0, h, dst, stride);
    cairo_surface_mark_dirty(s);

    Frame *frame = g_new0(Frame, 1);
    frame->surface = s;
    frame->pts = f->best_effort_timestamp == AV_NOPTS_VALUE ? 0 : f->best_effort_timestamp * av_q2d(st->time_base);
    AVRational sar = av_guess_sample_aspect_ratio(fmt, st, f);
    frame->aspect = (double)w / h * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0);

    Player *p = d->p;
    g_mutex_lock(&p->lock);
    while (p->frames.length >= MAX_QUEUED) frame_free(g_queue_pop_head(&p->frames));
    g_queue_push_tail(&p->frames, frame);
    p->state = PLAYER_PLAYING;
    g_mutex_unlock(&p->lock);
}

static gboolean audio_open(Decoder *d)
{
    if (d->pcm) return TRUE;
    if (d->audio_failed) return FALSE;
    int err = snd_pcm_open(&d->pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
    if (err >= 0)
        err = snd_pcm_set_params(d->pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, AUDIO_RATE, 1, AUDIO_LATENCY_US);
    if (err < 0) {
        g_warning("ALSA: %s; playing without sound", snd_strerror(err));
        if (d->pcm) snd_pcm_close(d->pcm);
        d->pcm = NULL;
        d->audio_failed = TRUE;
        return FALSE;
    }
    return TRUE;
}

static void audio_frame(Decoder *d, AVStream *st, AVFrame *f)
{
    if (!audio_open(d) || f->nb_samples <= 0 || f->sample_rate <= 0) return;
    if (!d->swr || d->swr_rate != f->sample_rate || d->swr_format != f->format || d->swr_channels != f->ch_layout.nb_channels) {
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        swr_free(&d->swr);
        if (swr_alloc_set_opts2(&d->swr, &stereo, AV_SAMPLE_FMT_S16, AUDIO_RATE, &f->ch_layout, f->format, f->sample_rate, 0, NULL) < 0 ||
            swr_init(d->swr) < 0) {
            swr_free(&d->swr);
            return;
        }
        d->swr_rate = f->sample_rate; d->swr_format = f->format; d->swr_channels = f->ch_layout.nb_channels;
    }
    int cap = swr_get_out_samples(d->swr, f->nb_samples);
    if (cap > d->pcm_cap) { d->pcm_buf = g_renew(int16_t, d->pcm_buf, cap * 2); d->pcm_cap = cap; }
    uint8_t *out[1] = { (uint8_t *)d->pcm_buf };
    int n = swr_convert(d->swr, out, cap, (const uint8_t **)f->extended_data, f->nb_samples);
    for (int done = 0; n > 0 && done < n;) {
        snd_pcm_sframes_t w = snd_pcm_writei(d->pcm, d->pcm_buf + done * 2, n - done);
        if (w < 0) {
            d->xruns++;
            if (snd_pcm_recover(d->pcm, (int)w, 1) < 0) return;
            continue;
        }
        done += (int)w;
    }
    if (f->best_effort_timestamp == AV_NOPTS_VALUE) return;
    double end = f->best_effort_timestamp * av_q2d(st->time_base) + (double)f->nb_samples / f->sample_rate;
    snd_pcm_sframes_t delay = 0;
    if (snd_pcm_delay(d->pcm, &delay) < 0) return;
    Player *p = d->p;
    g_mutex_lock(&p->lock);
    p->audio_pts = end - (double)delay / AUDIO_RATE;
    p->audio_at = g_get_monotonic_time();
    p->audio_valid = TRUE;
    g_mutex_unlock(&p->lock);
}

static AVCodecContext *open_decoder(AVStream *st)
{
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return NULL;
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx || avcodec_parameters_to_context(ctx, st->codecpar) < 0 || avcodec_open2(ctx, codec, NULL) < 0) {
        avcodec_free_context(&ctx);
        return NULL;
    }
    return ctx;
}

static gpointer decode_thread(gpointer data)
{
    Player *p = data;
    Decoder d = { .p = p, .debug = (g_getenv("BANANUI_TV_DEBUG") != NULL || g_getenv("KYF31_TV_DEBUG") != NULL), .stats_at = g_get_monotonic_time() };
    AVFormatContext *fmt = avformat_alloc_context();
    uint8_t *iobuf = av_malloc(IO_BUFFER);
    AVIOContext *io = avio_alloc_context(iobuf, IO_BUFFER, 0, p, io_read, NULL, NULL);
    AVCodecContext *vctx = NULL, *actx = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    const char *failure = NULL;
    int vi = -1, ai = -1;

    fmt->pb = io;
    fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    /* 1seg is about 400 kbit/s: probe about 2 s of it, not ffmpeg's default 5 MB. */
    fmt->probesize = 96 * 1024;
    fmt->max_analyze_duration = 2 * AV_TIME_BASE;
    if (avformat_open_input(&fmt, NULL, av_find_input_format("mpegts"), NULL) < 0) {
        failure = "放送の形式が読み取れません";
        fmt = NULL;
        goto out;
    }
    avformat_find_stream_info(fmt, NULL);
    vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, vi, NULL, 0);
    if (vi >= 0) vctx = open_decoder(fmt->streams[vi]);
    if (ai >= 0) actx = open_decoder(fmt->streams[ai]);
    if (!vctx && !actx) { failure = "映像と音声が見つかりません"; goto out; }

    while (!g_atomic_int_get(&p->stopping) && av_read_frame(fmt, pkt) >= 0) {
        AVCodecContext *ctx = pkt->stream_index == vi ? vctx : pkt->stream_index == ai ? actx : NULL;
        d.packets++;
        if (d.debug && g_get_monotonic_time() - d.stats_at >= 5 * G_USEC_PER_SEC) {
            g_mutex_lock(&p->lock);
            guint queued = p->frames.length;
            g_mutex_unlock(&p->lock);
            g_printerr("tv: %u packets, %u video, %u audio frames, %u xruns, %u queued in 5 s\n", d.packets, d.video, d.audio, d.xruns, queued);
            d.packets = d.video = d.audio = d.xruns = 0;
            d.stats_at = g_get_monotonic_time();
        }
        if (ctx && avcodec_send_packet(ctx, pkt) >= 0) {
            while (avcodec_receive_frame(ctx, frame) >= 0) {
                if (ctx == vctx) { d.video++; video_frame(&d, fmt, fmt->streams[vi], frame); }
                else { d.audio++; audio_frame(&d, fmt->streams[ai], frame); }
                av_frame_unref(frame);
            }
        }
        av_packet_unref(pkt);
    }
    if (!g_atomic_int_get(&p->stopping)) failure = "受信が止まりました";
out:
    if (failure && !g_atomic_int_get(&p->stopping)) set_state(p, PLAYER_FAILED, failure);
    if (d.pcm) { snd_pcm_drop(d.pcm); snd_pcm_close(d.pcm); }
    swr_free(&d.swr);
    sws_freeContext(d.sws);
    g_free(d.pcm_buf);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&vctx);
    avcodec_free_context(&actx);
    if (fmt) avformat_close_input(&fmt);
    else avformat_free_context(fmt);
    if (io) { av_freep(&io->buffer); avio_context_free(&io); }
    return NULL;
}

/* ------------------------------------------------------------------ receiver process */

static void receiver_line(Player *p, const char *line)
{
    int rssi;
    const char *khz = strstr(line, " kHz: ");
    if (khz) {
        const char *r = strstr(khz, "RSSI ");
        g_autofree char *detail = r && sscanf(r, "RSSI %d", &rssi) == 1 ? g_strdup_printf("信号 %d dBm", rssi) : NULL;
        if (strstr(khz, "no lock")) set_state(p, PLAYER_NO_SIGNAL, detail);
        else set_state(p, player_state(p) == PLAYER_PLAYING ? PLAYER_PLAYING : PLAYER_TUNING, detail);
    } else if (!g_str_has_prefix(line, "chip id") && !strstr(line, " packets (")) {
        g_mutex_lock(&p->lock);
        g_free(p->detail);
        p->detail = g_utf8_make_valid(line, -1);
        g_mutex_unlock(&p->lock);
    }
    if (p->changed) p->changed(p->data);
}

static gboolean receiver_output(GIOChannel *channel, GIOCondition condition, gpointer data)
{
    Player *p = data;
    char *line = NULL;
    gsize len = 0;
    GIOStatus status;
    while ((status = g_io_channel_read_line(channel, &line, &len, NULL, NULL)) == G_IO_STATUS_NORMAL) {
        g_strchomp(line);
        receiver_line(p, line);
        g_free(line);
    }
    if (status == G_IO_STATUS_EOF || status == G_IO_STATUS_ERROR || (condition & (G_IO_HUP | G_IO_ERR))) {
        p->err_watch = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void receiver_exited(GPid pid, gint status, gpointer data)
{
    Player *p = data;
    p->child_watch = 0;
    g_spawn_close_pid(pid);
    p->pid = 0;
    if (!g_atomic_int_get(&p->stopping) && player_state(p) != PLAYER_FAILED)
        set_state(p, PLAYER_FAILED, "受信を続けられません");
    if (p->changed) p->changed(p->data);
}

gboolean player_start(Player *p, int channel, GError **error)
{
    player_stop(p);
    const char *isdbt = g_getenv("BANANUI_TV_TUNER");
    if (!isdbt || !*isdbt) isdbt = g_getenv("KYF31_ISDBT");
    g_autofree char *number = g_strdup_printf("%d", channel);
    char *argv[] = { (char *)(isdbt && *isdbt ? isdbt : "kyf31-isdbt"), "-c", number, NULL };
    int err_fd = -1;
    if (!g_spawn_async_with_pipes(NULL, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_SEARCH_PATH,
                                  NULL, NULL, &p->pid, NULL, &p->out_fd, &err_fd, error))
        return FALSE;
    g_atomic_int_set(&p->stopping, 0);
    set_state(p, PLAYER_TUNING, "");
    p->audio_valid = FALSE;
    p->wall_valid = FALSE;
    p->err = g_io_channel_unix_new(err_fd);
    g_io_channel_set_close_on_unref(p->err, TRUE);
    g_io_channel_set_flags(p->err, G_IO_FLAG_NONBLOCK, NULL);
    p->err_watch = g_io_add_watch(p->err, G_IO_IN | G_IO_HUP | G_IO_ERR, receiver_output, p);
    p->child_watch = g_child_watch_add(p->pid, receiver_exited, p);
    p->thread = g_thread_new("tv-decoder", decode_thread, p);
    return TRUE;
}

void player_stop(Player *p)
{
    g_atomic_int_set(&p->stopping, 1);
    if (p->child_watch) { g_source_remove(p->child_watch); p->child_watch = 0; }
    if (p->pid) {
        /* The receiver powers the tuner off on SIGTERM; its exit closes the pipe, which
         * ends the decoder's read. */
        kill(p->pid, SIGTERM);
        int status;
        for (int i = 0; i < 40 && waitpid(p->pid, &status, WNOHANG) == 0; i++) g_usleep(50000);
        if (waitpid(p->pid, &status, WNOHANG) == 0) { kill(p->pid, SIGKILL); waitpid(p->pid, &status, 0); }
        g_spawn_close_pid(p->pid);
        p->pid = 0;
    }
    if (p->thread) { g_thread_join(p->thread); p->thread = NULL; }
    if (p->out_fd >= 0) { close(p->out_fd); p->out_fd = -1; }
    if (p->err_watch) { g_source_remove(p->err_watch); p->err_watch = 0; }
    if (p->err) { g_io_channel_unref(p->err); p->err = NULL; }
    g_mutex_lock(&p->lock);
    g_queue_clear_full(&p->frames, (GDestroyNotify)frame_free);
    p->state = PLAYER_IDLE;
    p->audio_valid = FALSE;
    g_mutex_unlock(&p->lock);
    p->wall_valid = FALSE;
}

PlayerState player_state(Player *p)
{
    g_mutex_lock(&p->lock);
    PlayerState state = p->state;
    g_mutex_unlock(&p->lock);
    return state;
}

char *player_dup_detail(Player *p)
{
    g_mutex_lock(&p->lock);
    char *detail = p->detail && *p->detail ? g_strdup(p->detail) : NULL;
    g_mutex_unlock(&p->lock);
    return detail;
}

cairo_surface_t *player_take_frame(Player *p, double *aspect)
{
    gint64 now = g_get_monotonic_time();
    Frame *pick = NULL;
    double clock;

    g_mutex_lock(&p->lock);
    Frame *head = g_queue_peek_head(&p->frames);
    if (!head) { g_mutex_unlock(&p->lock); return NULL; }
    if (p->audio_valid && now - p->audio_at < AUDIO_STALE_US) {
        clock = p->audio_pts + (now - p->audio_at) / 1e6;
    } else {
        if (!p->wall_valid) { p->wall_pts = head->pts; p->wall_at = now; p->wall_valid = TRUE; }
        clock = p->wall_pts + (now - p->wall_at) / 1e6;
    }
    if (head->pts - clock > RESYNC_SECONDS || clock - head->pts > RESYNC_SECONDS) {
        /* A jump in the timestamps (or audio far from the video): show the next frame
         * and follow the wall clock from it. */
        p->wall_pts = head->pts; p->wall_at = now; p->wall_valid = TRUE;
        p->audio_valid = FALSE;
        clock = head->pts;
    }
    while ((head = g_queue_peek_head(&p->frames)) && head->pts <= clock) {
        if (pick) frame_free(pick);
        pick = g_queue_pop_head(&p->frames);
    }
    g_mutex_unlock(&p->lock);
    if (!pick) return NULL;
    cairo_surface_t *surface = pick->surface;
    if (aspect) *aspect = pick->aspect;
    pick->surface = NULL;
    frame_free(pick);
    return surface;
}
