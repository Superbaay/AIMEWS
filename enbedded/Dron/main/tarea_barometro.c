/*
 * tarea_barometro — presión, temperatura y altura relativa (núcleo 0).
 *
 * Copiada de Examples/Dron_telemetria_ws (mismo cableado: HW-291 en el bus I2C
 * del IMU, SDA=GPIO12 / SCL=GPIO15, dirección 0x77). Solo publica en sensores.h;
 * el lazo de vuelo todavía no la usa (sin modo de altura fija).
 *
 * Igual que el ejemplo Barometro_HW291 (verificado en la placa: ~89 Hz,
 * σ 10 cm, 0 errores I2C), pero compartiendo el bus I2C con el IMU.
 *
 * Por qué ~89 Hz es "la mayor frecuencia estable":
 *   - Con OSR 4096 cada conversión tarda hasta 9.04 ms (datasheet) y se
 *     espera 10-11 ms con el tick de 1 ms: unas 89-95 presiones por segundo.
 *     La temperatura solo se mide 1 de cada 20 veces.
 *   - Bajar el OSR da más Hz pero más ruido por muestra (OSR 256: ~1 kHz con
 *     6.5 Pa ≈ 55 cm); promediando para quitar ese ruido se acaba con la
 *     misma resolución por segundo y con 10 veces más tráfico en el bus que
 *     comparte con el IMU de 1 kHz. Cambia OSR_PRESION si quieres probarlo.
 */
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ms5611.h"
#include "nucleos.h"
#include "pines.h"
#include "sensores.h"
#include "vuelo_estado.h"

static const char *TAG = "barometro";

#define OSR_PRESION             MS5611_OSR_4096
#define OSR_TEMPERATURA         MS5611_OSR_1024
#define CADA_N_TEMPERATURA      20
#define SEGUNDOS_CALENTAMIENTO  5     // el chip se calienta 1-2 °C al empezar
#define MUESTRAS_REFERENCIA     64
#define PERIODO_BLOQUE_US       100000 // se publica la media de cada 100 ms

#define DATO_VIEJO_US           300000 // sin una presión buena en este tiempo -> listo = false (L7-02)
#define ERRORES_PARA_RECUPERAR  10     // errores I2C seguidos -> reset del chip (y del bus si está desarmado)
#define D1_IGUALES_MAX          20     // R3F-03: el ADC de 24 bits con OSR 4096 nunca repite tanto: chip/bus trabado

// Lanzar la conversión -> dormir mientras el ADC trabaja -> recoger.
static esp_err_t convertir(ms5611_handle_t baro, ms5611_channel_t canal, ms5611_osr_t osr, uint32_t *adc)
{
    esp_err_t err = ms5611_start(baro, canal);
    if (err != ESP_OK) return err;
    // +1 ms de margen y +1 tick: vTaskDelay(n) puede durar entre n-1 y n ticks.
    vTaskDelay(pdMS_TO_TICKS(ms5611_conversion_time_us(osr) / 1000 + 1) + 1);
    return ms5611_fetch(baro, adc);
}

static bool tomar_referencia(ms5611_handle_t baro, float *presion_suelo_pa)
{
    float suma = 0;
    int validas = 0;
    ms5611_data_t dato;
    for (int i = 0; i < MUESTRAS_REFERENCIA; i++) {
        if (ms5611_read(baro, &dato) == ESP_OK && ms5611_pressure_plausible(dato.pressure_pa)) {
            suma += dato.pressure_pa;
            validas++;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));   // no girar sin dormir si el bus falla
        }
    }
    if (validas < MUESTRAS_REFERENCIA / 2) return false;
    *presion_suelo_pa = suma / validas;
    return true;
}

/* Tras un error: dormir con espera creciente (10 ms ... 500 ms) y, cada
 * ERRORES_PARA_RECUPERAR seguidos, reiniciar el chip. L7-02: antes un NACK hacía girar
 * esta tarea (prioridad 19, por encima de lwIP) sin dormir, dejando sin CPU al núcleo 0. */
static void tras_error(ms5611_handle_t baro, uint32_t *seguidos, estado_barometro_t *publicado)
{
    publicado->errores_i2c++;
    (*seguidos)++;
    if (*seguidos % ERRORES_PARA_RECUPERAR == 0) {
        // El bus es compartido con el IMU: liberarlo (9 pulsos de SCL) solo desarmado.
        bool armado = vuelo_esta_armado();
        esp_err_t r = ms5611_recover(baro, !armado);
        ESP_LOGW(TAG, "%lu errores seguidos: reinicio del barómetro%s -> %s", (unsigned long)*seguidos,
                 armado ? "" : " y del bus", esp_err_to_name(r));
    }
    vTaskDelay(pdMS_TO_TICKS(ms5611_backoff_ms(*seguidos)) + 1);
}

