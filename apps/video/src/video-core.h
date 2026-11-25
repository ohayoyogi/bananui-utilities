/* SPDX-License-Identifier: MIT */
#pragma once
#include <glib.h>

typedef struct {
    char *path;
    guint64 size;
    gint64 modified;
    double duration;
} VideoFile;

gboolean video_name_matches(const char *name);
GPtrArray *video_scan(const char *const *roots);
char *video_format_time(double seconds);
void video_fit(double width, double height, double aspect, gboolean rotate, double *out_width,
               double *out_height);
double video_audio_clock(double pts, int samples, int sample_rate, long delay, int output_rate);
gboolean video_frame_late(double pts, double clock);
