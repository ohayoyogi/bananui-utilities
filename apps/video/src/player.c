/* SPDX-License-Identifier: MIT */
#include "app.h"
#include <glib/gstdio.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <alsa/asoundlib.h>
#include <unistd.h>
#include <math.h>
void awake(gboolean on)
{
    if (on) {
        g_autofree char *dir = g_path_get_dirname(app.awake);
        g_autofree char *pid = g_strdup_printf("%d\n", (int)getpid());
        g_mkdir_with_parents(dir, 0755);
        g_file_set_contents(app.awake, pid, -1, NULL);
    } else
        g_unlink(app.awake);
}
static AVCodecContext *decoder(AVStream *st, gboolean slice_only)
{
    const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
    if (!c)
        return NULL;
    AVCodecContext *d = avcodec_alloc_context3(c);
    if (!d)
        return NULL;
    d->thread_count = (int)g_get_num_processors();
    /* Frame threading hands each picture back thread_count - 1 packets late. When audio
     * paces the reading, that is 0.2 s at 15 fps (the screen recorder's rate) and every
     * frame is dropped as late. Slice threads add no delay; the recorder's H.264 is sliced. */
    if (slice_only)
        d->thread_type = FF_THREAD_SLICE;
    if (avcodec_parameters_to_context(d, st->codecpar) < 0 || avcodec_open2(d, c, NULL) < 0)
        avcodec_free_context(&d);
    return d;
}
static void fail(const char *message)
{
    g_mutex_lock(&app.lock);
    g_free(app.error);
    app.error = g_strdup(message);
    app.paused = TRUE;
    g_mutex_unlock(&app.lock);
    request_redraw();
}
/* Scale once to the destination buffer size; Cairo only rotates and copies pixels. */
static void publish_video_frame(struct SwsContext **sws, AVFormatContext *fmt, AVStream *st,
                                AVFrame *f, double pts, double audio_clock)
{
    AVRational sar = av_guess_sample_aspect_ratio(fmt, st, f);
    double aspect = (double)f->width / f->height * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1);
    g_mutex_lock(&app.lock);
    gboolean rotated = app.rotate;
    int pw = app.pixel_width, ph = app.pixel_height;
    g_mutex_unlock(&app.lock);
    double dw, dh;
    video_fit(MAX(1, pw), MAX(1, ph), aspect, rotated, &dw, &dh);
    int w = MAX(1, (int)(rotated ? dh : dw)), h = MAX(1, (int)(rotated ? dw : dh));
    *sws = sws_getCachedContext(*sws, f->width, f->height, f->format, w, h, AV_PIX_FMT_BGR0,
                                SWS_FAST_BILINEAR, NULL, NULL, NULL);
    if (*sws) {
        cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
        uint8_t *dst[] = {cairo_image_surface_get_data(surface)};
        int stride[] = {cairo_image_surface_get_stride(surface)};
        sws_scale(*sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, dst, stride);
        cairo_surface_mark_dirty(surface);
        g_mutex_lock(&app.lock);
        if (app.frame)
            cairo_surface_destroy(app.frame);
        app.frame = surface;
        app.aspect = aspect;
        if (audio_clock < 0)
            app.position = MAX(app.position, pts);
        g_mutex_unlock(&app.lock);
        request_redraw();
    }
}
/*
 * Open the default ALSA device for 48 kHz stereo. The pcm is closed and opened again after
 * every pause and seek: on the phone, a pcm that was dropped and prepared accepted writes
 * without ever starting, so the audio clock ran at decode speed and every video frame was
 * dropped as late.
 */
