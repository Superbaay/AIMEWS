/*
 * esc_pwm.c — 4 salidas de pulso de servo/ESC con el periférico LEDC (plan 5.7).
 *
 * Por qué LEDC: genera el PWM por HARDWARE. Una vez escrito el ancho, el pulso
 * se repite solo cada periodo sin gastar CPU, aunque el núcleo esté ocupado.
 *
 * Señal: pulso de 1000 us = parado ... 2000 us = máximo, repetido a CONFIG_DRON_ESC_HZ
 * (50 Hz lo entiende cualquier ESC; 400 Hz solo si su firmware lo admite). Lo que
 * decide la potencia es el ANCHO del pulso en us, no la frecuencia.
 *
 * Resolución: el LEDC del ESP32-S3 tiene contadores de 14 bits como máximo
 * (SOC_LEDC_TIMER_BIT_WIDTH = 14; el ESP32 clásico llegaba a 20). Con 14 bits el
 * periodo se divide en 16384 pasos:
 *     50 Hz : 20000 us / 16384 = 1.22 us por paso  -> ~820 pasos entre 1000 y 2000 us
 *    400 Hz :  2500 us / 16384 = 0.15 us por paso  -> ~6550 pasos
 * Un ESC de servo típico distingue del orden de 1 us, así que 14 bits sobran
 * incluso a 50 Hz. El reloj de 80 MHz (APB) dividido entre 16384 pasos da ~4.9 kHz
 * como frecuencia máxima con 14 bits: 400 Hz cabe de sobra.
 *
 * Los 4 canales usan UN solo temporizador: así los 4 pulsos empiezan alineados y
 * cambiar la frecuencia cambia los 4 a la vez.
 *
 * DUEÑO: C-HW. Interfaz: esc_pwm.h. Pines: pines.h.
 */
#include "esc_pwm.h"

#include <stdbool.h>
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nucleos.h"
#include "pines.h"

static const char *TAG = "esc";

#define ESC_MODO        LEDC_LOW_SPEED_MODE   /* el S3 solo tiene modo de baja velocidad */
#define ESC_TIMER       LEDC_TIMER_0
#define ESC_BITS        LEDC_TIMER_14_BIT
#define ESC_PASOS       (1u << 14)

static const int pines_esc[NUM_MOTORES] = PINES_ESC;
static const ledc_channel_t canales[NUM_MOTORES] = {LEDC_CHANNEL_0, LEDC_CHANNEL_1, LEDC_CHANNEL_2,
                                                    LEDC_CHANNEL_3};

static uint32_t frecuencia_hz;
static bool iniciado;
static uint16_t ultimo_us[NUM_MOTORES];   /* para no reescribir un canal que no cambió */

/* Vigía: el escritor (núcleo 1) sube "latido" en cada llamada; el vigía (núcleo 0) lo mira. */
static volatile uint32_t latido;
static volatile bool girando;            /* algún canal por encima de 1000 us */
static volatile bool vigia_cortado;

/* REGLA: un solo escritor. ledc_set_duty + ledc_update_duty NO son seguras si dos
 * tareas tocan el mismo canal a la vez (lo dice la documentación de ESP-IDF).
 * Después de esc_iniciar() (que llama main.c antes de crear tareas) SOLO
 * tarea_vuelo (núcleo 1) llama esc_escribir / esc_parar_todos.
 * Por qué no la versión "segura" ledc_set_duty_and_update: exige instalar el
 * servicio de fade (que no usamos) y puede ESPERAR a que termine un fade; el
 * lazo de 1 kHz no debe esperar a nadie. Y por qué no un spinlock propio: con el
 * fade instalado ledc_set_duty toma un semáforo, y eso dentro de una sección
 * crítica tumba al ESP32. Con un solo escritor no hace falta ninguno de los dos. */

static uint16_t recortar(uint16_t us)
{
    if (us < ESC_US_PARADO) return ESC_US_PARADO;
    if (us > ESC_US_MAXIMO) return ESC_US_MAXIMO;
    return us;
}

