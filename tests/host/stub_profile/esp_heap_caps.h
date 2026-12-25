#pragma once
#include "../stub/esp_heap_caps.h"
#include <stdint.h>
size_t heap_caps_get_largest_free_block(uint32_t caps);
