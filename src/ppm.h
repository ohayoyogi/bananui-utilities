#pragma once
#include <glib.h>
#include <cairo.h>
cairo_surface_t *ppm_read(const char *path, GError **error);
