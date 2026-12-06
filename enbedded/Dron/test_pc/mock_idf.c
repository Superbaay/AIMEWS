/*
 * mock_idf.c — simulación mínima de ESP-IDF para las pruebas en la PC (test_pc):
 * reloj simulado, tareas (vTaskDelay avanza el reloj) y un bus I2C con dos dispositivos
 * simulados: MPU6050/6500 (0x68, banco de registros con inyección de fallos) y MS5611/5607
 * (0x77, PROM + ADC). Así se prueban mpu6x00.c, ms5611.c y tarea_barometro.c REALES.
 */
#include "mock_idf.h"

#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- reloj y tareas */
int64_t mock_t_us;
int64_t mock_t_limite_us = -1;
jmp_buf mock_salida;
uint32_t mock_delays;

int64_t esp_timer_get_time(void) { return mock_t_us; }

static void avanzar(int64_t us)
{
    mock_t_us += us;
    if (mock_t_limite_us >= 0 && mock_t_us >= mock_t_limite_us) {
        mock_t_limite_us = -1;
        longjmp(mock_salida, 1);   /* fin de una tarea con bucle infinito */
    }
}

void esp_rom_delay_us(uint32_t us) { avanzar(us); }
void vTaskDelay(TickType_t t)
{
    mock_delays++;
    avanzar((int64_t)(t ? t : 1) * 1000);
}
void vTaskDelayUntil(TickType_t *prev, TickType_t inc) { *prev += inc; vTaskDelay(inc); }
TickType_t xTaskGetTickCount(void) { return (TickType_t)(mock_t_us / 1000); }
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *n, uint32_t s, void *a, UBaseType_t p,
                                   TaskHandle_t *h, BaseType_t c)
{
    (void)fn; (void)n; (void)s; (void)a; (void)p; (void)c;
    if (h) *h = NULL;
    return pdPASS;
}
void vTaskDelete(TaskHandle_t t) { (void)t; longjmp(mock_salida, 2); }
uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t t) { (void)c; avanzar((int64_t)t * 1000); return 0; }
void vTaskNotifyGiveFromISR(TaskHandle_t t, BaseType_t *w) { (void)t; (void)w; }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return NULL; }
UBaseType_t uxTaskPriorityGet(TaskHandle_t t) { (void)t; return 23; }
BaseType_t xPortGetCoreID(void) { return 1; }

/* ---------------------------------------------------------------- GPIO */
esp_err_t gpio_config(const gpio_config_t *c) { (void)c; return ESP_OK; }
esp_err_t gpio_install_isr_service(int f) { (void)f; return ESP_OK; }
esp_err_t gpio_isr_handler_add(int p, void (*fn)(void *), void *a) { (void)p; (void)fn; (void)a; return ESP_OK; }
esp_err_t gpio_reset_pin(int p) { (void)p; return ESP_OK; }
esp_err_t gpio_set_direction(int p, gpio_mode_t m) { (void)p; (void)m; return ESP_OK; }
int gpio_get_level(int p) { (void)p; return 0; }

/* ---------------------------------------------------------------- I2C */
struct i2c_mock_bus { int x; };
struct i2c_mock_dev { uint16_t addr; };
static struct i2c_mock_bus bus_unico;

mock_mpu_t mock_mpu;
mock_ms_t mock_ms;
uint32_t mock_bus_resets;

