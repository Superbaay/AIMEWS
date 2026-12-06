#pragma once
#include <stdio.h>
#include "sdkconfig.h"
#include "esp_err.h"
/* Los logs no se imprimen (las pruebas miran resultados), pero los argumentos se "usan" y el
 * formato se comprueba (if (0) printf). */
#define ESP_LOG_NADA(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)
#define ESP_LOGE(tag, ...) ESP_LOG_NADA(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) ESP_LOG_NADA(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) ESP_LOG_NADA(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) ESP_LOG_NADA(tag, __VA_ARGS__)
