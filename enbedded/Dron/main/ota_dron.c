/*
 * ota_dron — copiado de Examples/Dron_telemetria_ws/main/ota_dron.c (probado en la
 * placa) + el candado de seguridad del plan 8: OTA SOLO con los motores parados.
 *
 * Por qué importa: instalar y reiniciar corta la señal de los 4 ESC de golpe. Con
 * hélices girando el dron caería; y aun en el banco, un reinicio a mitad de una
 * prueba deja los pines de los ESC flotando durante el arranque.
 *
 * Auditoría R1 (lote L5):
 *   - L5-03: solo versiones MAYORES que la instalada (reinstalar o bajar de versión
 *     exige poner el dron en modo banco antes del deploy), mismo project_name y, si
 *     se activa CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT, firma con la misma clave
 *     que la versión que corre (la verifica esp_https_ota_finish). PROTOCOLO.md §6.
 *   - L5-05: "motores activos" = armado O prueba de banco (enlace_api_motores_activos).
 *   - L5-11: el aviso al panel se arma con el JSON de enlace_api (sin desbordes).
 *   - L5-13: sin TLS no hay OTA (esp_https_ota rechaza http:// y todo iría en claro).
 *   - L5-15: la versión nueva se confirma con auth_ok Y salud de vuelo.
 *   - L3-09/L3-16 (aviso de integración): si la orden trae "sha256" (el de la API), se
 *     calcula el de los bytes escritos en la partición y debe coincidir ANTES de
 *     marcarla para arrancar; también el tamaño, si vino "size".
 */
#include "ota_dron.h"

#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "psa/crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "enlace_api.h"
#include "vuelo_estado.h"
#include "nucleos.h"

/* Núcleo y prioridad de las tareas de red: nucleos.h (núcleo 0 = sistema,
 * prioridad 2 = la más baja de las tareas propias). */

static const char *TAG = "ota";

#define OTA_TIEMPO_VERIFICAR_S 120   // sin auth_ok en este tiempo -> rollback
#define OTA_AVISO_CADA_PCT     10    // avance al panel cada 10 %
#define OTA_PILA               8192  // TLS + cliente HTTP
// Lo que el panel encoló justo antes (probar_motor, calibrar_esc) ya lo aplicó el
// núcleo 1 tras esto (vacía la cola cada <= 5 ms): se vuelve a mirar antes de escribir.
#define OTA_ESPERA_COLA_MS     6

#if CONFIG_DRON_API_TLS
#define CRT_BUNDLE esp_crt_bundle_attach
#define OTA_CON_TLS 1
#else
#define CRT_BUNDLE NULL
#define OTA_CON_TLS 0
#endif

typedef struct {
    char url[160];
    char version[32];
    int tam;
    bool permitir_no_mayor;   // dron en modo banco al pedirla: se puede reinstalar o bajar
    bool con_sha;             // la orden trajo "sha256"
    uint8_t sha[32];
} pedido_ota_t;

static volatile bool en_curso;
static esp_timer_handle_t temporizador_rollback;   // solo lo tocan main (arranque) y tarea_enlace
static volatile bool autorizado_visto;
static volatile bool sin_confirmar;   /* versión OTA en PENDING_VERIFY aún sin confirmar (R2F-05) */
static pedido_ota_t pedido;
static char detalle_error[112];

const char *ota_version_actual(void)
{
    return esp_app_get_description()->version;
}

bool ota_en_curso(void)
{
    return en_curso;
}

/* {"tipo":"ota","estado":...,"version":...,"porcentaje":N,"detalle":"..."} al panel. */
static void avisar(const char *estado, const char *version, int porcentaje, const char *detalle)
{
    char m[384];
    // -1 si no cabe: enlace_api_enviar lo registra y no envía nada (L5-11).
    enlace_api_enviar(m, enlace_armar_aviso_ota(m, sizeof(m), estado, version, ota_version_actual(), porcentaje,
                                                detalle));
}

/* ---------------------------------------------------------------------------
 *  Rollback
 * ------------------------------------------------------------------------- */

