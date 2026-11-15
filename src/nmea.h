/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib.h>
#define SAT_MAX 128
typedef struct {
    char system[12];
    guint prn;
    double elevation, azimuth, snr;
    gboolean used;
    gint64 seen;
} Satellite;
typedef struct {
    Satellite sats[SAT_MAX], pending[SAT_MAX];
    guint count, pending_count, next, total, reported;
    gint64 seen;
} Sky;
typedef struct {
    guint fix, used;
    double latitude, longitude, altitude, speed, course, hdop;
    char utc[32], date[11];
    gint64 last_fix, last_position;
    Sky sky[6];
    guint used_prn[6][12];
    guint dimensions[6];
    gint64 gsa_seen[6];
} Nmea;
void nmea_init(Nmea *n);
gboolean nmea_parse(Nmea *n, const char *sentence, gint64 now);
void nmea_expire(Nmea *n, gint64 now);
guint nmea_satellites(const Nmea *n, Satellite *out, guint capacity);
