/* SPDX-License-Identifier: MIT */
#include <glib.h>
#include <bananui/bananui.h>
#include "notes-keys.h"

static void flow(void)
{
  g_assert_cmpint(notes_key_action(LIST, XKB_KEY_Return, FALSE, FALSE), ==, OPEN);
  g_assert_cmpint(notes_key_action(LIST, XKB_KEY_F1, FALSE, FALSE), ==, NEW);
  g_assert_cmpint(notes_key_action(VIEW, XKB_KEY_Return, FALSE, FALSE), ==, EDIT_NOTE);
  g_assert_cmpint(notes_key_action(VIEW, XKB_KEY_F1, FALSE, FALSE), ==, SHOW_DELETE);
  g_assert_cmpint(notes_key_action(VIEW, XKB_KEY_BackSpace, FALSE, FALSE), ==, BACK);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_Return, FALSE, FALSE), ==, SAVE);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_Return, FALSE, TRUE), ==, NO_ACTION);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_BackSpace, FALSE, FALSE), ==, NO_ACTION);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_BackSpace, TRUE, TRUE), ==, NO_ACTION);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_BackSpace, TRUE, FALSE), ==, BACK);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_Escape, FALSE, FALSE), ==, BACK);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_F1, FALSE, FALSE), ==, NO_ACTION);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_Down, FALSE, FALSE), ==, NO_ACTION);
  g_assert_cmpint(notes_key_action(EDIT, XKB_KEY_F2, FALSE, FALSE), ==, SAVE);
  g_assert_cmpint(notes_key_action(EDIT, BANANUI_KEY_EndCall, FALSE, FALSE), ==, QUIT);
}
int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/notes/key-flow", flow);
  return g_test_run();
}
