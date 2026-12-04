/* SPDX-License-Identifier: MIT */
#pragma once
#include <xkbcommon/xkbcommon-keysyms.h>
#include <bananui/systemsoftkeys.h>
typedef enum { LIST, VIEW, EDIT, LEAVE, DELETE_NOTE, CONFLICT } Screen;
typedef enum { NO_ACTION, NEW, OPEN, EDIT_NOTE, SAVE, BACK, SHOW_DELETE, CONFIRM, CANCEL, QUIT } Action;
static inline Action notes_key_action(Screen screen, xkb_keysym_t key, gboolean empty, gboolean preedit)
{
  if (key == BANANUI_KEY_EndCall) return QUIT;
  gboolean left = key == BANANUI_KEY_SoftLeft || key == XKB_KEY_F1;
  gboolean right = key == BANANUI_KEY_SoftRight || key == XKB_KEY_F2;
  if (screen == LIST) {
    if (left) return NEW;
    if (right || key == XKB_KEY_Delete) return SHOW_DELETE;
    if (key == XKB_KEY_Return) return OPEN;
    if (key == XKB_KEY_BackSpace || key == XKB_KEY_Escape) return QUIT;
  } else if (screen == VIEW) {
    if (left || key == XKB_KEY_Delete) return SHOW_DELETE;
    if (right || key == XKB_KEY_Return) return EDIT_NOTE;
    if (key == XKB_KEY_BackSpace || key == XKB_KEY_Escape) return BACK;
  } else if (screen == EDIT) {
    if (right || (key == XKB_KEY_Return && !preedit)) return SAVE;
    if (key == XKB_KEY_Escape || (key == XKB_KEY_BackSpace && empty && !preedit)) return BACK;
  } else {
    if (key == XKB_KEY_Return || left) return CONFIRM;
    if (right || key == XKB_KEY_BackSpace || key == XKB_KEY_Escape) return CANCEL;
  }
  return NO_ACTION;
}
