#pragma once
#include <glib.h>

/* A receivable channel: the UHF channel number, its 1seg service name and the signal
 * level seen by the last scan. */
typedef struct {
    int number;
    int rssi;
    char *name;
} Channel;

void channel_free(Channel *channel);
/* Parses one line of `kyf31-isdbt -S -n` output: "CH KHZ lock|none RSSI [NAME]".
 * Returns a channel for a locked one, NULL otherwise. */
Channel *channel_parse_scan_line(const char *line);
/* The saved list: one "CH<TAB>RSSI<TAB>NAME" line per channel. */
GPtrArray *channels_load(const char *path);
gboolean channels_save(const char *path, GPtrArray *channels, GError **error);
int channels_find(GPtrArray *channels, int number);
