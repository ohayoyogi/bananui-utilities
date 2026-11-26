/* SPDX-License-Identifier: MIT */
#pragma once
#include "video-core.h"
#include "ui.h"
#include <glib.h>
#include <cairo.h>
struct VideoApp {
    bWindow *wnd;
    GMainLoop *loop;
    GPtrArray *files;
    int selected;
    gboolean player, direct, rotate, menu, info;
    char *path, *error, *awake;
    GThread *thread, *probe;
    GMutex lock;
    GCond cond;
    gboolean stop, paused;
    /* Paused because playback reached the end (not by the user). */
    gboolean ended;
    double seek, position, duration, aspect;
    int volume, dropped;
    cairo_surface_t *frame;
    gint64 overlay, warning_until;
    char *details;
    int pixel_width, pixel_height;
    gint redraw_pending;
    guint overlay_timer;
};
extern struct VideoApp app;
void awake(gboolean on);
void stop_player(void);
void play(const char *path);
gpointer probe_library(gpointer data);
void request_redraw(void);
void schedule_overlay(void);