/* Ancho en us -> cuenta del LEDC: duty = us * hz * 16384 / 1e6 (redondeado).
 * En 64 bits porque 2000 * 400 * 16384 ya no cabe en 32. */
static uint32_t us_a_duty(uint16_t us)
{
    return (uint32_t)(((uint64_t)us * frecuencia_hz * ESC_PASOS + 500000u) / 1000000u);
}

esp_err_t esc_iniciar(uint32_t hz)
{
    if (hz < 50 || hz > 400) {
        ESP_LOGE(TAG, "frecuencia %lu Hz fuera de 50..400", (unsigned long)hz);
        return ESP_ERR_INVALID_ARG;
    }
    frecuencia_hz = hz;

#if CONFIG_DRON_SIN_SALIDAS
    /* Banco sin ESC (Kconfig): no se toca ningún pin. iniciado queda en false, así
     * que esc_escribir no hace nada; motores_us se sigue calculando y se ve en la
     * telemetría (prueba de signos 7.1-c). */
    ESP_LOGW(TAG, "DRON_SIN_SALIDAS: los ESC NO se configuran (ningún pulso sale por GPIO %d/%d/%d/%d)",
             pines_esc[0], pines_esc[1], pines_esc[2], pines_esc[3]);
    for (int i = 0; i < NUM_MOTORES; i++) ultimo_us[i] = ESC_US_PARADO;
    return ESP_OK;
#endif

    ledc_timer_config_t tcfg = {
        .speed_mode = ESC_MODO,
        .duty_resolution = ESC_BITS,
        .timer_num = ESC_TIMER,
        .freq_hz = hz,
        .clk_cfg = LEDC_AUTO_CLK,   /* el driver elige un reloj que dé 14 bits a esta frecuencia */
    };
    esp_err_t err = ledc_timer_config(&tcfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config: %s", esp_err_to_name(err));
        return err;
    }

    /* Cada canal se configura YA con el duty de 1000 us: el primer pulso que sale
     * por el pin es "parado". Antes de esto el pin es entrada (alta impedancia) y la
     * resistencia de 10 kΩ a GND (pines.h) lo mantiene en bajo: el ESC no ve nada. */
    for (int i = 0; i < NUM_MOTORES; i++) {
        ledc_channel_config_t ccfg = {
            .gpio_num = pines_esc[i],
            .speed_mode = ESC_MODO,
            .channel = canales[i],
            .timer_sel = ESC_TIMER,
            .duty = us_a_duty(ESC_US_PARADO),
            .hpoint = 0,
        };
        err = ledc_channel_config(&ccfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "canal M%d (GPIO%d): %s", i + 1, pines_esc[i], esp_err_to_name(err));
            return err;
        }
        ultimo_us[i] = ESC_US_PARADO;
    }
    iniciado = true;
    ESP_LOGI(TAG, "4 ESC a %lu Hz, 14 bits (%.2f us por paso), GPIO %d/%d/%d/%d en 1000 us",
             (unsigned long)hz, (double)(1e6f / (float)hz / (float)ESC_PASOS), pines_esc[0],
             pines_esc[1], pines_esc[2], pines_esc[3]);
    return ESP_OK;
}

static void cortar_salidas(void);

