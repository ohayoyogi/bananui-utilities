#pragma once
#include <glib.h>

#define MANNER_COUNT 3
const char *manner_value(int index);
const char *manner_label(int index);
const char *manner_description(int index);
int manner_index(const char *value);
