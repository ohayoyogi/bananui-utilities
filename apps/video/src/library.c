/* SPDX-License-Identifier: MIT */
#include "app.h"
#include <libavformat/avformat.h>
gpointer probe_library(gpointer data)
{
    for (guint i = 0; i < app.files->len; i++) {
        VideoFile *file = g_ptr_array_index(app.files, i);
        AVFormatContext *fmt = NULL;
        double duration = 0;
        if (avformat_open_input(&fmt, file->path, NULL, NULL) >= 0) {
            avformat_find_stream_info(fmt, NULL);
            if (fmt->duration > 0)
                duration = (double)fmt->duration / AV_TIME_BASE;
            avformat_close_input(&fmt);
        }
        g_mutex_lock(&app.lock);
        file->duration = duration;
        g_mutex_unlock(&app.lock);
        request_redraw();
    }
    return NULL;
}
