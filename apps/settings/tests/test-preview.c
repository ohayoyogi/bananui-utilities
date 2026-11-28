#include "../src/preview.h"

static void selection(void)
{
    g_assert_cmpstr(preview_sound(0, 1, FALSE), ==, "bell");
    g_assert_cmpstr(preview_sound(1, 10, FALSE), ==, "bell");
    g_assert_cmpstr(preview_sound(2, 5, FALSE), ==, "message-new-instant");
    g_assert_null(preview_sound(2, 0, FALSE));
    g_assert_null(preview_sound(0, 5, TRUE));
    g_assert_null(preview_sound(3, 1, FALSE));
    g_assert_cmpstr(preview_channel(0), ==, "media");
    g_assert_cmpstr(preview_channel(1), ==, "media");
    g_assert_cmpstr(preview_channel(2), ==, "ring");
}

static void debounce(void)
{
    AudioPreview preview = {0};
    preview_init(&preview);
    preview_schedule(&preview, 0, 1, FALSE);
#ifdef HAVE_GSOUND
    g_assert_cmpuint(preview.timer, !=, 0);
    guint first = preview.timer;
    preview_schedule(&preview, 2, 2, FALSE);
    g_assert_cmpuint(preview.timer, !=, first);
    g_assert_cmpint(preview.row, ==, 2);
    preview_schedule(&preview, 2, 0, FALSE);
    g_assert_cmpuint(preview.timer, ==, 0);
    preview_schedule(&preview, 1, 2, TRUE);
    g_assert_cmpuint(preview.timer, ==, 0);
#endif
    preview_cancel(&preview);
    g_free(preview.executable);
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/preview/selection", selection);
    g_test_add_func("/preview/debounce", debounce);
    return g_test_run();
}
