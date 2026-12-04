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

/*
 * Sound output runs in its own thread, fed through a ring of converted samples. The phone's
 * dmix holds only 80 ms, less than decoding and scaling one picture takes there, so a decode
 * thread that also wrote the pcm let it run dry between pictures: 0.1 s of sound, 0.1 s of
 * silence. The ring holds 0.5 s and the decoder blocks while it is full, so sound paces the
 * reading as before.
 */
#define SOUND_RING (48000 / 2)
#define SOUND_CHUNK 960
static struct {
    GMutex lock;
    GCond cond;
    snd_pcm_t *pcm;
    int16_t ring[SOUND_RING * 2];
    int head, fill;
    /* Time just after the last queued frame. */
    double end_pts;
    /* hold: paused, the pcm is closed and the ring kept; flush: drop everything queued;
     * drain: play out what is queued and report back with drained. */
    gboolean hold, flush, drain, drained, quit;
    /* The time playing now, as of clock_at; -1 while the sound is not going out. */
    double clock;
    gint64 clock_at;
    /* Bumped by every flush, so a clock measured across one is not published. */
    guint generation;
} sound;

/* Lock order: sound.lock, then app.lock. Never take sound.lock while holding app.lock. */
static gboolean player_interrupted(void)
{
    g_mutex_lock(&app.lock);
    gboolean r = app.stop || app.paused || app.seek >= 0;
    g_mutex_unlock(&app.lock);
    return r;
}
static gboolean player_paused(void)
{
    g_mutex_lock(&app.lock);
    gboolean r = app.paused;
    g_mutex_unlock(&app.lock);
    return r;
}
static gpointer sound_main(gpointer data)
{
    int16_t chunk[SOUND_CHUNK * 2];
    g_mutex_lock(&sound.lock);
    while (TRUE) {
        if (sound.flush) {
            close_pcm(&sound.pcm);
            sound.fill = 0;
            sound.clock = -1;
            sound.flush = FALSE;
            g_cond_broadcast(&sound.cond);
        }
        if (sound.quit)
            break;
        if (sound.hold) {
            if (sound.pcm) {
                snd_pcm_t *pcm = sound.pcm;
                sound.pcm = NULL;
                sound.clock = -1;
                g_mutex_unlock(&sound.lock);
                close_pcm(&pcm);
                g_mutex_lock(&sound.lock);
                continue;
            }
            g_cond_wait(&sound.cond, &sound.lock);
            continue;
        }
        if (player_paused()) {
            /* Paused while the decoder is busy (it holds the sound once it notices). */
            snd_pcm_t *pcm = sound.pcm;
            sound.pcm = NULL;
            sound.clock = -1;
            g_mutex_unlock(&sound.lock);
            close_pcm(&pcm);
            g_mutex_lock(&sound.lock);
            g_cond_wait_until(&sound.cond, &sound.lock, g_get_monotonic_time() + 50000);
            continue;
        }
        if (sound.fill == 0) {
            if (sound.drain) {
                snd_pcm_t *pcm = sound.pcm;
                g_mutex_unlock(&sound.lock);
                if (pcm)
                    snd_pcm_drain(pcm);
                g_mutex_lock(&sound.lock);
                sound.drain = FALSE;
                sound.drained = TRUE;
                sound.clock = -1;
                g_cond_broadcast(&sound.cond);
                continue;
            }
            g_cond_wait(&sound.cond, &sound.lock);
            continue;
        }
        int n = MIN(sound.fill, SOUND_CHUNK);
        int start = (sound.head - sound.fill + SOUND_RING) % SOUND_RING;
        for (int i = 0; i < n; i++) {
            int k = (start + i) % SOUND_RING;
            chunk[i * 2] = sound.ring[k * 2];
            chunk[i * 2 + 1] = sound.ring[k * 2 + 1];
        }
        sound.fill -= n;
        double chunk_end = sound.end_pts - (double)sound.fill / 48000;
        guint generation = sound.generation;
        if (!sound.pcm)
            sound.pcm = open_pcm();
        snd_pcm_t *pcm = sound.pcm;
        g_cond_broadcast(&sound.cond);
        g_mutex_unlock(&sound.lock);

        g_mutex_lock(&app.lock);
        int vol = app.volume;
        g_mutex_unlock(&app.lock);
        for (int i = 0; i < n * 2; i++)
            chunk[i] = CLAMP((int)chunk[i] * vol / 100, -32768, 32767);
        double clock = -1;
        if (pcm) {
            gboolean written = TRUE;
            for (int i = 0; i < n;) {
                snd_pcm_sframes_t w = snd_pcm_writei(pcm, chunk + i * 2, n - i);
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
            /* A prepared pcm holding none of what was just written never starts; then the
             * sound is not going out and must not drive the clock. */
            if (written &&
                (state == SND_PCM_STATE_RUNNING ||
                 (state == SND_PCM_STATE_PREPARED && delay > 0)))
                clock = video_audio_clock(chunk_end, 0, 48000, delay, 48000);
        }

        g_mutex_lock(&sound.lock);
        if (generation == sound.generation && !sound.flush) {
            sound.clock = clock;
            sound.clock_at = g_get_monotonic_time();
        }
        g_mutex_unlock(&sound.lock);
        if (clock >= 0) {
            g_mutex_lock(&app.lock);
            /* The pcm delay wobbles by ~0.1 s; never let the shown time step back (seeks
             * set the position directly). */
            if (generation == sound.generation)
                app.position = MAX(app.position, clock);
            g_mutex_unlock(&app.lock);
        }
        g_mutex_lock(&sound.lock);
    }
    g_mutex_unlock(&sound.lock);
    close_pcm(&sound.pcm);
    return NULL;
}
/* Queue converted 48 kHz stereo samples; blocks while the ring is full. Gives up on a pause,
 * a seek or a stop (the sound thread stops taking samples while paused). */
static void sound_push(const int16_t *samples, int n, double pts)
{
    g_mutex_lock(&sound.lock);
    for (int i = 0; i < n;) {
        gboolean give_up = FALSE;
        while (sound.fill == SOUND_RING && !sound.quit && !sound.flush) {
            if (!g_cond_wait_until(&sound.cond, &sound.lock, g_get_monotonic_time() + 50000) &&
                (give_up = player_interrupted()))
                break;
        }
        if (give_up || sound.quit || sound.flush)
            break;
        int m = MIN(n - i, SOUND_RING - sound.fill);
        for (int j = 0; j < m; j++) {
            sound.ring[sound.head * 2] = samples[(i + j) * 2];
            sound.ring[sound.head * 2 + 1] = samples[(i + j) * 2 + 1];
            sound.head = (sound.head + 1) % SOUND_RING;
        }
        sound.fill += m;
        i += m;
        sound.end_pts = pts + (double)i / 48000;
        g_cond_broadcast(&sound.cond);
    }
    g_mutex_unlock(&sound.lock);
}
/* Drop the queued sound and close the pcm; returns once the sound thread has done so. */
static void sound_flush(void)
{
    g_mutex_lock(&sound.lock);
    sound.generation++;
    sound.flush = TRUE;
    sound.drain = sound.drained = FALSE;
    g_cond_broadcast(&sound.cond);
    while (sound.flush)
        g_cond_wait(&sound.cond, &sound.lock);
    g_mutex_unlock(&sound.lock);
}
static void sound_hold(gboolean hold)
{
    g_mutex_lock(&sound.lock);
    sound.hold = hold;
    if (hold)
        sound.clock = -1;
    g_cond_broadcast(&sound.cond);
    g_mutex_unlock(&sound.lock);
}
/* Play out what is queued; returns when it has been heard (or on a flush or quit). */
static void sound_drain(void)
{
    g_mutex_lock(&sound.lock);
    sound.drain = TRUE;
    sound.drained = FALSE;
    g_cond_broadcast(&sound.cond);
    while (sound.drain && !sound.drained && !sound.quit && !sound.flush && !sound.hold) {
        if (!g_cond_wait_until(&sound.cond, &sound.lock, g_get_monotonic_time() + 50000) &&
            player_interrupted())
            break;
    }
    sound.drain = FALSE;
    g_mutex_unlock(&sound.lock);
}
/* The time playing now, or -1 while the sound is not going out. */
static double sound_clock(void)
{
    g_mutex_lock(&sound.lock);
    double clock = sound.clock >= 0 ? sound.clock + (g_get_monotonic_time() - sound.clock_at) / 1e6
                                    : -1;
    g_mutex_unlock(&sound.lock);
    return clock;
}

/*
 * Pictures are shown by their own thread from a short queue. A decoder that waited for each
 * picture's time before reading on had only the sound up to that picture read (~60 ms here),
 * and the sound ran dry while the picture was scaled. With the queue the decoder reads up to
 * 0.5 s ahead, bounded by the sound ring and this queue.
 */
#define VIDEO_QUEUE 8
static struct {
    GMutex lock;
    GCond cond;
    AVFrame *frame[VIDEO_QUEUE];
    double pts[VIDEO_QUEUE];
    int head, count;
    gboolean quit, has_audio;
    /* Pictures dropped as late since the decoder last looked. */
    int late;
    /* The clock without sound: base_pts at base. audio_clock is the sound's last report. */
    gint64 base;
    double base_pts, audio_clock;
    AVFormatContext *fmt;
    AVStream *st;
} vq;

static void vq_clear_locked(void)
{
    while (vq.count > 0) {
        av_frame_free(&vq.frame[vq.head]);
        vq.head = (vq.head + 1) % VIDEO_QUEUE;
        vq.count--;
    }
}
/* Drop the queued pictures and restart the clock at pts (a seek or a resume). */
static void vq_restart(double pts)
{
    g_mutex_lock(&vq.lock);
    vq_clear_locked();
    vq.base = g_get_monotonic_time();
    vq.base_pts = pts;
    vq.audio_clock = -1;
    vq.late = 0;
    g_cond_broadcast(&vq.cond);
    g_mutex_unlock(&vq.lock);
}
/* Restart the clock at pts and keep the queued pictures (a resume). */
static void vq_restart_clock(double pts)
{
    g_mutex_lock(&vq.lock);
    vq.base = g_get_monotonic_time();
    vq.base_pts = pts;
    vq.audio_clock = -1;
    g_cond_broadcast(&vq.cond);
    g_mutex_unlock(&vq.lock);
}
/* The playing time: the sound's while it goes out, else the wall clock. With vq.lock held. */
static double vq_clock_locked(void)
{
    double clock = vq.has_audio ? sound_clock() : -1;
    if (clock >= 0) {
        vq.audio_clock = clock;
        return clock;
    }
    if (vq.audio_clock >= 0) {
        /* The sound stopped going out: carry on from where it was. */
        vq.base = g_get_monotonic_time();
        vq.base_pts = vq.audio_clock;
        vq.audio_clock = -1;
    }
    return vq.base_pts + (g_get_monotonic_time() - vq.base) / 1e6;
}
/* Queue a decoded picture; waits while the queue is full, gives up on a pause, seek or stop.
 * Returns whether the shower dropped pictures as late since the last call. */
static gboolean vq_push(AVFrame *f, double pts)
{
    g_mutex_lock(&vq.lock);
    while (vq.count == VIDEO_QUEUE) {
        if (!g_cond_wait_until(&vq.cond, &vq.lock, g_get_monotonic_time() + 50000) &&
            player_interrupted())
            break;
    }
    if (vq.count < VIDEO_QUEUE) {
        int k = (vq.head + vq.count) % VIDEO_QUEUE;
        vq.frame[k] = av_frame_clone(f);
        vq.pts[k] = pts;
        if (vq.frame[k])
            vq.count++;
        g_cond_broadcast(&vq.cond);
    }
    gboolean late = vq.late > 0;
    vq.late = 0;
    g_mutex_unlock(&vq.lock);
    return late;
}
/* Wait until the shower has shown or dropped everything queued (the end of the file). */
static void vq_wait_empty(void)
{
    g_mutex_lock(&vq.lock);
    while (vq.count > 0) {
        if (!g_cond_wait_until(&vq.cond, &vq.lock, g_get_monotonic_time() + 50000) &&
            player_interrupted())
            break;
    }
    g_mutex_unlock(&vq.lock);
}
static gpointer show_main(gpointer data)
{
    struct SwsContext *sws = NULL;
    g_mutex_lock(&vq.lock);
    while (!vq.quit) {
        if (vq.count == 0) {
            g_cond_wait(&vq.cond, &vq.lock);
            continue;
        }
        if (player_paused()) {
            /* The decoder pushes nothing while paused; it restarts the clock on resume. */
            g_cond_wait_until(&vq.cond, &vq.lock, g_get_monotonic_time() + 50000);
            continue;
        }
        double pts = vq.pts[vq.head];
        double clock = vq_clock_locked();
        if (!video_frame_late(pts, clock) && pts > clock) {
            /* Woken early by a push, a seek (which clears the queue) or a stop. */
            g_cond_wait_until(&vq.cond, &vq.lock,
                              g_get_monotonic_time() + (gint64)(MIN(pts - clock, 0.1) * 1e6));
            continue;
        }
        AVFrame *f = vq.frame[vq.head];
        vq.head = (vq.head + 1) % VIDEO_QUEUE;
        vq.count--;
        gboolean late = video_frame_late(pts, clock);
        if (late)
            vq.late++;
        double audio_clock = vq.audio_clock;
        g_cond_broadcast(&vq.cond);
        g_mutex_unlock(&vq.lock);
        if (late) {
            g_mutex_lock(&app.lock);
            app.dropped++;
            g_mutex_unlock(&app.lock);
        } else
            publish_video_frame(&sws, vq.fmt, vq.st, f, pts, audio_clock);
        av_frame_free(&f);
        g_mutex_lock(&vq.lock);
    }
    vq_clear_locked();
    g_mutex_unlock(&vq.lock);
    sws_freeContext(sws);
    return NULL;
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
    GThread *sound_thread = NULL, *show_thread = NULL;
    int vi, ai;
    /* The clock for sound-only files when there is no sound output. */
    gint64 base = g_get_monotonic_time();
    double basepts = 0;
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
    if (has_audio) {
        g_mutex_lock(&sound.lock);
        sound.pcm = pcm;
        pcm = NULL;
        sound.head = sound.fill = 0;
        sound.hold = sound.flush = sound.drain = sound.drained = sound.quit = FALSE;
        sound.clock = -1;
        sound.generation++;
        g_mutex_unlock(&sound.lock);
        sound_thread = g_thread_new("video-sound", sound_main, NULL);
    }
    if (v) {
        g_mutex_lock(&vq.lock);
        vq.quit = FALSE;
        vq.has_audio = has_audio;
        vq.fmt = fmt;
        vq.st = fmt->streams[vi];
        g_mutex_unlock(&vq.lock);
        vq_restart(0);
        show_thread = g_thread_new("video-show", show_main, NULL);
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
        gboolean hold = has_audio && app.paused && !app.stop && app.seek < 0;
        g_mutex_unlock(&app.lock);
        /* Outside app.lock (see the lock order). */
        if (hold)
            sound_hold(TRUE);
        g_mutex_lock(&app.lock);
        while (app.paused && !app.stop && app.seek < 0) {
            awake(FALSE);
            g_cond_wait(&app.cond, &app.lock);
            base = g_get_monotonic_time();
            basepts = app.position;
        }
        gboolean stop = app.stop;
        double seek = app.seek;
        /* Show the target at once: the OSD falls back to the position when seek is -1. */
        if (seek >= 0)
            app.position = seek;
        app.seek = -1;
        gboolean paused = app.paused;
        g_mutex_unlock(&app.lock);
        if (hold) {
            sound_hold(FALSE);
            /* The sound resumes from the ring; until it reports, count from the pause. */
            if (v)
                vq_restart_clock(basepts);
        }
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
            if (has_audio)
                sound_flush();
            base = g_get_monotonic_time();
            basepts = seek;
            floor_v = floor_a = seek;
            if (v)
                vq_restart(seek);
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
                if (v)
                    vq_wait_empty();
                if (has_audio)
                    sound_drain();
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
                } else if (ctx == a && has_audio && f->sample_rate > 0) {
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
                        sound_push(samples, n, pts);
                    }
                } else if (ctx == a && !has_audio && !v) {
                    double clock = basepts + (g_get_monotonic_time() - base) / 1e6;
                    if (pts > clock)
                        g_usleep((gulong)(MIN(pts - clock, 0.2) * 1e6));
                    g_mutex_lock(&app.lock);
                    app.position = MAX(app.position, pts);
                    g_mutex_unlock(&app.lock);
                } else if (ctx == v) {
                    /* Behind: skip the pictures nothing refers to until it catches up. */
                    enum AVDiscard skip = vq_push(f, pts) ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
                    v->skip_loop_filter = skip;
                    v->skip_frame = skip;
                }
                av_frame_unref(f);
            }
        av_packet_unref(pkt);
        if (drain_phase)
            drain_phase++;
    }
end:
    if (show_thread) {
        g_mutex_lock(&vq.lock);
        vq.quit = TRUE;
        g_cond_broadcast(&vq.cond);
        g_mutex_unlock(&vq.lock);
        g_thread_join(show_thread);
    }
    if (sound_thread) {
        g_mutex_lock(&sound.lock);
        sound.quit = TRUE;
        g_cond_broadcast(&sound.cond);
        g_mutex_unlock(&sound.lock);
        g_thread_join(sound_thread);
    }
    close_pcm(&pcm);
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
