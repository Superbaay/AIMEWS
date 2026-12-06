#pragma once
#include <stdint.h>
int64_t esp_timer_get_time(void);   /* simulado: lo mueve vTaskDelay / esp_rom_delay_us / el mock de I2C */
