#include <glib.h>
#include "../src/manner.h"

static void mapping(void)
{
    const char *values[] = {"full", "quiet", "silent"};
    const char *labels[] = {"通常", "マナー", "サイレント"};
    for (int i = 0; i < MANNER_COUNT; i++) {
        g_assert_cmpstr(manner_value(i), ==, values[i]);
        g_assert_cmpstr(manner_label(i), ==, labels[i]);
        g_assert_nonnull(manner_description(i));
        g_assert_cmpint(manner_index(values[i]), ==, i);
    }
    g_assert_cmpint(manner_index(NULL), ==, -1);
    g_assert_cmpint(manner_index("unknown"), ==, -1);
    g_assert_null(manner_value(-1));
    g_assert_null(manner_label(MANNER_COUNT));
    g_assert_null(manner_description(MANNER_COUNT));
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/manner/mapping", mapping);
    return g_test_run();
}
