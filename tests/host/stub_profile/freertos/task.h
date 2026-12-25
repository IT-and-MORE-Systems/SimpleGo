#pragma once
#define vTaskDelay(x) ((void)(x))
#define vTaskDelete(x) ((void)(x))
#define xTaskCreatePinnedToCore(f, n, s, a, p, h, c) ((void)(f), 0)
