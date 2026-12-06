/*
 * vuelo_estado.c — lo que comparten el núcleo 0 (enlace) y el núcleo 1 (vuelo).
 *
 * Dos mecanismos, cada uno para lo suyo:
 *   - COLA de FreeRTOS para los comandos (armar, paro, pid...): cada comando
 *     debe atenderse UNA vez y en orden. La cola no se pierde ninguno ni hace
 *     falta un candado: FreeRTOS la protege. El núcleo 1 la vacía con timeout 0,
 *     así que nunca se bloquea esperando al enlace.
 *   - SPINLOCK (portMUX) para "el último valor" (palancas, enlace, batería,
 *     telemetría): aquí no importa la historia, solo el valor más reciente. Un
 *     spinlock entre núcleos es lo más rápido: la sección crítica solo copia unos
 *     cientos de bytes (nunca printf, ni I2C, ni esperas dentro).
 *
 * DUEÑO: C-HW. Interfaz: vuelo_estado.h (coordinador) + lado del núcleo 1 en tarea_vuelo.h.
 */
#include "vuelo_estado.h"

#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "tarea_vuelo.h"

/* 8 comandos de margen: el panel manda pocos (un clic = uno) y el núcleo 1 los
 * saca cada ms. Si se llenara, el enlace responde error en vez de bloquearse. */
#define LARGO_COLA_COMANDOS 8

static portMUX_TYPE candado = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t cola_comandos;

/* Protegido por "candado": */
static palancas_t palancas;
static bool hay_palancas;
static int64_t palancas_recibidas_us;   /* reloj del dron (esp_timer) al recibir */
static bool enlace_autorizado;
static float v_bateria = -1.0f;
static telemetria_vuelo_t telemetria;

static uint32_t ms_desde(int64_t t_us, int64_t ahora_us)
{
    int64_t d = (ahora_us - t_us) / 1000;
    if (d < 0) d = 0;
    if (d > (int64_t)UINT32_MAX) d = UINT32_MAX;
    return (uint32_t)d;
}

void vuelo_estado_iniciar(void)
{
    if (!cola_comandos) cola_comandos = xQueueCreate(LARGO_COLA_COMANDOS, sizeof(comando_vuelo_t));
    taskENTER_CRITICAL(&candado);
    memset(&telemetria, 0, sizeof(telemetria));
    telemetria.estado = VUELO_DESARMADO;
    telemetria.modo = MODO_VUELO;
    for (int i = 0; i < NUM_MOTORES; i++) telemetria.motores_us[i] = ESC_US_PARADO;
    telemetria.v_bateria = -1.0f;
    strcpy(telemetria.motivo, "arrancando");
    hay_palancas = false;
    enlace_autorizado = false;
    v_bateria = -1.0f;
    taskEXIT_CRITICAL(&candado);
}

/* ------------------------------------------------------- núcleo 0 -> 1 */

bool vuelo_enviar_comando(const comando_vuelo_t *cmd)
{
    if (!cola_comandos || !cmd) return false;
    return xQueueSend(cola_comandos, cmd, 0) == pdTRUE;   /* 0 = nunca bloquea al enlace */
}

bool vuelo_fijar_geocerca(const geocerca_t *g)
{
    if (!g) return false;
    comando_vuelo_t cmd = {.tipo = CMD_GEOCERCA};
    cmd.dato.geocerca = *g;
    return vuelo_enviar_comando(&cmd);
}

void vuelo_publicar_palancas(const palancas_t *p)
{
    /* La hora de llegada se toma AQUÍ con el mismo reloj que usa tarea_vuelo
     * (esp_timer). Así ms_sin_control no depende de qué reloj usó quien llama
     * para p->t_ms (se guarda tal cual, solo informativo). */
    int64_t ahora = esp_timer_get_time();
    taskENTER_CRITICAL(&candado);
    palancas = *p;
    hay_palancas = true;
    palancas_recibidas_us = ahora;
    taskEXIT_CRITICAL(&candado);
}

void vuelo_publicar_enlace(bool autorizado)
{
    taskENTER_CRITICAL(&candado);
    enlace_autorizado = autorizado;
    taskEXIT_CRITICAL(&candado);
}

void vuelo_publicar_bateria(float v)
{
    taskENTER_CRITICAL(&candado);
    v_bateria = v;
    telemetria.v_bateria = v;
    taskEXIT_CRITICAL(&candado);
}

void vuelo_leer_telemetria(telemetria_vuelo_t *copia)
{
    taskENTER_CRITICAL(&candado);
    *copia = telemetria;
    taskEXIT_CRITICAL(&candado);
}

bool vuelo_esta_armado(void)
{
    taskENTER_CRITICAL(&candado);
    estado_vuelo_t e = telemetria.estado;
    taskEXIT_CRITICAL(&candado);
    return e == VUELO_ARMADO || e == VUELO_FAILSAFE;
}

/* ------------------------------------------------- lado del núcleo 1 */

bool vuelo_tomar_comando(comando_vuelo_t *cmd)
{
    if (!cola_comandos) return false;
    return xQueueReceive(cola_comandos, cmd, 0) == pdTRUE;
}

void vuelo_leer_entradas(entradas_enlace_t *e)
{
    int64_t ahora = esp_timer_get_time();
    taskENTER_CRITICAL(&candado);
    e->palancas = palancas;
    e->hay_palancas = hay_palancas;
    /* Sin ningún paquete desde el arranque cuenta como "el último fue al arrancar". */
    e->ms_sin_control = ms_desde(hay_palancas ? palancas_recibidas_us : 0, ahora);
    e->enlace_autorizado = enlace_autorizado;
    e->v_bateria = v_bateria;
    taskEXIT_CRITICAL(&candado);
}

void vuelo_escribir_telemetria(const telemetria_vuelo_t *t)
{
    taskENTER_CRITICAL(&candado);
    telemetria = *t;
    telemetria.v_bateria = v_bateria;   /* la escribe main.c; no se pisa con un valor viejo */
    taskEXIT_CRITICAL(&candado);
}