static void al_vencer_verificacion(void *arg)
{
    /* R2F-05: NUNCA reiniciar con motores activos (armado o banco): cortaría la señal de los
     * ESC en el aire. Se pospone de 5 en 5 s hasta que esté desarmado y quieto. (Además el
     * enlace no deja armar mientras la versión no está confirmada.) */
    if (enlace_api_motores_activos()) {
        ESP_LOGW(TAG, "rollback pendiente pero hay motores activos: se pospone 5 s");
        if (temporizador_rollback) esp_timer_start_once(temporizador_rollback, 5ULL * 1000000ULL);
        return;
    }
    ESP_LOGE(TAG, "la versión nueva no se conectó a la API en %d s: volviendo a la anterior",
             OTA_TIEMPO_VERIFICAR_S);
    esp_ota_mark_app_invalid_rollback_and_reboot();  // no regresa
}

void ota_revisar_arranque(void)
{
    const esp_partition_t *corriendo = esp_ota_get_running_partition();
    esp_ota_img_states_t estado;
    ESP_LOGI(TAG, "firmware %s en la partición %s", ota_version_actual(), corriendo->label);
#if CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT
    ESP_LOGI(TAG, "OTA con firma: solo se instalan .bin firmados con la clave de esta versión");
#else
    ESP_LOGW(TAG, "OTA SIN firma (CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT apagado): PROTOCOLO.md §6");
#endif
    if (esp_ota_get_state_partition(corriendo, &estado) != ESP_OK || estado != ESP_OTA_IMG_PENDING_VERIFY) {
        return;  // arranque normal (o flasheado por USB)
    }
    ESP_LOGW(TAG, "versión recién instalada por OTA: tiene %d s para conectarse a la API o se revierte",
             OTA_TIEMPO_VERIFICAR_S);
    const esp_timer_create_args_t args = {.callback = al_vencer_verificacion, .name = "ota_rollback"};
    if (esp_timer_create(&args, &temporizador_rollback) == ESP_OK) {
        sin_confirmar = true;
        esp_timer_start_once(temporizador_rollback, (uint64_t)OTA_TIEMPO_VERIFICAR_S * 1000000);
    }
}

bool ota_version_sin_confirmar(void)
{
    return sin_confirmar;
}

void ota_al_autorizar(void)
{
    autorizado_visto = true;
}

void ota_revisar_confirmacion(const telemetria_vuelo_t *t)
{
    static bool avisado;
    if (temporizador_rollback == NULL || !autorizado_visto) return;
    if (!enlace_salud_para_confirmar_ota(t)) {
        // Llega a la API pero aún no vuela (IMU calibrando ~2 s) o está rota: se espera.
        // Si no mejora antes de OTA_TIEMPO_VERIFICAR_S, el temporizador revierte.
        if (!avisado) {
            ESP_LOGW(TAG, "versión nueva conectada; falta salud de vuelo (IMU %s, %.0f Hz, ESC %s) para confirmarla",
                     t->imu_lista ? "lista" : "no lista", (double)t->lazo_hz, t->esc_ok ? "OK" : "FALLA");
            avisado = true;
        }
        return;
    }
    esp_timer_stop(temporizador_rollback);
    esp_timer_delete(temporizador_rollback);
    temporizador_rollback = NULL;
    sin_confirmar = false;
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
        ESP_LOGI(TAG, "versión %s confirmada: ya no hay rollback", ota_version_actual());
        avisar("confirmado", ota_version_actual(), -1, NULL);
    }
}

/* ---------------------------------------------------------------------------
 *  Descarga
 * ------------------------------------------------------------------------- */

// El token de máquina va en la cabecera: la API no entrega firmware sin él.
static esp_err_t poner_token(esp_http_client_handle_t http)
{
    static char copia[512];
    static char cabecera[sizeof(copia) + 16];
    enlace_api_copiar_token(copia, sizeof(copia));   // copia bajo candado (L5-08)
    snprintf(cabecera, sizeof(cabecera), "Bearer %s", copia);
    return esp_http_client_set_header(http, "Authorization", cabecera);
}

/* SHA-256 de los primeros "largo" bytes de la partición (lo que escribió la descarga). */
static bool sha256_particion(const esp_partition_t *p, size_t largo, uint8_t salida[32])
{
    static uint8_t bloque[4096];   // solo la tarea "ota"
    if (p == NULL || largo == 0 || largo > p->size || psa_crypto_init() != PSA_SUCCESS) return false;
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS) return false;
    bool ok = true;
    for (size_t hecho = 0; ok && hecho < largo;) {
        const size_t n = largo - hecho < sizeof(bloque) ? largo - hecho : sizeof(bloque);
        ok = esp_partition_read(p, hecho, bloque, n) == ESP_OK && psa_hash_update(&op, bloque, n) == PSA_SUCCESS;
        hecho += n;
    }
    size_t escrito = 0;
    if (ok) ok = psa_hash_finish(&op, salida, 32, &escrito) == PSA_SUCCESS && escrito == 32;
    if (!ok) psa_hash_abort(&op);
    return ok;
}