void tarea_barometro(void *arg)
{
    ms5611_handle_t baro = arg;
    estado_barometro_t publicado = {0};
    ms5611_data_t dato;
    uint32_t seguidos = 0;

    ESP_LOGI(TAG, "calentando %d s... (dron quieto)", SEGUNDOS_CALENTAMIENTO);
    int64_t fin = esp_timer_get_time() + SEGUNDOS_CALENTAMIENTO * 1000000LL;
    while (esp_timer_get_time() < fin) {
        if (ms5611_read(baro, &dato) != ESP_OK) tras_error(baro, &seguidos, &publicado);
        else seguidos = 0;
    }

    float presion_suelo_pa;
    while (!tomar_referencia(baro, &presion_suelo_pa)) {
        ESP_LOGE(TAG, "sin lecturas válidas para la referencia: reintento en 1 s");
        publicado.listo = false;
        sensores_escribir_baro(&publicado);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ESP_LOGI(TAG, "altura 0 = %.2f hPa", presion_suelo_pa / 100.0f);

    // d2 solo es válido tras una temperatura BUENA (L7-03): sin ella no se calcula presión.
    uint32_t d1 = 0, d2 = 0, d_nuevo = 0, d1_previo = 0, d1_iguales = 0;
    bool hay_d2 = convertir(baro, MS5611_D2_TEMPERATURE, OSR_TEMPERATURA, &d_nuevo) == ESP_OK;
    if (hay_d2) d2 = d_nuevo;

    uint32_t n = 0;
    int n_bloque = 0;
    float suma_altura = 0, suma_presion = 0;
    int64_t t_bloque = esp_timer_get_time(), t_ultima_buena = t_bloque;

    for (;;) {
        if (sensores_tomar_cero_altura()) {
            // L7-13: tomar la referencia bloquea ~1.3 s y cambia el cero: en vuelo, no.
            if (vuelo_esta_armado()) {
                ESP_LOGW(TAG, "cero_altura ignorado: el dron está armado");
            } else {
                // R3F-12: mientras se toma, "no listo" y tomando_cero (el núcleo 1 no arma); y
                // si aun así se armó en ese segundo (carrera), el cero nuevo se descarta.
                publicado.listo = false;
                publicado.tomando_cero = true;
                sensores_escribir_baro(&publicado);
                float nueva_pa;
                if (tomar_referencia(baro, &nueva_pa)) {
                    if (vuelo_esta_armado()) {
                        ESP_LOGW(TAG, "cero_altura descartado: se armó mientras se tomaba");
                    } else {
                        presion_suelo_pa = nueva_pa;
                        ESP_LOGI(TAG, "nueva altura 0 = %.2f hPa (pedido por el panel)", presion_suelo_pa / 100.0f);
                    }
                }
                publicado.tomando_cero = false;
                sensores_escribir_baro(&publicado);   // listo vuelve con el siguiente bloque bueno
                suma_altura = suma_presion = 0;
                n_bloque = 0;
                t_bloque = t_ultima_buena = esp_timer_get_time();
            }
        }
        if (!hay_d2 || ++n % CADA_N_TEMPERATURA == 0) {
            if (convertir(baro, MS5611_D2_TEMPERATURE, OSR_TEMPERATURA, &d_nuevo) == ESP_OK) {
                d2 = d_nuevo;
                hay_d2 = true;
            } else {
                tras_error(baro, &seguidos, &publicado);
            }
        }
        bool buena = false;
        if (hay_d2 && convertir(baro, MS5611_D1_PRESSURE, OSR_PRESION, &d1) == ESP_OK) {
            ms5611_compensate(baro, d1, d2, &dato);
            buena = ms5611_pressure_plausible(dato.pressure_pa);
            // R3F-03: la misma lectura cruda una y otra vez = chip o bus trabado (la altura
            // quedaría congelada con listo = true): cuenta como error (y lleva al reinicio).
            d1_iguales = d1 == d1_previo ? d1_iguales + 1 : 0;
            d1_previo = d1;
            if (d1_iguales >= D1_IGUALES_MAX) buena = false;
        }
        int64_t ahora = esp_timer_get_time();
        if (buena) {
            seguidos = 0;
            t_ultima_buena = ahora;
            suma_altura += ms5611_altitude_m(dato.pressure_pa, presion_suelo_pa);
            suma_presion += dato.pressure_pa;
            n_bloque++;
        } else if (hay_d2) {
            tras_error(baro, &seguidos, &publicado);   // se descarta esta muestra
            ahora = esp_timer_get_time();
        }

        // La media de ~9 muestras baja el ruido unas 3 veces (raíz de 9).
        if (ahora - t_bloque >= PERIODO_BLOQUE_US) {
            if (n_bloque > 0) {
                publicado.listo = true;
                publicado.hz = n_bloque * 1e6f / (ahora - t_bloque);
                publicado.altura_m = suma_altura / n_bloque;
                publicado.presion_hpa = suma_presion / n_bloque / 100.0f;
                publicado.temp_c = dato.temp_c;
            } else {
                publicado.hz = 0;
            }
            // Sin una presión buena reciente la altura publicada ya no es cierta.
            if (ahora - t_ultima_buena > DATO_VIEJO_US) publicado.listo = false;
            sensores_escribir_baro(&publicado);
            suma_altura = suma_presion = 0;
            n_bloque = 0;
            t_bloque = ahora;
        }
    }
}