void esc_escribir(const uint16_t us[NUM_MOTORES])
{
    latido++;
    if (!iniciado) return;   /* sin LEDC: nada que escribir */
    if (vigia_cortado) {
        /* R2F-08: cortado por el vigía. No basta con no escribir: si este núcleo se paró
         * DENTRO de un esc_escribir anterior (entre la comprobación y ledc_update_duty), al
         * reanudarse reactiva el canal. Se vuelve a cortar en cada llamada (ledc_stop es
         * idempotente) y el vigía sigue cortando cada 5 ms. */
        cortar_salidas();
        girando = false;
        return;
    }
    for (int i = 0; i < NUM_MOTORES; i++) {
        uint16_t v = recortar(us[i]);
        if (v == ultimo_us[i]) continue;   /* el LEDC ya repite este ancho solo */
        uint32_t duty = us_a_duty(v);
        /* set_duty + update_duty solo escriben registros (unos pocos us, sin esperas):
         * no bloquean al lazo de 1 kHz. El ancho nuevo entra al empezar el siguiente
         * periodo, así que nunca sale un pulso "cortado" a medias. */
        if (ledc_set_duty(ESC_MODO, canales[i], duty) == ESP_OK &&
            ledc_update_duty(ESC_MODO, canales[i]) == ESP_OK) {
            ultimo_us[i] = v;   /* si fallara, se reintenta en el siguiente ms */
        }
    }
    bool alguno = false;
    for (int i = 0; i < NUM_MOTORES; i++) alguno = alguno || ultimo_us[i] > ESC_US_PARADO;
    girando = alguno;
}

void esc_parar_todos(void)
{
    static const uint16_t parado[NUM_MOTORES] = {ESC_US_PARADO, ESC_US_PARADO, ESC_US_PARADO,
                                                 ESC_US_PARADO};
    esc_escribir(parado);
}

/* ------------------------------------------------------------------ vigía */

#define VIGIA_PERIODO_MS 5

static uint32_t vigia_limite_ms;

static void cortar_salidas(void)
{
    /* Pin en bajo y sin pulsos: un ESC sin señal para el motor (pierde el "armado"). */
    for (int i = 0; i < NUM_MOTORES; i++) ledc_stop(ESC_MODO, canales[i], 0);
}

static void tarea_vigia(void *arg)
{
    (void)arg;
    uint32_t visto = latido;
    int64_t t_cambio = esp_timer_get_time(), t_vuelta = t_cambio;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(VIGIA_PERIODO_MS));
        int64_t ahora = esp_timer_get_time();
        /* Si el propio vigía estuvo parado (p. ej. la flash congela los DOS núcleos al
         * guardar en NVS), no sabe nada de ese rato: se vuelve a empezar la cuenta. */
        if (ahora - t_vuelta > (int64_t)vigia_limite_ms * 500) t_cambio = ahora;
        t_vuelta = ahora;
        uint32_t l = latido;
        if (l != visto || !girando) {
            visto = l;
            t_cambio = ahora;
            continue;
        }
        if (ahora - t_cambio > (int64_t)vigia_limite_ms * 1000) {
            vigia_cortado = true;     /* primero la bandera: esc_escribir deja de escribir */
            cortar_salidas();
            ESP_LOGE(TAG, "VIGÍA: la tarea de vuelo no escribe los ESC hace %lu ms con un motor girando: "
                          "salidas cortadas hasta reiniciar", (unsigned long)vigia_limite_ms);
            /* R2F-08: el vigía NO se borra: sigue cortando cada 5 ms hasta reiniciar, por si
             * una escritura del núcleo 1 que se quedó a medias reactiva algún canal. */
            for (;;) {
                vTaskDelay(pdMS_TO_TICKS(VIGIA_PERIODO_MS));
                cortar_salidas();
            }
        }
    }
}

esp_err_t esc_vigia_iniciar(uint32_t limite_ms)
{
    if (!iniciado) return ESP_OK;   /* sin LEDC (o DRON_SIN_SALIDAS) no hay nada que vigilar */
    vigia_limite_ms = limite_ms < 20u ? 20u : limite_ms;
    /* Prioridad alta en el núcleo 0 (por encima de la red y del barómetro): casi no usa
     * CPU (despierta cada 5 ms, lee dos variables). */
    BaseType_t ok = xTaskCreatePinnedToCore(tarea_vigia, "vigia_esc", 2560, NULL, PRIORIDAD_BAROMETRO + 1, NULL,
                                            NUCLEO_SISTEMA);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

bool esc_vigia_disparado(void)
{
    return vigia_cortado;
}
