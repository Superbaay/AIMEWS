/* mock_idf.h — ver mock_idf.c. */
#pragma once
#include <setjmp.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/task.h"

extern int64_t mock_t_us;
extern int64_t mock_t_limite_us;   /* >= 0: al llegar, longjmp(mock_salida, 1) */
extern jmp_buf mock_salida;
extern uint32_t mock_delays;
extern uint32_t mock_bus_resets;

typedef struct {
    uint8_t regs[256];
    uint8_t who;
    int falla_reg, falla_val, falla_veces;   /* escribir falla_val (-1 = cualquiera) en falla_reg falla N veces (-1 = siempre) */
    int pegado_reg;                          /* registro que hace ACK pero no cambia */
    uint16_t fifo_bytes;
    uint32_t escrituras;
} mock_mpu_t;

typedef struct {
    uint16_t prom[8];
    uint32_t d1, d2;
    int ultimo;            /* 1 = D1, 2 = D2 */
    int falla_todo;        /* NACK en todo */
    int adc_cero;          /* la lectura del ADC da 0 (conversión no terminada) */
    int64_t falla_desde_us; /* > 0: desde ese instante, NACK en todo (cable suelto en vuelo) */
    uint32_t tx_al_fallar;  /* transacciones hechas cuando empezó la falla */
    int64_t cambio_desde_us; /* > 0: desde ese instante D1 = d1_cambio (el dron subió) */
    uint32_t d1_cambio;
    uint32_t transacciones;
    uint32_t lecturas_d1;   /* el ADC real tiene ruido: D1 + (lecturas % 5) */
    int d1_trabado;         /* R3F-03: D1 siempre igual (chip o bus trabado) */
    int64_t trabado_desde_us; /* > 0: desde ese instante, d1_trabado */
} mock_ms_t;

extern mock_mpu_t mock_mpu;
extern mock_ms_t mock_ms;
void mock_reiniciar(void);