void mock_reiniciar(void)
{
    memset(&mock_mpu, 0, sizeof(mock_mpu));
    memset(&mock_ms, 0, sizeof(mock_ms));
    mock_mpu.who = 0x68;
    mock_mpu.falla_reg = -1;
    mock_mpu.pegado_reg = -1;
    mock_bus_resets = 0;
    mock_delays = 0;
    mock_t_limite_us = -1;
}

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *c, i2c_master_bus_handle_t *b) { (void)c; *b = &bus_unico; return ESP_OK; }
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t b) { (void)b; return ESP_OK; }
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t b, const i2c_device_config_t *c, i2c_master_dev_handle_t *d)
{
    (void)b;
    struct i2c_mock_dev *n = calloc(1, sizeof(*n));
    n->addr = c->device_address;
    *d = n;
    return ESP_OK;
}
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d) { free(d); return ESP_OK; }
esp_err_t i2c_master_bus_reset(i2c_master_bus_handle_t b) { (void)b; mock_bus_resets++; return ESP_OK; }
esp_err_t i2c_master_probe(i2c_master_bus_handle_t b, uint16_t addr, int t)
{
    (void)b; (void)t;
    if (addr == 0x77) return mock_ms.falla_todo ? ESP_FAIL : ESP_OK;
    return addr == 0x68 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* ---- MPU ---- */
static esp_err_t mpu_escribir(uint8_t reg, uint8_t val)
{
    mock_mpu.escrituras++;
    if (mock_mpu.falla_reg == reg && (mock_mpu.falla_val < 0 || mock_mpu.falla_val == val) && mock_mpu.falla_veces != 0) {
        if (mock_mpu.falla_veces > 0) mock_mpu.falla_veces--;
        return ESP_ERR_TIMEOUT;   /* candado del bus ocupado */
    }
    if (mock_mpu.pegado_reg == reg) return ESP_OK;   /* ACK pero el registro no cambia */
    mock_mpu.regs[reg] = val;
    return ESP_OK;
}

static esp_err_t mpu_leer(uint8_t reg, uint8_t *r, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t a = (uint8_t)(reg + i);
        uint8_t v = mock_mpu.regs[a];
        if (reg == 0x75) v = mock_mpu.who;
        if (reg == 0x72) {   /* FIFO_COUNT_H/L: 0 si el FIFO está apagado */
            uint16_t c = (mock_mpu.regs[0x6A] & 0x40) ? mock_mpu.fifo_bytes : 0;
            v = (uint8_t)(i == 0 ? c >> 8 : c & 0xFF);
        }
        if (reg == 0x74) v = 0;
        r[i] = v;
    }
    return ESP_OK;
}

/* ---- MS5611 ---- */
static esp_err_t ms_tx(const uint8_t *w, size_t n, uint8_t *r, size_t nr)
{
    mock_ms.transacciones++;
    avanzar(50);
    if (mock_ms.falla_desde_us > 0 && mock_t_us >= mock_ms.falla_desde_us && !mock_ms.falla_todo) {
        mock_ms.falla_todo = 1;                      /* cable suelto desde aquí */
        mock_ms.tx_al_fallar = mock_ms.transacciones;
    }
    if (mock_ms.cambio_desde_us > 0 && mock_t_us >= mock_ms.cambio_desde_us) mock_ms.d1 = mock_ms.d1_cambio;
    if (mock_ms.trabado_desde_us > 0 && mock_t_us >= mock_ms.trabado_desde_us) mock_ms.d1_trabado = 1;
    if (mock_ms.falla_todo) return ESP_FAIL;   /* NACK */
    uint8_t c = w[0];
    if (n == 1 && nr == 0) {
        if (c == 0x1E) return ESP_OK;
        if (c >= 0x40 && c <= 0x48) { mock_ms.ultimo = 1; return ESP_OK; }
        if (c >= 0x50 && c <= 0x58) { mock_ms.ultimo = 2; return ESP_OK; }
        return ESP_FAIL;
    }
    if (c >= 0xA0 && c <= 0xAE && nr == 2) {
        uint16_t p = mock_ms.prom[(c - 0xA0) / 2];
        r[0] = (uint8_t)(p >> 8);
        r[1] = (uint8_t)p;
        return ESP_OK;
    }
    if (c == 0x00 && nr == 3) {
        uint32_t v = mock_ms.ultimo == 1 ? mock_ms.d1 : mock_ms.ultimo == 2 ? mock_ms.d2 : 0;
        if (mock_ms.ultimo == 1 && !mock_ms.d1_trabado) v += mock_ms.lecturas_d1++ % 5;   /* ruido del ADC */
        if (mock_ms.adc_cero) v = 0;
        mock_ms.ultimo = 0;
        r[0] = (uint8_t)(v >> 16); r[1] = (uint8_t)(v >> 8); r[2] = (uint8_t)v;
        return ESP_OK;
    }
    return ESP_FAIL;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *w, size_t n, int t)
{
    (void)t;
    if (d->addr == 0x77) return ms_tx(w, n, NULL, 0);
    if (n == 2) return mpu_escribir(w[0], w[1]);
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *w, size_t nw, uint8_t *r, size_t nr,
                                      int t)
{
    (void)t;
    if (d->addr == 0x77) return ms_tx(w, nw, r, nr);
    return mpu_leer(w[0], r, nr);
}
