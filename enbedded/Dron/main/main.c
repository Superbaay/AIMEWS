/*
 * ============================================================================
 *  Dron SAMATI v1 mejorado — ESP32-S3 N16R8, IMU + 4 ESC, control desde el panel
 * ============================================================================
 *
 *  Plan: Documents/SAMATI/planes/Plan_dron_v1_mejorado.md (secciones 3 y 5).
 *  Basado en Examples/Dron_telemetria_ws (IMU a 1 kHz, WebSocket y OTA probados).
 *
 *      qué                  ritmo                   tarea / núcleo
 *      ---                  -----                   --------------
 *      lazo de vuelo        1000 Hz (INT + FIFO)    tarea_vuelo.c   / núcleo 1
 *      WiFi + API + OTA     telemetría a 10 Hz      enlace_api.c    / núcleo 0
 *      batería + LED + log  10 Hz / 1 Hz            app_main (este) / núcleo 0
 *      barómetro            ~89 Hz, OSR 4096        tarea_barometro.c / núcleo 0
 *      GPS NEO-6M           5 Hz, 115200 baud       tarea_gps.c     / núcleo 0
 *      LiDAR TF Mini Plus   100 Hz, mediana de 5    tarea_lidar.c   / núcleo 0
 *
 *  Cableado de los sensores = el de Examples/Dron_telemetria_ws (pines.h): barómetro
 *  en el bus I2C del IMU (12/15, 0x77), GPS 18/17 (UART1), LiDAR 6/7 (UART2, 5 V).
 *
 *  ORDEN DE ARRANQUE (cada paso tiene su porqué):
 *   1. esc_iniciar PRIMERO: desde el reset los pines de los ESC flotan (la
 *      resistencia de 10 kΩ a GND los sujeta). Cuanto antes salga el pulso de
 *      1000 us, antes el ESC ve "parado" y no se queda pitando ni arma raro.
 *   2. nvs_flash_init: el WiFi y los ajustes (PID, empuje, Kalman) viven ahí.
 *   3. ota_revisar_arranque: si esta versión llegó por OTA, arma el rollback.
 *   4. ajustes: se leen ANTES de crear la tarea de vuelo, que los recibe por
 *      argumento (así el núcleo 1 nunca toca la NVS).
 *   5. vuelo_estado_iniciar: la cola y el spinlock deben existir antes de que el
 *      enlace o la tarea de vuelo los usen.
 *   6. Bus I2C creado desde una tarea del núcleo 1 (ver crear_bus_i2c), luego el
 *      barómetro (su init libera el bus si quedó trabado tras flashear, ANTES de
 *      que el IMU empiece a leer a 1 kHz) y luego el IMU.
 *   7. tarea_vuelo en el núcleo 1 (aunque la IMU falle: así publica ERROR), y las
 *      tareas del GPS y el LiDAR (se inician solas y reintentan si no están).
 *   8. bateria_iniciar, 9. enlace_api_iniciar (WiFi: lo más lento, al final).
 *
 *  Compilar y flashear: ver README.md. SIN HÉLICES en todas las pruebas de banco.
 * ============================================================================
 */

#include <stdio.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "ajustes_nvs.h"
#include "bateria.h"
#include "enlace_api.h"
#include "esc_pwm.h"
#include "mpu6x00.h"
#include "ota_dron.h"
#include "pines.h"
#include "sensores.h"
#include "tarea_vuelo.h"
#include "vuelo_estado.h"

static const char *TAG = "dron";

/* Filtro paso bajo interno del IMU: 2 = 98 Hz / 2.8 ms (el del ejemplo). Deja pasar
 * lo que el PID necesita corregir y corta parte de la vibración de los motores. */
#define DLPF_DRON       2
#define INTENTOS_IMU    5

/* Lo que recibe la tarea de vuelo: static para que viva todo el programa. */
static config_tarea_vuelo_t config_vuelo;

/* ------------------------------------------------------------------ I2C */

/* El driver I2C instala su interrupción en el núcleo que crea el bus. Si se
 * creara aquí (app_main, núcleo 0), cada transferencia del IMU esperaría a que el
 * WiFi/TLS suelte ese núcleo: medido en el ejemplo, la lectura pasaba de ~450 us a
 * ~1000 us, con atascos de 20 ms. Por eso se crea desde una tarea breve fijada al
 * núcleo 1, el mismo del lazo de vuelo. */
static i2c_master_bus_handle_t bus_creado;
static esp_err_t error_bus;

static void tarea_crear_bus(void *aviso)
{
    i2c_master_bus_config_t cfg = {
        .i2c_port = 0,
        .sda_io_num = PIN_IMU_SDA,
        .scl_io_num = PIN_IMU_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,  /* ayuda; el GY-521 trae los suyos */
    };
    error_bus = i2c_new_master_bus(&cfg, &bus_creado);
    xTaskNotifyGive((TaskHandle_t)aviso);
    vTaskDelete(NULL);
}

