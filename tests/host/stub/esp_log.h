#pragma once
#include <stdio.h>
#define ESP_LOGE(t, ...) (printf("E %s: ", t), printf(__VA_ARGS__), printf("\n"))
#define ESP_LOGW(t, ...) (printf("W %s: ", t), printf(__VA_ARGS__), printf("\n"))
#define ESP_LOGI(t, ...) ((void)0)
#define ESP_LOGD(t, ...) ((void)0)
#define ESP_LOGV(t, ...) ((void)0)
#define ESP_LOG_INFO 3
#define ESP_LOG_BUFFER_HEX_LEVEL(t, b, n, l) ((void)0)
#define ESP_LOG_BUFFER_HEX(t, b, n) ((void)0)
