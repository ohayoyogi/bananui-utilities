#pragma once
#include <gio/gio.h>

typedef struct {
    guint timer;
    GSubprocess *child;
    char *executable;
    int row;
} AudioPreview;

const char *preview_sound(int row, int level, gboolean muted);
const char *preview_channel(int row);
void preview_init(AudioPreview *preview);
void preview_cancel(AudioPreview *preview);
void preview_schedule(AudioPreview *preview, int row, int level, gboolean muted);
int preview_child(const char *sound);