static void tarea_ota(void *arg)
{
    const char *error = NULL;
    esp_https_ota_handle_t ota = NULL;
    esp_http_client_config_t http = {
        .url = pedido.url,
        .crt_bundle_attach = CRT_BUNDLE,
        .timeout_ms = 15000,
        .keep_alive_enable = true,
        .buffer_size = 4096,
        .buffer_size_tx = 1024,   // la cabecera Authorization lleva el JWT (~200 B)
    };
    esp_https_ota_config_t cfg = {
        .http_config = &http,
        .http_client_init_cb = poner_token,
    };

    vTaskDelay(pdMS_TO_TICKS(OTA_ESPERA_COLA_MS));
    if (enlace_api_motores_activos()) {
        error = "motores activos (armado o prueba de banco)";
        goto fin;
    }
    ESP_LOGI(TAG, "descargando %s (versión %s, %d bytes)", pedido.url, pedido.version, pedido.tam);
    avisar("descargando", pedido.version, 0, NULL);

    if (esp_https_ota_begin(&cfg, &ota) != ESP_OK) {
        error = "no se pudo descargar (red, token o ruta)";
        goto fin;
    }

    // La cabecera de la imagen llega primero: se revisa ANTES de escribir todo.
    esp_app_desc_t nueva;
    if (esp_https_ota_get_img_desc(ota, &nueva) != ESP_OK) {
        error = "el archivo no es un firmware válido";
        goto fin;
    }
    if (strcmp(nueva.version, pedido.version) != 0) {
        error = "la versión del archivo no coincide con la anunciada";
        goto fin;
    }
    if (strcmp(nueva.project_name, esp_app_get_description()->project_name) != 0) {
        error = "el firmware es de otro proyecto";
        goto fin;
    }
    // L5-03: sin bajar de versión ni reinstalar la misma, salvo pedido en modo banco.
    int cmp = 0;
    if (!enlace_comparar_versiones(nueva.version, ota_version_actual(), &cmp)) {
        error = "version ilegible (se espera N.N.N)";
        goto fin;
    }
    if (cmp <= 0 && !pedido.permitir_no_mayor) {
        snprintf(detalle_error, sizeof(detalle_error),
                 "downgrade: %s no es mayor que la instalada %s (modo banco para forzar)", nueva.version,
                 ota_version_actual());
        error = detalle_error;
        goto fin;
    }
    if (cmp <= 0) ESP_LOGW(TAG, "modo banco: se instala %s sobre %s", nueva.version, ota_version_actual());

    int siguiente_aviso = OTA_AVISO_CADA_PCT;
    esp_err_t err;
    while ((err = esp_https_ota_perform(ota)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        // Si los motores arrancaron mientras descargaba (el enlace ya rechaza
        // armar/probar_motor/calibrar_esc con OTA en curso, pero lo decide el
        // núcleo 1), se aborta: nada de escribir flash con motores activos.
        if (enlace_api_motores_activos()) {
            error = vuelo_esta_armado() ? "armado" : "prueba de banco en marcha";
            goto fin;
        }
        int total = esp_https_ota_get_image_size(ota);
        if (total <= 0) total = pedido.tam;
        int pct = total > 0 ? (int)(100LL * esp_https_ota_get_image_len_read(ota) / total) : 0;
        if (pct >= siguiente_aviso) {
            avisar("descargando", pedido.version, pct, NULL);
            siguiente_aviso = pct - pct % OTA_AVISO_CADA_PCT + OTA_AVISO_CADA_PCT;
        }
    }
    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(ota)) {
        error = "la descarga se cortó";
        goto fin;
    }
    const int leidos = esp_https_ota_get_image_len_read(ota);
    if (pedido.tam > 0 && leidos != pedido.tam) {
        error = "el tamaño descargado no coincide con el anunciado";
        goto fin;
    }
    if (pedido.con_sha) {
        // Antes de finish: si no coincide, la partición nunca queda marcada para arrancar.
        uint8_t calculado[32];
        if (!sha256_particion(esp_ota_get_next_update_partition(NULL), (size_t)leidos, calculado)) {
            error = "no se pudo calcular el sha256";
            goto fin;
        }
        if (memcmp(calculado, pedido.sha, sizeof(calculado)) != 0) {
            error = "sha256 no coincide con el de la API";
            goto fin;
        }
        ESP_LOGI(TAG, "sha256 verificado (%d bytes)", leidos);
    }
    // finish valida la imagen completa (checksum + SHA-256 interno) y la marca
    // como la que arrancará la próxima vez.
    err = esp_https_ota_finish(ota);
    ota = NULL;
    if (err != ESP_OK) {
#if CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT
        error = err == ESP_ERR_OTA_VALIDATE_FAILED ? "imagen dañada o sin firma válida" : "no se pudo instalar";
#else
        error = err == ESP_ERR_OTA_VALIDATE_FAILED ? "la imagen llegó dañada" : "no se pudo instalar";
#endif
        goto fin;
    }

    // La imagen ya quedó marcada para el próximo arranque. Si en este instante
    // el dron está armado, NO se reinicia: se espera a que lo desarmen (el
    // reinicio apagaría los ESC en el aire). La versión nueva entra al desarmar.
    if (enlace_api_motores_activos()) {
        ESP_LOGW(TAG, "versión %s instalada; motores activos: reinicio al pararlos", pedido.version);
        avisar("instalado", pedido.version, 100, "reinicio al desarmar / fin del banco");
        while (enlace_api_motores_activos()) vTaskDelay(pdMS_TO_TICKS(500));
    }
    ESP_LOGI(TAG, "versión %s instalada: reiniciando", pedido.version);
    avisar("instalado", pedido.version, 100, "reiniciando");
    vTaskDelay(pdMS_TO_TICKS(1500));  // que el aviso alcance a salir por el WebSocket
    esp_restart();

fin:
    if (ota) esp_https_ota_abort(ota);
    ESP_LOGE(TAG, "OTA fallida: %s", error);
    avisar("error", pedido.version, -1, error);
    en_curso = false;
    vTaskDelete(NULL);
}

