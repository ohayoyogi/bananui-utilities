/* SPDX-License-Identifier: MIT */
#include "video-core.h"
#include "ui.h"
#include <bananui/systemsoftkeys.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <alsa/asoundlib.h>
#include <signal.h>
#include <unistd.h>
#include <math.h>

static struct {
 bWindow *wnd; GMainLoop *loop; GPtrArray *files; int selected; gboolean player, direct, rotate, menu, info;
 char *path, *error, *awake; GThread *thread, *probe; GMutex lock; GCond cond;
 gboolean stop, paused; double seek, position, duration, aspect; int volume, dropped;
 cairo_surface_t *frame; gint64 overlay, warning_until; char *details;
} app;
static void awake(gboolean on) {
 if (on) { g_autofree char *dir = g_path_get_dirname(app.awake); g_autofree char *pid = g_strdup_printf("%d\n", (int)getpid()); g_mkdir_with_parents(dir,0755); g_file_set_contents(app.awake,pid,-1,NULL); }
 else g_unlink(app.awake);
}
static AVCodecContext *decoder(AVStream *st) {
 const AVCodec *c=avcodec_find_decoder(st->codecpar->codec_id); if (!c) return NULL;
 AVCodecContext *d=avcodec_alloc_context3(c); if (!d) return NULL;
 d->thread_count=(int)g_get_num_processors();
 if (avcodec_parameters_to_context(d,st->codecpar)<0 || avcodec_open2(d,c,NULL)<0) avcodec_free_context(&d);
 return d;
}
static void fail(const char *message) { g_mutex_lock(&app.lock); g_free(app.error); app.error=g_strdup(message); app.paused=TRUE; g_mutex_unlock(&app.lock); }
static gpointer decode(gpointer data) {
 AVFormatContext *fmt=NULL; AVCodecContext *v=NULL,*a=NULL; AVPacket *pkt=av_packet_alloc(); AVFrame *f=av_frame_alloc();
 struct SwsContext *sws=NULL; SwrContext *swr=NULL; snd_pcm_t *pcm=NULL; int vi,ai; gint64 base=g_get_monotonic_time(); double basepts=0, audio_clock=-1; gint64 audio_at=0; int16_t *samples=NULL; int cap=0, drain_phase=0; double origin=0, floor_v=0, floor_a=0;
 if (avformat_open_input(&fmt,app.path,NULL,NULL)<0 || avformat_find_stream_info(fmt,NULL)<0) { fail("動画ファイルを読み込めません"); goto end; }
 origin=fmt->start_time==AV_NOPTS_VALUE ? 0 : (double)fmt->start_time/AV_TIME_BASE;
 vi=av_find_best_stream(fmt,AVMEDIA_TYPE_VIDEO,-1,-1,NULL,0); ai=av_find_best_stream(fmt,AVMEDIA_TYPE_AUDIO,-1,-1,NULL,0);
 if (vi>=0) v=decoder(fmt->streams[vi]);
 if (ai>=0) a=decoder(fmt->streams[ai]);
 if (!v && !a) { fail("対応する映像や音声がありません"); goto end; }
 if (a) {
   int err=snd_pcm_open(&pcm,"default",SND_PCM_STREAM_PLAYBACK,0);
   if (err>=0) err=snd_pcm_set_params(pcm,SND_PCM_FORMAT_S16_LE,SND_PCM_ACCESS_RW_INTERLEAVED,2,48000,1,200000);
   if (err<0) { if (pcm) snd_pcm_close(pcm); pcm=NULL; g_mutex_lock(&app.lock); app.error=g_strdup("音声を出力できません。映像のみ再生します"); app.warning_until=g_get_monotonic_time()+3*G_USEC_PER_SEC; g_mutex_unlock(&app.lock); }
 }
 g_mutex_lock(&app.lock); app.duration=fmt->duration>0 ? (double)fmt->duration/AV_TIME_BASE : 0;
 g_free(app.details); app.details=g_strdup_printf("映像: %s  %d×%d\nビットレート: %.0f kb/s",v?avcodec_get_name(v->codec_id):"なし",v?v->width:0,v?v->height:0,fmt->bit_rate/1000.0); g_mutex_unlock(&app.lock);
 base=g_get_monotonic_time();
 while (TRUE) {
   g_mutex_lock(&app.lock);
   while (app.paused && !app.stop && app.seek<0) { awake(FALSE); if(pcm) snd_pcm_drop(pcm); g_cond_wait(&app.cond,&app.lock); if(pcm) snd_pcm_prepare(pcm); base=g_get_monotonic_time(); basepts=app.position; audio_clock=-1; }
   gboolean stop=app.stop; double seek=app.seek; app.seek=-1; gboolean paused=app.paused; g_mutex_unlock(&app.lock);
   if (stop) break;
   if (seek>=0) { av_seek_frame(fmt,-1,(int64_t)((seek+origin)*AV_TIME_BASE),AVSEEK_FLAG_BACKWARD); if(v) avcodec_flush_buffers(v); if(a) avcodec_flush_buffers(a); if(pcm) { snd_pcm_drop(pcm); snd_pcm_prepare(pcm); } base=g_get_monotonic_time(); basepts=seek; floor_v=floor_a=seek; audio_clock=-1; drain_phase=0; g_mutex_lock(&app.lock); app.position=seek; g_mutex_unlock(&app.lock); }
   if (paused) continue;
   if (!drain_phase && av_read_frame(fmt,pkt)<0) drain_phase=1;
   if (drain_phase) {
     if (drain_phase==1 && !v) drain_phase++;
     if (drain_phase==2 && !a) drain_phase++;
     if (drain_phase>=3) { if(pcm) snd_pcm_drain(pcm); g_mutex_lock(&app.lock); app.paused=TRUE; g_mutex_unlock(&app.lock); drain_phase=0; continue; }
     pkt->stream_index=drain_phase==1?vi:ai;
   }
   AVCodecContext *ctx=pkt->stream_index==vi?v:pkt->stream_index==ai?a:NULL;
   if (ctx && avcodec_send_packet(ctx,drain_phase?NULL:pkt)>=0) while(avcodec_receive_frame(ctx,f)>=0) {
     AVStream *st=fmt->streams[pkt->stream_index]; double pts=f->best_effort_timestamp==AV_NOPTS_VALUE?0:f->best_effort_timestamp*av_q2d(st->time_base)-origin;
     if ((ctx==v && pts<floor_v) || (ctx==a && pts<floor_a)) { av_frame_unref(f); continue; }
     if(ctx==a && pcm && f->sample_rate>0) {
       if(!swr) { AVChannelLayout stereo=AV_CHANNEL_LAYOUT_STEREO; if(swr_alloc_set_opts2(&swr,&stereo,AV_SAMPLE_FMT_S16,48000,&f->ch_layout,f->format,f->sample_rate,0,NULL)<0 || swr_init(swr)<0) swr_free(&swr); }
       if(swr) { int nmax=swr_get_out_samples(swr,f->nb_samples); if(nmax>cap) { cap=nmax; samples=g_renew(int16_t,samples,cap*2); } uint8_t *out[]={(uint8_t*)samples}; int n=swr_convert(swr,out,cap,(const uint8_t**)f->extended_data,f->nb_samples);
         g_mutex_lock(&app.lock); int vol=app.volume; g_mutex_unlock(&app.lock); for(int i=0;i<n*2;i++) samples[i]=CLAMP((int)samples[i]*vol/100,-32768,32767);
         for(int i=0;i<n;) { snd_pcm_sframes_t w=snd_pcm_writei(pcm,samples+i*2,n-i); if(w<0) { if(snd_pcm_recover(pcm,(int)w,1)<0) break; } else if(w==0) break; else i+=(int)w; }
         snd_pcm_sframes_t delay=0; snd_pcm_delay(pcm,&delay); audio_clock=video_audio_clock(pts,f->nb_samples,f->sample_rate,delay,48000); audio_at=g_get_monotonic_time();
         g_mutex_lock(&app.lock); app.position=MAX(0,audio_clock); g_mutex_unlock(&app.lock);
       }
     } else if(ctx==a && !pcm && !v) {
       double clock=basepts+(g_get_monotonic_time()-base)/1e6;
       if(pts>clock) g_usleep((gulong)(MIN(pts-clock,0.2)*1e6));
       g_mutex_lock(&app.lock); app.position=MAX(0,pts); g_mutex_unlock(&app.lock);
     } else if(ctx==v) {
       double clock=audio_clock>=0 ? audio_clock+(g_get_monotonic_time()-audio_at)/1e6 : basepts+(g_get_monotonic_time()-base)/1e6;
       if(video_frame_late(pts,clock)) { g_mutex_lock(&app.lock); app.dropped++; g_mutex_unlock(&app.lock); v->skip_loop_filter=AVDISCARD_NONREF; v->skip_frame=AVDISCARD_NONREF; }
       else {
         v->skip_loop_filter=AVDISCARD_DEFAULT; v->skip_frame=AVDISCARD_DEFAULT;
         if(pts>clock) g_usleep((gulong)(MIN(pts-clock,0.2)*1e6));
         AVRational sar=av_guess_sample_aspect_ratio(fmt,st,f); double aspect=(double)f->width/f->height*(sar.num>0&&sar.den>0?av_q2d(sar):1);
         g_mutex_lock(&app.lock); gboolean rotated=app.rotate; g_mutex_unlock(&app.lock);
         double dw,dh; video_fit(240,427,aspect,rotated,&dw,&dh); int w=MAX(1,(int)(rotated?dh:dw)),h=MAX(1,(int)(rotated?dw:dh));
         sws=sws_getCachedContext(sws,f->width,f->height,f->format,w,h,AV_PIX_FMT_BGR0,SWS_BILINEAR,NULL,NULL,NULL);
         if(sws) { cairo_surface_t *surface=cairo_image_surface_create(CAIRO_FORMAT_RGB24,w,h); uint8_t *dst[]={cairo_image_surface_get_data(surface)}; int stride[]={cairo_image_surface_get_stride(surface)}; sws_scale(sws,(const uint8_t *const*)f->data,f->linesize,0,f->height,dst,stride); cairo_surface_mark_dirty(surface);
           g_mutex_lock(&app.lock); if(app.frame) cairo_surface_destroy(app.frame); app.frame=surface; app.aspect=aspect; if(audio_clock<0) app.position=MAX(0,pts); g_mutex_unlock(&app.lock);
         }
       }
     }
     av_frame_unref(f);
   }
   av_packet_unref(pkt);
   if (drain_phase) drain_phase++;
 }
end:
 if(pcm) { snd_pcm_drop(pcm); snd_pcm_close(pcm); } swr_free(&swr); sws_freeContext(sws); g_free(samples); av_frame_free(&f); av_packet_free(&pkt); avcodec_free_context(&v); avcodec_free_context(&a); avformat_close_input(&fmt); return NULL;
}
static void stop_player(void) { g_mutex_lock(&app.lock); app.stop=TRUE; g_cond_signal(&app.cond); g_mutex_unlock(&app.lock); if(app.thread) { g_thread_join(app.thread); app.thread=NULL; } awake(FALSE); if(app.frame) { cairo_surface_destroy(app.frame); app.frame=NULL; } g_clear_pointer(&app.path,g_free); g_clear_pointer(&app.error,g_free); }
static void play(const char *path) { stop_player(); app.path=g_strdup(path); app.player=TRUE; app.stop=FALSE; app.paused=FALSE; app.seek=-1; app.position=app.duration=0; app.warning_until=0; app.dropped=0; app.overlay=g_get_monotonic_time()+3*G_USEC_PER_SEC; app.thread=g_thread_new("video",decode,NULL); awake(TRUE); }
static gpointer probe_library(gpointer data) {
 for (guint i=0; i<app.files->len; i++) {
   VideoFile *file=g_ptr_array_index(app.files,i); AVFormatContext *fmt=NULL; double duration=0;
   if(avformat_open_input(&fmt,file->path,NULL,NULL)>=0) { avformat_find_stream_info(fmt,NULL); if(fmt->duration>0) duration=(double)fmt->duration/AV_TIME_BASE; avformat_close_input(&fmt); }
   g_mutex_lock(&app.lock); file->duration=duration; g_mutex_unlock(&app.lock);
 }
 return NULL;
}
static gboolean quit(gpointer data) { g_main_loop_quit(app.loop); return G_SOURCE_REMOVE; }
static int focusout(void *param,void *data) { g_mutex_lock(&app.lock); if(app.player) app.paused=TRUE; g_mutex_unlock(&app.lock); awake(FALSE); return 0; }
static int keydown(void *param,void *data) {
 bKeyEvent *e=param; xkb_keysym_t k=e->sym; gboolean back=k==BANANUI_KEY_Back || k==XKB_KEY_Escape; gboolean left=k==BANANUI_KEY_SoftLeft || k==XKB_KEY_F1, right=k==BANANUI_KEY_SoftRight || k==XKB_KEY_F2;
 if(!app.player) { if(back) quit(NULL); else if(k==XKB_KEY_Up) app.selected=MAX(0,app.selected-1); else if(k==XKB_KEY_Down) app.selected=MIN((int)app.files->len-1,app.selected+1); else if(k==XKB_KEY_Return && app.files->len) play(((VideoFile*)g_ptr_array_index(app.files,app.selected))->path); }
 else if(back || left) { stop_player(); if(app.direct) quit(NULL); else app.player=FALSE; app.menu=app.info=FALSE; }
 else if(right) { app.menu=!app.menu; app.info=FALSE; }
 else if(app.menu) { if(k==XKB_KEY_Up || k==XKB_KEY_Down) app.info=!app.info; else if(k==XKB_KEY_Return) { if(!app.info) { app.rotate=!app.rotate; app.menu=FALSE; } } }
 else { g_mutex_lock(&app.lock); if(k==XKB_KEY_Return) { app.paused=!app.paused; g_cond_signal(&app.cond); awake(!app.paused); } else if((k==XKB_KEY_asterisk || k==BANANUI_KEY_Star)) app.rotate=!app.rotate; else if(k==XKB_KEY_Up) app.volume=MIN(150,app.volume+10); else if(k==XKB_KEY_Down) app.volume=MAX(0,app.volume-10); else if(k==XKB_KEY_Left || k==XKB_KEY_Right || k==XKB_KEY_1 || k==XKB_KEY_3 || k==XKB_KEY_0) { double delta=k==XKB_KEY_Left?-10:k==XKB_KEY_Right?10:k==XKB_KEY_1?-60:60; app.seek=k==XKB_KEY_0?0:CLAMP(app.position+delta,0,app.duration>0?app.duration:G_MAXDOUBLE); g_cond_signal(&app.cond); } g_mutex_unlock(&app.lock); }
 app.overlay=g_get_monotonic_time()+3*G_USEC_PER_SEC; bRequestFrame(app.wnd); return 0;
}
static int render(void *param,void *data) {
 bWindow *w=app.wnd; cairo_t *cr=w->renderer; bSetSystemSoftkeys(w,app.player?"一覧":"",app.player?"メニュー":"","","");
 if(!app.player) { double bottom=ui_background(w,"動画",""); if(!app.files->len) { cairo_set_source_rgb(cr,1,1,1); ui_text(cr,"動画がありません",12,60,w->width-24,15); } else { g_autoptr(GPtrArray) rows=g_ptr_array_new_with_free_func(g_free); for(guint i=0;i<app.files->len;i++) { VideoFile *f=g_ptr_array_index(app.files,i); g_autofree char *base=g_path_get_basename(f->path), *size=g_format_size(f->size); g_mutex_lock(&app.lock); double duration=f->duration; g_mutex_unlock(&app.lock); g_autofree char *time=duration<0?g_strdup("確認中"):video_format_time(duration); g_ptr_array_add(rows,g_strdup_printf("%s\n%s　%s",base,time,size)); } ui_list(w,rows,app.selected,48,bottom); } return 1; }
 cairo_set_source_rgb(cr,0,0,0); cairo_paint(cr); g_mutex_lock(&app.lock);
 if(app.frame) { int fw=cairo_image_surface_get_width(app.frame),fh=cairo_image_surface_get_height(app.frame); double dw,dh; video_fit(w->width,w->height,app.aspect,app.rotate,&dw,&dh); cairo_save(cr); cairo_translate(cr,w->width/2.0,w->height/2.0); if(app.rotate) cairo_rotate(cr,G_PI/2); cairo_scale(cr,(app.rotate?dh:dw)/fw,(app.rotate?dw:dh)/fh); cairo_set_source_surface(cr,app.frame,-fw/2.0,-fh/2.0); cairo_paint(cr); cairo_restore(cr); }
 if(app.error && (!app.warning_until || g_get_monotonic_time()<app.warning_until)) { cairo_set_source_rgb(cr,1,1,1); ui_text(cr,app.error,12,w->height/2,w->width-24,14); }
 if(app.paused || g_get_monotonic_time()<app.overlay || app.menu) { cairo_set_source_rgba(cr,.02,.06,.1,.85); cairo_rectangle(cr,0,0,w->width,45); cairo_rectangle(cr,0,w->height-100,w->width,100); cairo_fill(cr); cairo_set_source_rgb(cr,1,1,1); g_autofree char *name=g_path_get_basename(app.path), *pos=video_format_time(app.position), *dur=video_format_time(app.duration), *line=g_strdup_printf("%s  %s / %s  音量 %d%%",app.paused?"Ⅱ 一時停止":"▶ 再生",pos,dur,app.volume); ui_line(cr,name,10,10,w->width-20,15); ui_line(cr,line,10,w->height-90,w->width-20,12); cairo_rectangle(cr,10,w->height-65,(w->width-20)*(app.duration>0?CLAMP(app.position/app.duration,0,1):0),5); cairo_fill(cr); if(app.menu) { g_autofree char *s=g_strdup_printf("%s\n%s\n破棄: %d",app.info?"情報":"回転：決定",app.details?app.details:"",app.dropped); ui_text(cr,s,10,50,w->width-20,13); } }
 g_mutex_unlock(&app.lock);
 cairo_set_source_rgba(cr,.02,.06,.1,.85); cairo_rectangle(cr,0,w->height-24,w->width,24); cairo_fill(cr); cairo_set_source_rgb(cr,1,1,1); ui_line(cr,"一覧",10,w->height-21,w->width/2-20,12); ui_line(cr,"メニュー",w->width/2,w->height-21,w->width/2-10,12);
 return 1;
}
static gboolean tick(gpointer data) { if(app.wnd->closing) quit(NULL); if(!app.player) bRequestFrame(app.wnd); if(app.player) { g_mutex_lock(&app.lock); gboolean paused=app.paused; g_mutex_unlock(&app.lock); if(paused) awake(FALSE); bRequestFrame(app.wnd); } return G_SOURCE_CONTINUE; }
int main(int argc,char **argv) {
 av_log_set_level(AV_LOG_FATAL); g_mutex_init(&app.lock); g_cond_init(&app.cond); app.volume=100; app.awake=g_build_filename(g_get_user_runtime_dir(),"keep-awake","bananui-video",NULL);
 g_autofree char *videos=g_build_filename(g_get_home_dir(),"Videos",NULL), *storage=g_build_filename(g_get_user_data_dir(),"bananui-utils","files",NULL); const char *roots[]={videos,storage,"/root/Pictures",NULL}; app.files=video_scan(roots); app.direct=argc>1; app.loop=g_main_loop_new(NULL,FALSE); app.wnd=bCreateFullscreenWindow("動画","org.bananui.Video"); if(!app.wnd) return 1;
 bRegisterEventHandler(&app.wnd->keydown,keydown,NULL); bRegisterEventHandler(&app.wnd->redraw,render,NULL); bRegisterEventHandler(&app.wnd->focusout,focusout,NULL); g_unix_signal_add(SIGTERM,quit,NULL); g_unix_signal_add(SIGINT,quit,NULL); if(app.direct) play(argv[1]); else app.probe=g_thread_new("video-probe",probe_library,NULL); guint timer=g_timeout_add(50,tick,NULL); g_main_loop_run(app.loop); g_source_remove(timer); stop_player(); if(app.probe) g_thread_join(app.probe); bDestroyWindow(app.wnd); g_ptr_array_unref(app.files); g_main_loop_unref(app.loop); g_free(app.awake); g_free(app.details); g_cond_clear(&app.cond); g_mutex_clear(&app.lock); return 0;
}
