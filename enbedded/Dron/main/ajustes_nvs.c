/*
 * ajustes_nvs — PID, tabla de empuje y Kalman guardados en la flash (NVS).
 * Interfaz: ajustes_nvs.h (coordinador). Implementa D-ENLACE.
 *
 * Por qué en NVS: las ganancias del PID se ajustan desde el panel en el banco
 * (plan 5.5) y la tabla de empuje se mide con báscula (plan 7.3-a). Si se
 * perdieran al apagar, habría que repetir horas de ajuste en cada vuelo.
 *
 * Formato de cada "blob" guardado:   [ cabecera | datos ]
 *   cabecera.formato = AJUSTES_FORMATO: sube si cambia el significado de los datos.
 *   cabecera.tam     = sizeof(datos):   cambia solo si contratos.h cambia un tipo
 *                                       (p. ej. otro número de ejes o de puntos).
 * Al leer, si no coincide alguno de los dos, o los números no son válidos, se
 * usan los valores POR DEFECTO de contratos.h. Así un firmware nuevo nunca
 * interpreta bytes de uno viejo como ganancias (podrían salir ganancias enormes).
 * No hace falta un CRC propio: NVS ya guarda un CRC32 de cada entrada y la
 * descarta si la flash se corrompió.
 *
 * Hilos: las funciones de NVS de ESP-IDF son seguras entre tareas. Cada llamada
 * abre y cierra el espacio de nombres (es rápido y evita un handle compartido).
 * OJO, tiempo real: mientras se escribe o se borra la flash, ESP-IDF apaga la
 * caché de la flash en LOS DOS núcleos; el lazo de 1 kHz (núcleo 1, código en
 * flash) se queda congelado esos ms (borrar un sector puede tardar decenas de
 * ms, más que LAZO_ATRASO_MAX_MS). Por eso enlace_api.c NUNCA llama a las
 * funciones ajustes_guardar_*() con el dron armado: si llega un PID armado, lo
 * aplica al momento y lo guarda al desarmar.
 */
#include "ajustes_nvs.h"

#include <math.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "pid.h"
#include "mezclador.h"
#include "actitud.h"

static const char *TAG = "ajustes";

#define AJUSTES_ESPACIO     "ajustes"   /* espacio de nombres NVS (máx. 15 caracteres) */
#define CLAVE_PID           "pid"
#define CLAVE_EMPUJE        "empuje"
#define CLAVE_KALMAN        "kalman"
#define AJUSTES_FORMATO     1u

typedef struct {
    uint16_t formato;
    uint16_t tam;
} cabecera_t;

typedef struct {
    cabecera_t cab;
    ganancias_pid_t g[NUM_EJES_PID];
} blob_pid_t;

/* Solo los gramos: "valida" NO se guarda, se recalcula al leer con
 * tabla_empuje_es_valida() (no se confía en una bandera escrita antes). */
typedef struct {
    cabecera_t cab;
    float gramos[NUM_MOTORES][EMPUJE_PUNTOS];
} blob_empuje_t;

typedef struct {
    cabecera_t cab;
    kalman_ajuste_t k;
} blob_kalman_t;

/* ------------------------------------------------------------------ comunes */

/* Lee el blob "clave" en "destino" SOLO si existe y mide exactamente "tam".
 * nvs_get_blob con un tamaño distinto daría ESP_ERR_NVS_INVALID_LENGTH o leería
 * a medias: por eso primero se pregunta el tamaño guardado. */
static bool leer_blob(const char *clave, void *destino, size_t tam)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(AJUSTES_ESPACIO, NVS_READONLY, &h);
    if (err != ESP_OK) {
        // ESP_ERR_NVS_NOT_FOUND = nunca se guardó nada (primer arranque): normal.
        if (err != ESP_ERR_NVS_NOT_FOUND) ESP_LOGW(TAG, "no se pudo abrir NVS: %s", esp_err_to_name(err));
        return false;
    }
    size_t guardado = 0;
    err = nvs_get_blob(h, clave, NULL, &guardado);
    if (err == ESP_OK && guardado == tam) {
        err = nvs_get_blob(h, clave, destino, &guardado);
    } else if (err == ESP_OK) {
        ESP_LOGW(TAG, "'%s' guardado con otro tamaño (%u B, se esperaban %u): se ignora", clave,
                 (unsigned)guardado, (unsigned)tam);
        err = ESP_ERR_NVS_INVALID_LENGTH;
    }
    nvs_close(h);
    return err == ESP_OK;
}

static esp_err_t guardar_blob(const char *clave, const void *datos, size_t tam)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(AJUSTES_ESPACIO, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, clave, datos, tam);
    // Sin nvs_commit los datos pueden quedarse en RAM y perderse al apagar.
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "no se pudo guardar '%s': %s", clave, esp_err_to_name(err));
    return err;
}

static bool cabecera_ok(const cabecera_t *c, size_t tam_datos, const char *clave)
{
    if (c->formato == AJUSTES_FORMATO && c->tam == tam_datos) return true;
    ESP_LOGW(TAG, "'%s' de un firmware anterior (formato %u, %u B): se usan los valores por defecto", clave,
             (unsigned)c->formato, (unsigned)c->tam);
    return false;
}

