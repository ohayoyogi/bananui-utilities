/* SPDX-License-Identifier: MIT */
#pragma once
#include <gio/gio.h>

typedef struct {
  char *id;
  char *name;
  char *vendor;
  char *version;
  GPtrArray *midlets;
} BuJ2meSuite;

typedef struct {
  guint ordinal;
  char *name;
  char *klass;
} BuJ2meMidlet;

typedef struct {
  char *executable, *lib_dir, *data_dir, *cache_dir, *keymap, *font, *scale;
  /* Optional: runs MIDlets instead of executable (one VM at a time, see docs/J2ME.md). */
  char *launcher;
  /* Optional: the screen size MIDlets see ("WxH"), passed with --screen. */
  char *screen;
  /* Per-suite overrides of screen and scale: [app:MIDlet-Name] groups of runtime.ini. */
  GKeyFile *apps;
} BuJ2meConfig;

GPtrArray *bu_j2me_parse_list(const char *output, GError **error);
/* Runtime adapter boundary: UI code must not interpret native protocol records. */
gboolean bu_j2me_check_completion(const char *output, const char *operation,
                                 const char *suite_id, GError **error);
/* A suite file the installer takes: a JAR, or a KDDI KJX (JAD and JAR in one file). */
gboolean bu_j2me_installable(const char *path);
void bu_j2me_suite_free(gpointer suite);
void bu_j2me_config_clear(BuJ2meConfig *config);
gboolean bu_j2me_config_load(BuJ2meConfig *config, GError **error);
/* The config to run suite_name with: config with its [app:NAME] screen/scale applied.
 * Clear the result with bu_j2me_config_clear(). */
void bu_j2me_config_for_suite(const BuJ2meConfig *config, const char *suite_name, BuJ2meConfig *out);
GPtrArray *bu_j2me_build_argv(const BuJ2meConfig *config, const char *operation,
                              const char *suite_id, guint ordinal,
                              const char *jar_path, GError **error);