bool ota_iniciar(const char *ruta, const char *version, int tam, const char *sha256_hex)
{
    if (!OTA_CON_TLS) {
        avisar("error", version, -1, "la OTA exige TLS (DRON_API_TLS): sin TLS token y firmware irian en claro");
        return false;
    }
    // Plan 8 + L5-05: SOLO con los motores parados (ni armado ni prueba de banco).
    if (vuelo_esta_armado()) {
        ESP_LOGW(TAG, "OTA rechazada: el dron está armado");
        avisar("error", version, -1, "armado");
        return false;
    }
    if (enlace_api_motores_activos()) {
        ESP_LOGW(TAG, "OTA rechazada: prueba de banco en marcha");
        avisar("error", version, -1, "prueba de banco en marcha");
        return false;
    }
    if (en_curso) {
        avisar("error", version, -1, "ya hay una actualización en curso");
        return false;
    }
    // Solo rutas de la propia API: un comando no puede mandar al dron a otro servidor.
    if (strncmp(ruta, "/ota/firmware/", 14) != 0 || version[0] == '\0') {
        avisar("error", version, -1, "pedido de OTA inválido");
        return false;
    }
    pedido.con_sha = sha256_hex != NULL;
    if (pedido.con_sha && !enlace_hex_a_sha256(sha256_hex, pedido.sha)) {
        avisar("error", version, -1, "sha256 invalido (64 cifras hex)");
        return false;
    }
    if (enlace_api_url(pedido.url, sizeof(pedido.url), ruta) < 0) return false;
    strlcpy(pedido.version, version, sizeof(pedido.version));
    pedido.tam = tam;
    telemetria_vuelo_t t;
    vuelo_leer_telemetria(&t);
    pedido.permitir_no_mayor = t.modo == MODO_BANCO;   // "bandera de banco" (L5-03)
    en_curso = true;
    // Núcleo 0 y prioridad baja: el lazo de 1 kHz (núcleo 1) no se entera.
    if (xTaskCreatePinnedToCore(tarea_ota, "ota", OTA_PILA, NULL, PRIORIDAD_ENLACE, NULL, NUCLEO_SISTEMA) != pdPASS) {
        en_curso = false;
        avisar("error", version, -1, "sin memoria para la tarea OTA");
        return false;
    }
    return true;
}