static cabecera_t cabecera(size_t tam_datos)
{
    return (cabecera_t){.formato = AJUSTES_FORMATO, .tam = (uint16_t)tam_datos};
}

/* ------------------------------------------------------------------ público */

esp_err_t ajustes_iniciar(void)
{
    // Abrir en escritura crea el espacio de nombres si no existe; así un fallo
    // de la partición NVS se ve aquí, al arrancar, y no al guardar en el banco.
    nvs_handle_t h;
    esp_err_t err = nvs_open(AJUSTES_ESPACIO, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_close(h);
    } else {
        ESP_LOGE(TAG, "NVS no disponible (%s): se usarán los valores por defecto", esp_err_to_name(err));
    }
    return err;
}

void ajustes_leer_pid(ganancias_pid_t g[NUM_EJES_PID])
{
    static const ganancias_pid_t defecto[NUM_EJES_PID] = PID_DEFECTO;
    blob_pid_t b;
    bool ok = leer_blob(CLAVE_PID, &b, sizeof(b)) && cabecera_ok(&b.cab, sizeof(b.g), CLAVE_PID);
    // Se validan TODAS las ganancias: un solo eje fuera de rango (p. ej. los
    // límites de contratos.h bajaron en un firmware nuevo) invalida el bloque
    // entero, porque mezclar ejes viejos y por defecto daría un ajuste raro.
    for (int i = 0; ok && i < NUM_EJES_PID; i++) {
        ok = isfinite(b.g[i].kp) && isfinite(b.g[i].ki) && isfinite(b.g[i].kd)
             && pid_ganancias_validas((eje_pid_t)i, b.g[i]);
        if (!ok) ESP_LOGW(TAG, "PID guardado fuera de rango (eje %d): se usan los valores por defecto", i);
    }
    memcpy(g, ok ? b.g : defecto, sizeof(defecto));
    ESP_LOGI(TAG, "PID %s", ok ? "leído de NVS" : "por defecto (contratos.h)");
}

esp_err_t ajustes_guardar_pid(const ganancias_pid_t g[NUM_EJES_PID])
{
    // Última defensa: nunca se escribe en flash algo que luego se rechazaría al leer.
    for (int i = 0; i < NUM_EJES_PID; i++) {
        if (!pid_ganancias_validas((eje_pid_t)i, g[i])) return ESP_ERR_INVALID_ARG;
    }
    blob_pid_t b = {.cab = cabecera(sizeof(b.g))};
    memcpy(b.g, g, sizeof(b.g));
    return guardar_blob(CLAVE_PID, &b, sizeof(b));
}

void ajustes_leer_empuje(tabla_empuje_t *t)
{
    blob_empuje_t b;
    memset(t, 0, sizeof(*t));   // valida = false: el mezclador usa el mapeo lineal
    if (!leer_blob(CLAVE_EMPUJE, &b, sizeof(b)) || !cabecera_ok(&b.cab, sizeof(b.gramos), CLAVE_EMPUJE)) {
        ESP_LOGI(TAG, "sin tabla de empuje guardada: mapeo lineal");
        return;
    }
    memcpy(t->gramos, b.gramos, sizeof(t->gramos));
    t->valida = true;   // tabla_empuje_es_valida() exige la bandera además de los números
    t->valida = tabla_empuje_es_valida(t);
    if (!t->valida) {
        ESP_LOGW(TAG, "tabla de empuje guardada no válida: mapeo lineal");
        memset(t, 0, sizeof(*t));
    } else {
        ESP_LOGI(TAG, "tabla de empuje leída de NVS (común %.0f g)", (double)tabla_empuje_comun_g(t));
    }
}

esp_err_t ajustes_guardar_empuje(const tabla_empuje_t *t)
{
    if (!tabla_empuje_es_valida(t)) return ESP_ERR_INVALID_ARG;
    blob_empuje_t b = {.cab = cabecera(sizeof(b.gramos))};
    memcpy(b.gramos, t->gramos, sizeof(b.gramos));
    return guardar_blob(CLAVE_EMPUJE, &b, sizeof(b));
}

/* Formato anterior a R6 (solo Q y R): se acepta y se completa con la adaptación de Kconfig. */
typedef struct {
    cabecera_t cab;
    float q_angulo, q_sesgo, r_medida;
} blob_kalman_v1_t;

