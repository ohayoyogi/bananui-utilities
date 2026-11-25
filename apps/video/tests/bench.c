/* SPDX-License-Identifier: MIT */
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <glib.h>
#include <stdio.h>
int main(int argc, char **argv)
{
    if (argc != 2)
        return 1;
    AVFormatContext *f = NULL;
    AVCodecContext *c = NULL;
    AVPacket *p = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    int result = 1, count = 0;
    if (avformat_open_input(&f, argv[1], NULL, NULL) < 0 || avformat_find_stream_info(f, NULL) < 0)
        goto end;
    int stream = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (stream < 0)
        goto end;
    const AVCodec *codec = avcodec_find_decoder(f->streams[stream]->codecpar->codec_id);
    if (!codec)
        goto end;
    c = avcodec_alloc_context3(codec);
    if (!c || avcodec_parameters_to_context(c, f->streams[stream]->codecpar) < 0)
        goto end;
    c->thread_count = g_get_num_processors();
    if (avcodec_open2(c, codec, NULL) < 0)
        goto end;
    gint64 elapsed = 0;
    while (av_read_frame(f, p) >= 0) {
        if (p->stream_index == stream) {
            gint64 start = g_get_monotonic_time();
            if (avcodec_send_packet(c, p) >= 0) {
                while (avcodec_receive_frame(c, frame) >= 0) {
                    count++;
                    av_frame_unref(frame);
                }
            }
            elapsed += g_get_monotonic_time() - start;
        }
        av_packet_unref(p);
    }
    gint64 start = g_get_monotonic_time();
    avcodec_send_packet(c, NULL);
    while (avcodec_receive_frame(c, frame) >= 0) {
        count++;
        av_frame_unref(frame);
    }
    elapsed += g_get_monotonic_time() - start;
    double seconds = elapsed / 1e6;
    printf("%d frames in %.3f s: %.1f fps\n", count, seconds, seconds > 0 ? count / seconds : 0);
    result = count ? 0 : 1;
end:
    av_frame_free(&frame);
    av_packet_free(&p);
    avcodec_free_context(&c);
    avformat_close_input(&f);
    return result;
}
