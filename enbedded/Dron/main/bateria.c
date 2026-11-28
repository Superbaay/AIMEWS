/*
 * bateria.c — voltaje del paquete 3S por el divisor de pines.h (plan 5.8).
 *
 * Por qué medirlo: sin el voltaje puedes sobredescargar la LiPo sin darte cuenta
 * (< 3.0-3.3 V por celda la daña y puede inflarse en la siguiente carga).
 *
 * Cadena de la medida:
 *   +BAT --[R_ARRIBA 100k]--+--[R_ABAJO 22k]-- GND      (+ 100 nF del pin a GND)
 *                           |
 *                         GPIO1 (ADC1_CH0)
 *   V_pin = V_bat * R_ABAJO / (R_ARRIBA + R_ABAJO)  ->  V_bat = V_pin * 122 / 22
 *
 * Decisiones:
 *   - ADC1 y no ADC2: el ADC2 del S3 lo usa el WiFi y daría lecturas fallidas.
 *   - Atenuación de 12 dB: el pin admite hasta ~3.1 V; 12.6 V (3S llena) da 2.27 V.
 *   - Calibración "curve fitting" de ESP-IDF: usa los datos de fábrica grabados en
 *     el eFuse del chip para pasar la cuenta cruda a mV. Sin ella el ADC del ESP32
 *     se equivoca fácilmente un 5-10 % (no es lineal ni igual entre chips).
 *   - Se promedian MUESTRAS_PROMEDIO lecturas: el ruido de los ESC entra al divisor.
 *   - El factor BATERIA_FACTOR_CAL (pines.h) corrige lo que quede (tolerancia de
 *     las resistencias), medido con multímetro.
 *
 * Solo se llama desde el núcleo 0 (main.c, ~10 Hz): el handle del ADC no se comparte.
 * DUEÑO: C-HW. Interfaz: bateria.h.
 */
#include "bateria.h"

#include "esp_log.h"
#include "pines.h"
#include "sdkconfig.h"

#if CONFIG_DRON_BATERIA_ADC
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#endif

static const char *TAG = "bateria";

#if CONFIG_DRON_BATERIA_ADC

/* 16 lecturas oneshot tardan del orden de cientos de us: nada para un bucle de 100 ms. */
#define MUESTRAS_PROMEDIO 16

static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t cali;
static adc_channel_t canal;
static bool listo;

esp_err_t bateria_iniciar(void)
{
    adc_unit_t unidad;
    /* El número de canal se obtiene del GPIO: así pines.h sigue siendo el único
     * lugar con números de pin. */
    esp_err_t err = adc_oneshot_io_to_channel(PIN_BATERIA_ADC, &unidad, &canal);
    if (err != ESP_OK || unidad != ADC_UNIT_1) {
        ESP_LOGE(TAG, "GPIO%d no es un pin del ADC1", PIN_BATERIA_ADC);
        return err != ESP_OK ? err : ESP_ERR_INVALID_ARG;
    }

    adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = ADC_UNIT_1};
    err = adc_oneshot_new_unit(&ucfg, &adc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_new_unit: %s", esp_err_to_name(err));
        return err;
    }
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    err = adc_oneshot_config_channel(adc, canal, &ccfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_config_channel: %s", esp_err_to_name(err));
        return err;
    }

    adc_cali_curve_fitting_config_t kcfg = {
        .unit_id = ADC_UNIT_1,
        .chan = canal,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    err = adc_cali_create_scheme_curve_fitting(&kcfg, &cali);
    if (err != ESP_OK) {
        /* Sin calibración el número sería poco fiable: es mejor decir "sin medida"
         * (-1) que mostrar un voltaje equivocado y confiarse con la LiPo. */
        ESP_LOGE(TAG, "sin calibración del ADC (%s): el voltaje queda sin medida",
                 esp_err_to_name(err));
        return err;
    }
    listo = true;
    ESP_LOGI(TAG, "divisor %.0fk/%.0fk en GPIO%d (ADC1 canal %d, 12 dB, curve fitting)",
             (double)(BATERIA_R_ARRIBA_OHM / 1000.0f), (double)(BATERIA_R_ABAJO_OHM / 1000.0f),
             PIN_BATERIA_ADC, (int)canal);
    return ESP_OK;
}

float bateria_leer_v(void)
{
    if (!listo) return -1.0f;
    int suma_mv = 0, validas = 0;
    for (int i = 0; i < MUESTRAS_PROMEDIO; i++) {
        int crudo = 0, mv = 0;
        if (adc_oneshot_read(adc, canal, &crudo) != ESP_OK) continue;
        if (adc_cali_raw_to_voltage(cali, crudo, &mv) != ESP_OK) continue;
        suma_mv += mv;
        validas++;
    }
    if (validas == 0) return -1.0f;
    float v_pin = (float)suma_mv / (float)validas / 1000.0f;
    float relacion = (BATERIA_R_ARRIBA_OHM + BATERIA_R_ABAJO_OHM) / BATERIA_R_ABAJO_OHM;
    return v_pin * relacion * BATERIA_FACTOR_CAL;
}

#else  /* !CONFIG_DRON_BATERIA_ADC */

/* Divisor desactivado en menuconfig: el pin flotaría y leería basura. */
esp_err_t bateria_iniciar(void)
{
    ESP_LOGW(TAG, "medida de batería desactivada (menuconfig -> DRON_BATERIA_ADC)");
    return ESP_OK;
}

float bateria_leer_v(void)
{
    return -1.0f;
}

#endif