static i2c_master_bus_handle_t crear_bus_i2c(void)
{
    xTaskCreatePinnedToCore(tarea_crear_bus, "crear_bus", 3072, xTaskGetCurrentTaskHandle(), 5, NULL,
                            NUCLEO_VUELO);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (error_bus != ESP_OK) {
        ESP_LOGE(TAG, "no se pudo crear el bus I2C: %s", esp_err_to_name(error_bus));
        return NULL;
    }
    return bus_creado;
}

static mpu_handle_t iniciar_imu(i2c_master_bus_handle_t bus)
{
    if (!bus) return NULL;
    mpu_config_t cfg = MPU_CONFIG_DEFAULT();   /* 0x68, 400 kHz, 1000 Hz, ±4 g */
    cfg.bus = bus;
    cfg.sda_gpio = PIN_IMU_SDA;                /* solo para el diagnóstico del driver */
    cfg.scl_gpio = PIN_IMU_SCL;
    cfg.addr = IMU_DIRECCION;
    /* ±2000 °/s como los controladores de vuelo: con ±500 un giro brusco satura el
     * sensor (se vio 498 °/s al mover la placa) y el ángulo integrado se pierde. */
    cfg.gyro_fs = MPU_GYRO_2000;
    cfg.int_gpio = PIN_IMU_INT;
    cfg.dlpf = DLPF_DRON;
    mpu_handle_t imu = NULL;
    /* Justo después de flashear (reinicio a mitad de una lectura) el IMU a veces no
     * responde al primer intento: se libera el bus (9 pulsos de SCL) y se reintenta. */
    for (int intento = 1; intento <= INTENTOS_IMU; intento++) {
        esp_err_t err = mpu_init(&cfg, &imu);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "IMU %s (WHO_AM_I 0x%02X)", mpu_model(imu), mpu_who_am_i(imu));
            return imu;
        }
        ESP_LOGW(TAG, "IMU no responde (intento %d/%d, %s): recuperando el bus", intento,
                 INTENTOS_IMU, esp_err_to_name(err));
        i2c_master_bus_reset(bus);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGE(TAG, "IMU no responde: revisa SDA=GPIO%d, SCL=GPIO%d, 3V3 y GND", PIN_IMU_SDA,
             PIN_IMU_SCL);
    return NULL;
}

/* ------------------------------------------------------------------ LED */

/* Apagado = desarmado · fijo = armado · parpadeo rápido (5 Hz) = failsafe o error.
 * Se ve el estado sin abrir el panel: útil con el dron en la mano. */
static void led_actualizar(const telemetria_vuelo_t *t, uint32_t vuelta)
{
    int nivel = 0;
    switch (t->estado) {
    case VUELO_ARMADO:   nivel = 1; break;
    case VUELO_FAILSAFE:
    case VUELO_ERROR:    nivel = (int)(vuelta & 1u); break;
    default:             nivel = 0; break;
    }
#if !CONFIG_DRON_SIN_SALIDAS
    gpio_set_level(PIN_LED_ESTADO, nivel);
#else
    (void)nivel;
#endif
}

/* -------------------------------------------------------------- monitor */

static void imprimir_estado(const telemetria_vuelo_t *t)
{
    static const char *estados[] = NOMBRES_ESTADO_VUELO;
    static const char *modos[] = NOMBRES_MODO;
    char bat[16];
    if (t->v_bateria < 0.0f) snprintf(bat, sizeof(bat), "sin medida");
    else snprintf(bat, sizeof(bat), "%.2f V", (double)t->v_bateria);
    printf("%-9s %-5s | lazo %4.0f Hz hueco %5lu us err %lu nan %lu | R%+6.1f P%+6.1f Y%+6.1f | "
           "acel %.2f M %u %u %u %u%s | ctrl %lu ms | bat %s | API %s | %s\n",
           estados[t->estado], modos[t->modo], (double)t->lazo_hz,
           (unsigned long)t->lazo_atraso_max_us, (unsigned long)t->imu_errores_i2c,
           (unsigned long)t->imu_muestras_malas,   /* R7F-08: muestras NaN/Inf descartadas */
           (double)t->kalman.alabeo, (double)t->kalman.cabeceo, (double)t->kalman.guinada,
           (double)t->acelerador, t->motores_us[0], t->motores_us[1], t->motores_us[2],
           t->motores_us[3], t->saturado ? " SAT" : "", (unsigned long)t->ms_sin_control, bat,
           enlace_api_conectado() ? "conectada" : "desconectada", t->motivo);

    estado_sensores_t e;
    sensores_leer(&e);
    char baro[48] = "apagado", gps[48] = "apagado", lidar[48] = "apagado";
    if (e.con_baro) {
        if (e.baro.listo) snprintf(baro, sizeof(baro), "%4.1f Hz %7.2f hPa %+6.2f m", (double)e.baro.hz,
                                   (double)e.baro.presion_hpa, (double)e.baro.altura_m);
        else snprintf(baro, sizeof(baro), "sin sensor");
    }
    if (e.con_gps) {
        if (e.gps.listo) snprintf(gps, sizeof(gps), "%3.1f Hz %s %u sat", (double)e.gps.hz,
                                  e.gps.fix ? "fix" : "sin fix", e.gps.satelites_usados);
        else snprintf(gps, sizeof(gps), "sin GPS");
    }
    if (e.con_lidar) {
        if (!e.lidar.listo) snprintf(lidar, sizeof(lidar), "sin sensor");
        else if (!e.lidar.valido) snprintf(lidar, sizeof(lidar), "%3.0f Hz sin medida (señal %u)",
                                           (double)e.lidar.hz, e.lidar.fuerza);
        else snprintf(lidar, sizeof(lidar), "%3.0f Hz %5.2f m (señal %u)", (double)e.lidar.hz,
                      (double)e.lidar.distancia_m, e.lidar.fuerza);
    }
    printf("          sensores | BARO %s | GPS %s | LIDAR %s\n", baro, gps, lidar);
}