void ajustes_leer_kalman(kalman_ajuste_t *k)
{
    static kalman_ajuste_t defecto = KALMAN_AJUSTE_DEFECTO;
    /* R6F-05: la confianza adaptativa por defecto sale de Kconfig (ajustable sin tocar código). */
    defecto.acel_tol_g = (float)CONFIG_DRON_KALMAN_ACEL_TOL_MG / 1000.0f;
    defecto.giro_ref_dps = (float)CONFIG_DRON_KALMAN_GIRO_REF_DDPS / 10.0f;
    blob_kalman_t b;
    /* R7F-10: rangos completos (incluida la adaptación) en kalman_ajuste_valido (actitud.c). */
    bool ok = leer_blob(CLAVE_KALMAN, &b, sizeof(b)) && cabecera_ok(&b.cab, sizeof(b.k), CLAVE_KALMAN)
              && kalman_ajuste_valido(&b.k);
    if (ok) {
        *k = b.k;
    } else {
        blob_kalman_v1_t v1;
        kalman_ajuste_t k1 = defecto;
        bool ok1 = leer_blob(CLAVE_KALMAN, &v1, sizeof(v1)) && cabecera_ok(&v1.cab, 3u * sizeof(float), CLAVE_KALMAN);
        if (ok1) {
            k1.q_angulo = v1.q_angulo;
            k1.q_sesgo = v1.q_sesgo;
            k1.r_medida = v1.r_medida;
            ok1 = kalman_ajuste_valido(&k1);
        }
        *k = ok1 ? k1 : defecto;
        ok = ok1;
    }
    ESP_LOGI(TAG, "Kalman %s (Q_ang %.4g, Q_sesgo %.4g, R %.4g, tol |f| %.3f g, giro ref %.1f dps)",
             ok ? "leído de NVS" : "por defecto", (double)k->q_angulo, (double)k->q_sesgo, (double)k->r_medida,
             (double)k->acel_tol_g, (double)k->giro_ref_dps);
}

/* R7F-10: ajustes_guardar_kalman no tenía llamador (el panel no manda Q/R): se quitó. El blob
 * "kalman" lo escribe quien ajuste el Kalman con un registro de vuelo (PROTOCOLO.md). */

/* ------------------------------------------------------------- credenciales
 * Auditoría R1 L5-07: con las contraseñas en Kconfig, cada .bin que se sube para OTA
 * las lleva en claro (y la API lo entrega a cualquier máquina registrada). En una
 * partición NVS propia ("cred") NO viajan en el .bin ni se borran con la de ajustes.
 * Sigue sin cifrar en la flash: cifrarla exige quemar eFuses (irreversible), ver
 * PROTOCOLO.md §6. Una tabla de particiones sin "cred" (placa aún sin reflashear por
 * USB, o firmware llegado por OTA) da ESP_ERR_NOT_FOUND: se usan los de Kconfig. */
#define CRED_PARTICION "cred"
#define CRED_ESPACIO   "cred"

/* Copia "clave" a destino solo si existe y cabe entera (nunca a medias). */
static int leer_texto_cred(nvs_handle_t h, const char *clave, char *destino, size_t tam)
{
    char tmp[96];
    size_t n = sizeof(tmp);
    if (nvs_get_str(h, clave, tmp, &n) != ESP_OK || n > tam) return 0;
    memcpy(destino, tmp, n);   // n incluye el '\0'
    return 1;
}

int ajustes_leer_credenciales(credenciales_t *c)
{
    esp_err_t err = nvs_flash_init_partition(CRED_PARTICION);
    if (err == ESP_ERR_NOT_FOUND) return 0;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "partición de credenciales ilegible (%s): se usan las de Kconfig", esp_err_to_name(err));
        return 0;
    }
    nvs_handle_t h;
    if (nvs_open_from_partition(CRED_PARTICION, CRED_ESPACIO, NVS_READONLY, &h) != ESP_OK) return 0;
    int n = 0;
    n += leer_texto_cred(h, "wifi_ssid", c->wifi_ssid, sizeof(c->wifi_ssid));
    n += leer_texto_cred(h, "wifi_pass", c->wifi_pass, sizeof(c->wifi_pass));
    n += leer_texto_cred(h, "wifi_ssid2", c->wifi_ssid2, sizeof(c->wifi_ssid2));
    n += leer_texto_cred(h, "wifi_pass2", c->wifi_pass2, sizeof(c->wifi_pass2));
    n += leer_texto_cred(h, "maq_pass", c->maquina_pass, sizeof(c->maquina_pass));
    nvs_close(h);
    return n;
}

/* R4F-06: contador de encendidos (u32 en NVS, +1 en cada llamada). 0 si NVS no está disponible.
 * Lo usa enlace_api para que estado_dron.arranque cambie SIEMPRE entre encendidos, aunque el
 * generador aleatorio repitiera (sin RF activa el del S3 es solo pseudoaleatorio). Se llama una
 * vez al arrancar (motores parados: escribir en flash no estorba al lazo). */
uint32_t ajustes_contar_arranque(void)
{
    nvs_handle_t h;
    if (nvs_open(AJUSTES_ESPACIO, NVS_READWRITE, &h) != ESP_OK) return 0;
    uint32_t n = 0;
    if (nvs_get_u32(h, "arranques", &n) != ESP_OK) n = 0;
    n++;
    if (n == 0) n = 1;
    esp_err_t err = nvs_set_u32(h, "arranques", n);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no se pudo contar el arranque: %s", esp_err_to_name(err));
        return 0;
    }
    return n;
}