static snd_pcm_t *open_pcm(void)
{
    snd_pcm_t *pcm = NULL;
    int err = snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
    if (err >= 0)
        err = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2,
                                 48000, 1, 200000);
    if (err < 0) {
        if (pcm)
            snd_pcm_close(pcm);
        return NULL;
    }
    return pcm;
}
static void close_pcm(snd_pcm_t **pcm)
{
    if (*pcm) {
        snd_pcm_drop(*pcm);
        snd_pcm_close(*pcm);
        *pcm = NULL;
    }
}
static gpointer decode(gpointer data)
{
    AVFormatContext *fmt = NULL;
    AVCodecContext *v = NULL, *a = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    struct SwsContext *sws = NULL;
    SwrContext *swr = NULL;
    snd_pcm_t *pcm = NULL;
    int vi, ai;
    gint64 base = g_get_monotonic_time();
    double basepts = 0, audio_clock = -1;
    gint64 audio_at = 0;
    /* Seconds of sound queued in the pcm at audio_at. */
    double audio_queued = 0;
    int16_t *samples = NULL;
    int cap = 0, drain_phase = 0;
    /* drained: the decoders were sent the end-of-stream packet; preview: show one frame
     * after a seek while paused. */
    gboolean drained = FALSE, preview = FALSE;
    double origin = 0, floor_v = 0, floor_a = 0;
    if (avformat_open_input(&fmt, app.path, NULL, NULL) < 0 ||
        avformat_find_stream_info(fmt, NULL) < 0) {
        fail("動画ファイルを読み込めません");
        goto end;
    }
    origin = fmt->start_time == AV_NOPTS_VALUE ? 0 : (double)fmt->start_time / AV_TIME_BASE;
    vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (vi >= 0)
        v = decoder(fmt->streams[vi], ai >= 0);
    if (ai >= 0)
        a = decoder(fmt->streams[ai], FALSE);
    if (!v && !a) {
        fail("対応する映像や音声がありません");
        goto end;
    }
    /* has_audio: audio is played (the pcm is reopened after pauses and seeks). */
    gboolean has_audio = FALSE;
    if (a) {
        pcm = open_pcm();
        has_audio = pcm != NULL;
        if (!pcm) {
            g_mutex_lock(&app.lock);
            app.error = g_strdup("音声を出力できません。映像のみ再生します");
            app.warning_until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
            g_mutex_unlock(&app.lock);
        }
    }
    g_mutex_lock(&app.lock);
    app.duration = fmt->duration > 0 ? (double)fmt->duration / AV_TIME_BASE : 0;
    g_free(app.details);
    app.details = g_strdup_printf("映像: %s  %d×%d\nビットレート: %.0f kb/s",
                                  v ? avcodec_get_name(v->codec_id) : "なし", v ? v->width : 0,
                                  v ? v->height : 0, fmt->bit_rate / 1000.0);
    g_mutex_unlock(&app.lock);
    request_redraw();
    base = g_get_monotonic_time();
    while (TRUE) {
        g_mutex_lock(&app.lock);
        while (app.paused && !app.stop && app.seek < 0) {
            awake(FALSE);
            close_pcm(&pcm);
            g_cond_wait(&app.cond, &app.lock);
            if (has_audio && !pcm)
                pcm = open_pcm();
            base = g_get_monotonic_time();
            basepts = app.position;
            audio_clock = -1;
        }
        gboolean stop = app.stop;
        double seek = app.seek;
        /* Show the target at once: the OSD falls back to the position when seek is -1. */
        if (seek >= 0)
            app.position = seek;
        app.seek = -1;
        gboolean paused = app.paused;
        g_mutex_unlock(&app.lock);
        if (stop)
            break;
        if (seek >= 0) {
            av_seek_frame(fmt, -1, (int64_t)((seek + origin) * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
            if (drained) {
                /* A flushed decoder that has been drained to the end gives no more frames
                 * (seen with frame-threaded MPEG-4), so open fresh ones. */
                if (v) {
                    avcodec_free_context(&v);
                    v = decoder(fmt->streams[vi], ai >= 0);
                }
                if (a) {
                    avcodec_free_context(&a);
                    a = decoder(fmt->streams[ai], FALSE);
                }
                drained = FALSE;
            } else {
                if (v)
                    avcodec_flush_buffers(v);
                if (a)
                    avcodec_flush_buffers(a);
            }
            preview = paused && v;
            if (has_audio) {
                close_pcm(&pcm);
                pcm = open_pcm();
            }
            base = g_get_monotonic_time();
            basepts = seek;
            floor_v = floor_a = seek;
            audio_clock = -1;
            drain_phase = 0;
            g_mutex_lock(&app.lock);
            app.position = seek;
            g_mutex_unlock(&app.lock);
        }
        if (paused && !preview)
            continue;
        if (!drain_phase && av_read_frame(fmt, pkt) < 0)
            drain_phase = 1;
        if (drain_phase && preview) {
            /* Seeked to the very end while paused: nothing left to show. */
            preview = FALSE;
            drain_phase = 0;
            continue;
        }
        if (drain_phase) {
            drained = TRUE;
            if (drain_phase == 1 && !v)
                drain_phase++;
            if (drain_phase == 2 && !a)
                drain_phase++;
            if (drain_phase >= 3) {
                if (pcm)
                    snd_pcm_drain(pcm);
                g_mutex_lock(&app.lock);
                app.paused = TRUE;
                app.ended = TRUE;
                if (app.duration > 0)
                    app.position = app.duration;
                g_mutex_unlock(&app.lock);
                request_redraw();
                drain_phase = 0;
                continue;
            }
            pkt->stream_index = drain_phase == 1 ? vi : ai;
        }
        AVCodecContext *ctx = pkt->stream_index == vi ? v : pkt->stream_index == ai ? a : NULL;
        if (ctx && avcodec_send_packet(ctx, drain_phase ? NULL : pkt) >= 0)
            while (avcodec_receive_frame(ctx, f) >= 0) {
                AVStream *st = fmt->streams[pkt->stream_index];
                double pts = f->best_effort_timestamp == AV_NOPTS_VALUE
                                 ? 0
                                 : f->best_effort_timestamp * av_q2d(st->time_base) - origin;
                if ((ctx == v && pts < floor_v) || (ctx == a && pts < floor_a)) {
                    av_frame_unref(f);
                    continue;
                }
                if (preview && ctx == a) {
                    /* Paused: no sound while looking for the frame to show. */
                } else if (ctx == v && preview) {
                    publish_video_frame(&sws, fmt, st, f, pts, -1);
                    preview = FALSE;
                } else if (ctx == a && pcm && f->sample_rate > 0) {
                    if (!swr) {
                        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
                        if (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_S16, 48000,
                                                &f->ch_layout, f->format, f->sample_rate, 0,
                                                NULL) < 0 ||
                            swr_init(swr) < 0)
                            swr_free(&swr);
                    }
                    if (swr) {
                        int nmax = swr_get_out_samples(swr, f->nb_samples);
                        if (nmax > cap) {
                            cap = nmax;
                            samples = g_renew(int16_t, samples, cap * 2);
                        }
                        uint8_t *out[] = {(uint8_t *)samples};
                        int n = swr_convert(swr, out, cap, (const uint8_t **)f->extended_data,
                                            f->nb_samples);
                        g_mutex_lock(&app.lock);
                        int vol = app.volume;
                        g_mutex_unlock(&app.lock);
                        for (int i = 0; i < n * 2; i++)
                            samples[i] = CLAMP((int)samples[i] * vol / 100, -32768, 32767);
                        gboolean written = TRUE;
                        for (int i = 0; i < n;) {
                            snd_pcm_sframes_t w = snd_pcm_writei(pcm, samples + i * 2, n - i);
                            if (w < 0) {
                                if (snd_pcm_recover(pcm, (int)w, 1) < 0) {
                                    written = FALSE;
                                    break;
                                }
                            } else if (w == 0) {
                                written = FALSE;
                                break;
                            } else
                                i += (int)w;
                        }
                        snd_pcm_sframes_t delay = 0;
                        snd_pcm_delay(pcm, &delay);
                        snd_pcm_state_t state = snd_pcm_state(pcm);
                        /* A prepared pcm holding none of what was just written never starts. */
                        if (!written ||
                            (state != SND_PCM_STATE_RUNNING && state != SND_PCM_STATE_PREPARED) ||
                            (state == SND_PCM_STATE_PREPARED && delay <= 0)) {
                            /* The audio did not go out: do not let it drive the clock. */
                            audio_clock = -1;
                            base = g_get_monotonic_time();
                            basepts = pts;
                            av_frame_unref(f);
                            continue;
                        }
                        audio_clock =
                            video_audio_clock(pts, f->nb_samples, f->sample_rate, delay, 48000);
                        audio_at = g_get_monotonic_time();
                        audio_queued = (double)MAX(delay, 0) / 48000;
                        g_mutex_lock(&app.lock);
                        /* The pcm delay wobbles by ~0.1 s; never let the shown time step back
                         * (seeks set the position directly). */
                        app.position = MAX(app.position, audio_clock);
                        g_mutex_unlock(&app.lock);
                    }
                } else if (ctx == a && !pcm && !v) {
                    double clock = basepts + (g_get_monotonic_time() - base) / 1e6;
                    if (pts > clock)
                        g_usleep((gulong)(MIN(pts - clock, 0.2) * 1e6));
                    g_mutex_lock(&app.lock);
                    app.position = MAX(app.position, pts);
                    g_mutex_unlock(&app.lock);
                } else if (ctx == v) {
                    double clock = audio_clock >= 0
                                       ? audio_clock + (g_get_monotonic_time() - audio_at) / 1e6
                                       : basepts + (g_get_monotonic_time() - base) / 1e6;
                    if (video_frame_late(pts, clock)) {
                        g_mutex_lock(&app.lock);
                        app.dropped++;
                        g_mutex_unlock(&app.lock);
                        v->skip_loop_filter = AVDISCARD_NONREF;
                        v->skip_frame = AVDISCARD_NONREF;
                    } else {
                        v->skip_loop_filter = AVDISCARD_DEFAULT;
                        v->skip_frame = AVDISCARD_DEFAULT;
                        double wait = MIN(pts - clock, 0.2);
                        /* While audio drives the clock this thread also feeds the pcm, which
                         * holds well under 0.1 s here (the dmix buffer): waiting for a frame
                         * until the pcm ran dry made the sound crackle. Show the frame early
                         * rather than let the sound stop. */
                        if (audio_clock >= 0)
                            wait = MIN(wait, audio_queued -
                                                 (g_get_monotonic_time() - audio_at) / 1e6 - 0.03);
                        if (wait > 0)
                            g_usleep((gulong)(wait * 1e6));
                        publish_video_frame(&sws, fmt, st, f, pts, audio_clock);
                    }
                }
                av_frame_unref(f);
            }
        av_packet_unref(pkt);
        if (drain_phase)
            drain_phase++;
    }
end:
    if (pcm) {
        snd_pcm_drop(pcm);
        snd_pcm_close(pcm);
    }
    swr_free(&swr);
    sws_freeContext(sws);
    g_free(samples);
    av_frame_free(&f);
    av_packet_free(&pkt);
    avcodec_free_context(&v);
    avcodec_free_context(&a);
    avformat_close_input(&fmt);
    return NULL;
}
void stop_player(void)
{
    g_mutex_lock(&app.lock);
    app.stop = TRUE;
    g_cond_signal(&app.cond);
    g_mutex_unlock(&app.lock);
    if (app.thread) {
        g_thread_join(app.thread);
        app.thread = NULL;
    }
    awake(FALSE);
    if (app.frame) {
        cairo_surface_destroy(app.frame);
        app.frame = NULL;
    }
    g_clear_pointer(&app.path, g_free);
    g_clear_pointer(&app.error, g_free);
}
void play(const char *path)
{
    stop_player();
    app.path = g_strdup(path);
    app.player = TRUE;
    app.stop = FALSE;
    app.paused = FALSE;
    app.ended = FALSE;
    app.seek = -1;
    app.position = app.duration = 0;
    app.warning_until = 0;
    app.dropped = 0;
    app.overlay = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
    app.thread = g_thread_new("video", decode, NULL);
    awake(TRUE);
}
