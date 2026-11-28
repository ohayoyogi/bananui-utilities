#pragma once
#include <glib.h>
int audio_level(const char *path, int index);
gboolean audio_save(const char *path, int index, int value, GError **error);
gboolean audio_send(const char *path, int index, int value);
