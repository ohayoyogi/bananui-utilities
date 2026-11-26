/* SPDX-License-Identifier: MIT */
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int write_packets(AVFormatContext *out, AVCodecContext *c, AVStream *st, AVFrame *f)
{
    AVPacket *p = av_packet_alloc();
    int r = avcodec_send_frame(c, f);
    while (r >= 0 && (r = avcodec_receive_packet(c, p)) >= 0) {
        av_packet_rescale_ts(p, c->time_base, st->time_base);
        p->stream_index = st->index;
        r = av_interleaved_write_frame(out, p);
        av_packet_unref(p);
        if (r < 0)
            break;
    }
    av_packet_free(&p);
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}
int main(int argc, char **argv)
{
    if (argc != 2 && argc != 3) {
        fprintf(stderr, "usage: generate-video OUTPUT.avi [SECONDS]\n");
        return 1;
    }
    int frames = argc == 3 ? 30 * atoi(argv[2]) : 150;
    if (frames <= 0) {
        fprintf(stderr, "generate-video: SECONDS must be positive\n");
        return 1;
    }
    AVFormatContext *out = NULL;
    AVCodecContext *v = NULL, *a = NULL;
    AVFrame *vf = NULL, *af = NULL;
    int result = 1;
    if (avformat_alloc_output_context2(&out, NULL, "avi", argv[1]) < 0)
        goto end;
    const AVCodec *vc = avcodec_find_encoder(AV_CODEC_ID_MPEG4),
                  *ac = avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE);
    if (!vc || !ac)
        goto end;
    AVStream *vs = avformat_new_stream(out, NULL), *as = avformat_new_stream(out, NULL);
    if (!vs || !as)
        goto end;
    v = avcodec_alloc_context3(vc);
    a = avcodec_alloc_context3(ac);
    if (!v || !a)
        goto end;
    v->width = 480;
    v->height = 360;
    v->pix_fmt = AV_PIX_FMT_YUV420P;
    v->time_base = (AVRational){1, 30};
    v->framerate = (AVRational){30, 1};
    v->bit_rate = 500000;
    v->gop_size = 30;
    a->sample_rate = 48000;
    a->sample_fmt = AV_SAMPLE_FMT_S16;
    a->time_base = (AVRational){1, 48000};
    av_channel_layout_default(&a->ch_layout, 2);
    if (out->oformat->flags & AVFMT_GLOBALHEADER) {
        v->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        a->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    if (avcodec_open2(v, vc, NULL) < 0 || avcodec_open2(a, ac, NULL) < 0)
        goto end;
    vs->time_base = v->time_base;
    as->time_base = a->time_base;
    avcodec_parameters_from_context(vs->codecpar, v);
    avcodec_parameters_from_context(as->codecpar, a);
    if (avio_open(&out->pb, argv[1], AVIO_FLAG_WRITE) < 0 || avformat_write_header(out, NULL) < 0)
        goto end;
    vf = av_frame_alloc();
    af = av_frame_alloc();
    if (!vf || !af)
        goto end;
    vf->format = v->pix_fmt;
    vf->width = v->width;
    vf->height = v->height;
    if (av_frame_get_buffer(vf, 32) < 0)
        goto end;
    af->format = a->sample_fmt;
    af->sample_rate = a->sample_rate;
    av_channel_layout_copy(&af->ch_layout, &a->ch_layout);
    af->nb_samples = 1600;
    if (av_frame_get_buffer(af, 0) < 0)
        goto end;
    for (int i = 0; i < frames; i++) {
        if (av_frame_make_writable(vf) < 0 || av_frame_make_writable(af) < 0)
            goto end;
        for (int y = 0; y < 360; y++)
            for (int x = 0; x < 480; x++)
                vf->data[0][y * vf->linesize[0] + x] = 16 + ((x + i * 3) / 32 + y / 32) % 2 * 180;
        for (int y = 0; y < 180; y++)
            for (int x = 0; x < 240; x++) {
                vf->data[1][y * vf->linesize[1] + x] = 80 + i % 80;
                vf->data[2][y * vf->linesize[2] + x] = 180;
            }
        vf->pts = i;
        if (write_packets(out, v, vs, vf) < 0)
            goto end;
        int16_t *s = (int16_t *)af->data[0];
        for (int j = 0; j < 1600; j++)
            s[j * 2] = s[j * 2 + 1] =
                (int16_t)(5000 * sin(2 * M_PI * 440 * (i * 1600 + j) / 48000.0));
        af->pts = i * 1600;
        if (write_packets(out, a, as, af) < 0)
            goto end;
    }
    if (write_packets(out, v, vs, NULL) < 0 || write_packets(out, a, as, NULL) < 0 ||
        av_write_trailer(out) < 0)
        goto end;
    result = 0;
end:
    av_frame_free(&vf);
    av_frame_free(&af);
    avcodec_free_context(&v);
    avcodec_free_context(&a);
    if (out) {
        if (out->pb)
            avio_closep(&out->pb);
        avformat_free_context(out);
    }
    return result;
}
