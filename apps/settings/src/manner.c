#include "manner.h"

static const char *const values[] = {"full", "quiet", "silent"};
static const char *const labels[] = {"通常", "マナー", "サイレント"};
static const char *const descriptions[] = {"音・バイブ・LED", "バイブと LED", "LED のみ"};

const char *manner_value(int index) { return index >= 0 && index < MANNER_COUNT ? values[index] : NULL; }
const char *manner_label(int index) { return index >= 0 && index < MANNER_COUNT ? labels[index] : NULL; }
const char *manner_description(int index) { return index >= 0 && index < MANNER_COUNT ? descriptions[index] : NULL; }
int manner_index(const char *value)
{
    for (int i = 0; i < MANNER_COUNT; i++)
        if (g_strcmp0(value, values[i]) == 0) return i;
    return -1;
}
