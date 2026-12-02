/*
 * sensores.c — estado compartido y arranque del barómetro, el GPS y el LiDAR.
 * Igual que estado_dron.c + app_main de Examples/Dron_telemetria_ws.
 */
#include "sensores.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ms5611.h"
#include "nucleos.h"
#include "pines.h"
#include "sdkconfig.h"

static const char *TAG = "sensores";

/* Un bool de Kconfig desactivado NO se define (no vale 0): se traduce aquí. */
#if CONFIG_DRON_BAROMETRO
#define CON_BARO true
#else
#define CON_BARO false
#endif
#if CONFIG_DRON_GPS
#define CON_GPS true
#else
#define CON_GPS false
#endif
#if CONFIG_DRON_LIDAR
#define CON_LIDAR true
#else
#define CON_LIDAR false
#endif

static portMUX_TYPE candado = portMUX_INITIALIZER_UNLOCKED;
static estado_sensores_t estado = {.con_baro = CON_BARO, .con_gps = CON_GPS, .con_lidar = CON_LIDAR};
static volatile bool peticion_cero_altura;

void sensores_leer(estado_sensores_t *copia)
{
    taskENTER_CRITICAL(&candado);
    *copia = estado;
    taskEXIT_CRITICAL(&candado);
}

void sensores_escribir_baro(const estado_barometro_t *baro)
{
    taskENTER_CRITICAL(&candado);
    estado.baro = *baro;
    taskEXIT_CRITICAL(&candado);
}

void sensores_escribir_gps(const estado_gps_t *gps)
{
    taskENTER_CRITICAL(&candado);
    estado.gps = *gps;
    taskEXIT_CRITICAL(&candado);
}

void sensores_escribir_lidar(const estado_lidar_t *lidar)
{
    taskENTER_CRITICAL(&candado);
    estado.lidar = *lidar;
    taskEXIT_CRITICAL(&candado);
}

void sensores_pedir_cero_altura(void) { peticion_cero_altura = true; }

bool sensores_tomar_cero_altura(void)
{
    if (!peticion_cero_altura) return false;
    peticion_cero_altura = false;
    return true;
}

void sensores_iniciar_i2c(i2c_master_bus_handle_t bus)
{
#if CONFIG_DRON_BAROMETRO
    if (!bus) return;
    ms5611_config_t cfg = MS5611_CONFIG_DEFAULT();  /* 0x77, AUTO (el HW-291 trae un MS5607) */
    cfg.bus = bus;
    cfg.osr_pressure = MS5611_OSR_4096;
    cfg.osr_temperature = MS5611_OSR_1024;
    ms5611_handle_t baro = NULL;
    esp_err_t err = ESP_FAIL;
    /* Medido el 19-nov en el ejemplo: tras flashear, el bus a veces arranca con ruido
     * y el barómetro no contesta al primer intento. Liberar el bus y reintentar. */
    for (int intento = 1; intento <= 5; intento++) {
        err = ms5611_init(&cfg, &baro);
        if (err == ESP_OK) break;
        ESP_LOGW(TAG, "barómetro no responde (intento %d/5): recuperando el bus", intento);
        i2c_master_bus_reset(bus);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "barómetro no responde (%s): revisa SDA=GPIO%d, SCL=GPIO%d", esp_err_to_name(err),
                 PIN_IMU_SDA, PIN_IMU_SCL);
        return;
    }
    ESP_LOGI(TAG, "barómetro %s en 0x77", ms5611_get_variant(baro) == MS5611_VARIANT_MS5607 ? "MS5607" : "MS5611");
    /* Núcleo 0 pero por encima de la pila de red (ver nucleos.h): comparte el
     * candado del bus con el IMU del lazo de vuelo. */
    xTaskCreatePinnedToCore(tarea_barometro, "barometro", 4096, baro, PRIORIDAD_BAROMETRO, NULL, NUCLEO_SISTEMA);
#else
    (void)bus;
#endif
}

void sensores_iniciar_uart(void)
{
#if CONFIG_DRON_GPS
    xTaskCreatePinnedToCore(tarea_gps, "gps", 4096, NULL, PRIORIDAD_GPS, NULL, NUCLEO_SISTEMA);
#endif
#if CONFIG_DRON_LIDAR
    xTaskCreatePinnedToCore(tarea_lidar, "lidar", 4096, NULL, PRIORIDAD_LIDAR, NULL, NUCLEO_SISTEMA);
#endif
}