/* ----------------------------------------------------------------- main */

void app_main(void)
{
    /* 1) Motores a 1000 us lo antes posible. */
    esp_err_t err = esc_iniciar(CONFIG_DRON_ESC_HZ);
    config_vuelo.esc_ok = (err == ESP_OK);
    if (err != ESP_OK) {
        /* Sin LEDC los pines quedan en bajo (10 kΩ a GND): el ESC no recibe pulsos y
         * no arma. La tarea de vuelo entrará en ERROR para que no se intente volar. */
        ESP_LOGE(TAG, "esc_iniciar: %s", esp_err_to_name(err));
    }

    /* 2) NVS (el WiFi guarda su calibración aquí; también PID y tabla de empuje). */
    err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* 3) Si esta versión acaba de llegar por OTA, tiene un tiempo para conectarse a
     *    la API o el bootloader vuelve a la anterior (ota_dron.c). */
    ota_revisar_arranque();

    /* 4) Ajustes guardados (o los de contratos.h si no hay nada). */
    err = ajustes_iniciar();
    if (err != ESP_OK) ESP_LOGW(TAG, "ajustes_iniciar: %s (se usan los de fábrica)", esp_err_to_name(err));
    ajustes_leer_pid(config_vuelo.pid);
    ajustes_leer_empuje(&config_vuelo.tabla);
    ajustes_leer_kalman(&config_vuelo.kalman);

    /* 5) Lo compartido entre núcleos. */
    vuelo_estado_iniciar();

    /* LED de estado: salida, apagado (= desarmado). */
#if !CONFIG_DRON_SIN_SALIDAS   /* banco sin salidas: el pin del LED no se toca */
    gpio_config_t led = {.pin_bit_mask = 1ULL << PIN_LED_ESTADO, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&led);
    gpio_set_level(PIN_LED_ESTADO, 0);
#endif

    /* 6) Bus I2C (interrupción en el núcleo 1) + IMU. */
    i2c_master_bus_handle_t bus = crear_bus_i2c();
    sensores_iniciar_i2c(bus);
    config_vuelo.imu = iniciar_imu(bus);

    /* 7) Lazo de vuelo. Se crea aunque falte la IMU: entra en ERROR, mantiene los
     *    motores a 1000 us y el panel ve por qué. */
    xTaskCreatePinnedToCore(tarea_vuelo, "vuelo", PILA_TAREA_VUELO, &config_vuelo, PRIORIDAD_VUELO,
                            NULL, NUCLEO_VUELO);
    sensores_iniciar_uart();

    /* 8) Batería (si falla, se sigue sin medida: no bloquea el armado). */
    err = bateria_iniciar();
    if (err != ESP_OK) ESP_LOGW(TAG, "batería sin medida (%s)", esp_err_to_name(err));

    /* 9) WiFi + API. No bloquea: reintenta sola en segundo plano. */
    enlace_api_iniciar();

    /* Bucle de 100 ms en el núcleo 0 (prioridad 1 de app_main: lo más bajo que hay). */
    bool aviso_bateria = false;
    for (uint32_t vuelta = 0;; vuelta++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        float v_bat = bateria_leer_v();
        vuelo_publicar_bateria(v_bat);

        telemetria_vuelo_t t;
        vuelo_leer_telemetria(&t);
        led_actualizar(&t, vuelta);

        /* Aviso (solo en el monitor; el panel lo ve en la telemetría): por debajo de
         * 3.5 V por celda en vuelo hay que aterrizar. */
        bool baja = v_bat >= 0.0f && v_bat < BATERIA_V_CELDA_AVISO * BATERIA_CELDAS;
        if (baja && !aviso_bateria) ESP_LOGW(TAG, "batería baja: %.2f V, aterriza", (double)v_bat);
        aviso_bateria = baja;

        if (vuelta % 10 == 0) imprimir_estado(&t);
    }
}
