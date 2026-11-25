#pragma once
#include <cairo.h>
#include <glib.h>

/* Plays one 1seg channel: runs `kyf31-isdbt -c CH` and decodes its transport stream
 * (H.264 video, AAC audio) on a thread. Audio goes to ALSA; video frames wait in a
 * queue until the audio clock (or, without audio, the wall clock) reaches them. */
typedef struct Player Player;

typedef enum {
    PLAYER_IDLE,
    PLAYER_TUNING,     /* the receiver is starting or looking for the signal */
    PLAYER_PLAYING,    /* frames are coming */
    PLAYER_NO_SIGNAL,  /* the receiver found no lock */
    PLAYER_FAILED,     /* the receiver or the decoder stopped */
} PlayerState;

/* changed is called on the main context whenever the state or the frame may have changed. */
Player *player_new(void (*changed)(gpointer data), gpointer data);
void player_free(Player *player);
gboolean player_start(Player *player, int channel, GError **error);
void player_stop(Player *player);
PlayerState player_state(Player *player);
/* The receiver's last status (signal level, errors), or NULL; free it with g_free. */
char *player_dup_detail(Player *player);
/* The frame due now (a new reference), or NULL when it has not changed; *aspect is set
 * to the display aspect ratio. Call from the main context. */
cairo_surface_t *player_take_frame(Player *player, double *aspect);
