/*
 * enlace_api — WiFi + token + WebSocket con la API SAMATI (dron v1 mejorado).
 *
 * Basado en Examples/Dron_telemetria_ws/main/enlace_api.c (probado en la placa):
 * dos redes WiFi, token de máquina, reconexión sola, vigilante de 60 s, TLS y
 * todo en el núcleo 0 con prioridad baja. Lo nuevo (plan 5.5, 5.8-5.10, 8):
 *   - todas las acciones de PROTOCOLO.md §3 -> comando_vuelo_t (vuelo_estado.h);
 *   - palancas "control/movimiento" -> vuelo_publicar_palancas() (failsafe 5.8);
 *   - vuelo_publicar_enlace(): true con auth_ok, false al perder el WebSocket;
 *   - PID y tabla de empuje: validar, aplicar, guardar en NVS, responder;
 *   - telemetría 10 Hz con la forma de PROTOCOLO.md §2.2 y estado_dron al cambiar.
 *
 * Archivo en DOS partes:
 *   1. Funciones PURAS (lector de JSON, parseo de pid/tabla/ejes/comandos y armado
 *      de los mensajes de salida). Solo C estándar + contratos: se prueban en la
 *      PC con gcc (test_pc_enlace/), que compila este archivo con
 *      -DENLACE_API_PRUEBA_PC y así se salta la parte 2.
 *   2. La parte con ESP-IDF (HTTP, WebSocket, tareas).
 */
#include "enlace_api.h"

#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "contratos.h"
#include "geocerca.h"
#include "mezclador.h"
#include "pid.h"
#include "sensores.h"
#include "vuelo_estado.h"

/* ===========================================================================
 *  PARTE 1 — funciones puras
 * ======================================================================== */

/* PROTOCOLO.md §5: mensajes entrantes de hasta 4096 B (antes 1024). iniciar_mision con 50 waypoints
 * mide ~3.9 KB (docs/mapa/contratos_mapa.md §7.4) y se declara en estado_dron.max_mensaje. El
 * cliente WebSocket los entrega en trozos de buffer_size (TAM_TELEMETRIA) que recibir_trozo junta. */
#define TAM_MENSAJE_MAX     4096
#define TAM_TELEMETRIA      2304    /* PROTOCOLO.md §2.2: ~1.2 KB real con GPS+baro+LiDAR+geocerca; peor caso con FLT_MAX 2231 B */
#define TAM_ESTADO_DRON     1024    /* R3F-09: peor caso ~640 B (antes el búfer era 640) */
#define EMPUJE_GRAMOS_MAX   5000.0f /* mismo tope que valida la API (PROTOCOLO.md §4) */
#define JSON_PROFUNDIDAD    8       /* anidación máxima aceptada (los mensajes reales usan 3) */

static const char *const nombres_ejes_pid[NUM_EJES_PID] = NOMBRES_EJES_PID;
static const char *const nombres_estado[] = NOMBRES_ESTADO_VUELO;
static const char *const nombres_modo[] = NOMBRES_MODO;

/* ---------------------------------------------------------------------------
 *  Lector de JSON mínimo, sin memoria dinámica.
 *
 *  Por qué no el "strstr" del ejemplo: buscaba la clave en TODO el texto, así que
 *  en {"action":"pid","pid":{...}} el primer "pid" que encontraba era el VALOR de
 *  "action", y con objetos anidados ("pid" > "alabeo" > "kp") o con la misión
 *  (que trae otro "tipo" dentro) leía el campo equivocado. Aquí se recorre la
 *  estructura de verdad: se buscan claves solo en el nivel del objeto pedido y se
 *  saltan completos los valores anidados.
 *
 *  Por qué no cJSON: en ESP-IDF 6 ya no viene en el framework (habría que bajar
 *  espressif/cjson), reserva memoria con malloc en cada mensaje (10 por segundo,
 *  fragmenta el heap) y los mensajes del panel son pocos y conocidos. Este lector
 *  trabaja sobre el texto recibido, sin copiarlo, y se prueba entero en la PC.
 *
 *  Un "trozo" es un pedazo del texto [ini, fin) que contiene UN valor JSON.
 *  No se decodifican escapes (\" \n \u...): ningún campo que lee el dron los usa;
 *  un texto con '\' se rechaza en json_texto().
 * ------------------------------------------------------------------------- */

typedef struct {
    const char *ini;
    const char *fin;
} json_trozo_t;

static const char *json_espacios(const char *p, const char *fin)
{
    while (p < fin && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

/* p apunta a la comilla de apertura. Devuelve el puntero DESPUÉS de la de cierre, o NULL. */
static const char *json_fin_texto(const char *p, const char *fin)
{
    for (p++; p < fin; p++) {
        if (*p == '\\') {
            if (p + 1 >= fin) return NULL;
            p++;                                    // salta el carácter escapado (incluye \")
        } else if (*p == '"') {
            return p + 1;
        } else if ((unsigned char)*p < 0x20) {
            return NULL;                            // JSON no permite controles sin escapar
        }
    }
    return NULL;
}

/* Devuelve el puntero justo después del valor que empieza en p (sin espacios), o NULL si
 * el JSON está mal formado. Recursivo, con tope de profundidad (la pila es finita). */
static const char *json_fin_valor(const char *p, const char *fin, int profundidad)
{
    if (p >= fin || profundidad > JSON_PROFUNDIDAD) return NULL;
    if (*p == '"') return json_fin_texto(p, fin);
    if (*p == '{' || *p == '[') {
        const bool objeto = *p == '{';
        const char cierre = objeto ? '}' : ']';
        p = json_espacios(p + 1, fin);
        if (p < fin && *p == cierre) return p + 1;  // {} o []
        for (;;) {
            if (objeto) {
                if (p >= fin || *p != '"') return NULL;
                p = json_fin_texto(p, fin);
                if (p == NULL) return NULL;
                p = json_espacios(p, fin);
                if (p >= fin || *p != ':') return NULL;
                p = json_espacios(p + 1, fin);
            }
            p = json_fin_valor(p, fin, profundidad + 1);
            if (p == NULL) return NULL;
            p = json_espacios(p, fin);
            if (p >= fin) return NULL;
            if (*p == cierre) return p + 1;
            if (*p != ',') return NULL;
            p = json_espacios(p + 1, fin);
        }
    }
    // Número, true, false o null: se toma la palabra entera y se revisa después
    // (json_numero) o se compara (json_bool). Una palabra vacía es un error.
    const char *ini = p;
    while (p < fin && ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')
                       || *p == '-' || *p == '+' || *p == '.')) {
        p++;
    }
    return p > ini ? p : NULL;
}

/* El texto completo es UN objeto JSON bien formado (solo espacios alrededor). */
static bool json_objeto_completo(const char *texto, size_t largo, json_trozo_t *obj)
{
    const char *fin = texto + largo;
    const char *p = json_espacios(texto, fin);
    if (p >= fin || *p != '{') return false;
    const char *f = json_fin_valor(p, fin, 0);
    if (f == NULL || json_espacios(f, fin) != fin) return false;
    obj->ini = p;
    obj->fin = f;
    return true;
}

static bool json_es_objeto(json_trozo_t v) { return v.ini < v.fin && *v.ini == '{'; }
static bool json_es_arreglo(json_trozo_t v) { return v.ini < v.fin && *v.ini == '['; }

/* Busca "clave" SOLO en el primer nivel del objeto "obj" (ya validado). */
static bool json_miembro(json_trozo_t obj, const char *clave, json_trozo_t *valor)
{
    if (!json_es_objeto(obj)) return false;
    const size_t largo_clave = strlen(clave);
    const char *p = json_espacios(obj.ini + 1, obj.fin);
    while (p < obj.fin && *p == '"') {
        const char *fin_clave = json_fin_texto(p, obj.fin);
        if (fin_clave == NULL) return false;
        // Entre comillas: [p + 1, fin_clave - 1)
        const bool coincide = (size_t)(fin_clave - 1 - (p + 1)) == largo_clave
                              && memcmp(p + 1, clave, largo_clave) == 0;
        p = json_espacios(fin_clave, obj.fin);
        if (p >= obj.fin || *p != ':') return false;
        p = json_espacios(p + 1, obj.fin);
        const char *fin_v = json_fin_valor(p, obj.fin, 1);
        if (fin_v == NULL) return false;
        if (coincide) {
            valor->ini = p;
            valor->fin = fin_v;
            return true;
        }
        p = json_espacios(fin_v, obj.fin);
        if (p < obj.fin && *p == ',') p = json_espacios(p + 1, obj.fin);
    }
    return false;
}

/* Elementos de un arreglo. Devuelve cuántos hay (hasta "max"), o -1 si hay más de "max"
 * o está mal formado. */
static int json_elementos(json_trozo_t arr, json_trozo_t *elementos, int max)
{
    if (!json_es_arreglo(arr)) return -1;
    int n = 0;
    const char *p = json_espacios(arr.ini + 1, arr.fin);
    while (p < arr.fin && *p != ']') {
        const char *fin_v = json_fin_valor(p, arr.fin, 1);
        if (fin_v == NULL || n >= max) return -1;
        elementos[n].ini = p;
        elementos[n].fin = fin_v;
        n++;
        p = json_espacios(fin_v, arr.fin);
        if (p < arr.fin && *p == ',') p = json_espacios(p + 1, arr.fin);
    }
    return n;
}

/* Gramática de un número JSON (RFC 8259):  -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?
 * Auditoría R1 L5-12: strtof/strtol solos aceptan además "0x1p-1", "0X0", "inf", "nan",
 * "007", "1." o ".5". Hoy la API re-serializa con json.dumps y no llegan, pero el dron
 * no debe depender de eso. solo_entero = sin parte decimal ni exponente. */
static bool es_digito(char c) { return c >= '0' && c <= '9'; }

static bool json_gramatica_numero(const char *p, const char *fin, bool solo_entero)
{
    if (p < fin && *p == '-') p++;
    if (p >= fin) return false;
    if (*p == '0') {
        p++;                                        // un 0 inicial no lleva más cifras detrás
    } else if (*p >= '1' && *p <= '9') {
        while (p < fin && es_digito(*p)) p++;
    } else {
        return false;
    }
    if (p < fin && *p == '.') {
        if (solo_entero) return false;
        const char *cifras = ++p;
        while (p < fin && es_digito(*p)) p++;
        if (p == cifras) return false;              // "1." no es JSON
    }
    if (p < fin && (*p == 'e' || *p == 'E')) {
        if (solo_entero) return false;
        p++;
        if (p < fin && (*p == '+' || *p == '-')) p++;
        const char *cifras = p;
        while (p < fin && es_digito(*p)) p++;
        if (p == cifras) return false;              // "1e" no es JSON
    }
    return p == fin;
}

/* Número JSON finito. Se copia a un búfer corto porque strtof necesita '\0' y así
 * no lee más allá del trozo. "true", "null", "1e999" (infinito), "nan" o "0x1p-1" -> false. */
static bool json_numero(json_trozo_t v, float *salida)
{
    const size_t largo = (size_t)(v.fin - v.ini);
    char buf[32];
    if (largo == 0 || largo >= sizeof(buf)) return false;
    if (!json_gramatica_numero(v.ini, v.fin, false)) return false;
    memcpy(buf, v.ini, largo);
    buf[largo] = '\0';
    char *fin = NULL;
    const float x = strtof(buf, &fin);
    if (fin != buf + largo || !isfinite(x)) return false;
    *salida = x;
    return true;
}

/* Entero JSON (sin punto ni exponente: "motor": 1.5 no es un motor). */
static bool json_entero(json_trozo_t v, long *salida)
{
    const size_t largo = (size_t)(v.fin - v.ini);
    char buf[24];
    if (largo == 0 || largo >= sizeof(buf)) return false;
    if (!json_gramatica_numero(v.ini, v.fin, true)) return false;
    memcpy(buf, v.ini, largo);
    buf[largo] = '\0';
    char *fin = NULL;
    const long x = strtol(buf, &fin, 10);
    if (fin != buf + largo) return false;
    *salida = x;
    return true;
}

/* Texto JSON sin escapes que cabe en "salida" (con su '\0'). */
static bool json_texto(json_trozo_t v, char *salida, size_t tam)
{
    if (v.fin - v.ini < 2 || *v.ini != '"' || v.fin[-1] != '"') return false;
    const size_t largo = (size_t)(v.fin - v.ini) - 2;
    if (largo + 1 > tam || memchr(v.ini + 1, '\\', largo) != NULL) return false;
    memcpy(salida, v.ini + 1, largo);
    salida[largo] = '\0';
    return true;
}

/* Atajos: campo de primer nivel del objeto. */
static bool json_campo_texto(json_trozo_t obj, const char *clave, char *salida, size_t tam)
{
    json_trozo_t v;
    return json_miembro(obj, clave, &v) && json_texto(v, salida, tam);
}

static bool json_campo_entero(json_trozo_t obj, const char *clave, long *salida)
{
    json_trozo_t v;
    return json_miembro(obj, clave, &v) && json_entero(v, salida);
}

/* true solo si la clave existe y vale exactamente true (no "true", ni 1). */
static bool json_campo_verdadero(json_trozo_t obj, const char *clave)
{
    json_trozo_t v;
    return json_miembro(obj, clave, &v) && (size_t)(v.fin - v.ini) == 4 && memcmp(v.ini, "true", 4) == 0;
}

/* ---------------------------------------------------------------------------
 *  Parseo de lo que manda el panel
 * ------------------------------------------------------------------------- */

static float limitar(float x, float min, float max)
{
    return x < min ? min : (x > max ? max : x);
}

/* {"potencia","guinada","cabeceo","alabeo"} en -1..1 -> palancas_t (sin t_ms).
 * Un eje que falta vale 0: lo más seguro (0 en actitud = nivelar; 0 en potencia
 * = no mover el acelerador). Un eje que NO es número invalida el paquete entero:
 * mejor ignorarlo y que el failsafe cuente desde el último bueno. */
static bool parsear_palancas(json_trozo_t ejes, palancas_t *p)
{
    if (!json_es_objeto(ejes)) return false;
    const char *const nombres[4] = {"potencia", "alabeo", "cabeceo", "guinada"};
    float valores[4] = {0};
    for (int i = 0; i < 4; i++) {
        json_trozo_t v;
        if (json_miembro(ejes, nombres[i], &v)) {
            if (!json_numero(v, &valores[i])) return false;
            valores[i] = limitar(valores[i], -1.0f, 1.0f);
        }
    }
    p->potencia = valores[0];
    p->alabeo = valores[1];
    p->cabeceo = valores[2];
    p->guinada = valores[3];
    return true;
}

/* "pid":{eje:{kp,ki,kd}, ...} mezclado con las ganancias actuales.
 *  - salida = actuales y encima lo que trae el JSON: un eje (o una k) que no viene
 *    se conserva. Así el panel puede mandar solo "alabeo" sin borrar lo demás.
 *  - Ejes que el firmware no entiende ("altitud") se ignoran (contratos.h).
 *  - Si UNA ganancia es inválida, devuelve false con el motivo en "error" y el
 *    llamador no aplica NADA (PROTOCOLO.md §2.3): medio PID nuevo es peor que ninguno. */
static bool parsear_pid(json_trozo_t pid, const ganancias_pid_t actuales[NUM_EJES_PID],
                        ganancias_pid_t salida[NUM_EJES_PID], char *error, size_t tam_error)
{
    memcpy(salida, actuales, sizeof(ganancias_pid_t) * NUM_EJES_PID);
    if (!json_es_objeto(pid)) {
        snprintf(error, tam_error, "pid no es un objeto");
        return false;
    }
    int conocidos = 0;
    for (int i = 0; i < NUM_EJES_PID; i++) {
        json_trozo_t eje;
        if (!json_miembro(pid, nombres_ejes_pid[i], &eje)) continue;
        if (!json_es_objeto(eje)) {
            snprintf(error, tam_error, "%s no es un objeto {kp,ki,kd}", nombres_ejes_pid[i]);
            return false;
        }
        const char *const ks[3] = {"kp", "ki", "kd"};
        float *destinos[3] = {&salida[i].kp, &salida[i].ki, &salida[i].kd};
        for (int k = 0; k < 3; k++) {
            json_trozo_t v;
            if (json_miembro(eje, ks[k], &v) && !json_numero(v, destinos[k])) {
                snprintf(error, tam_error, "%s.%s no es un número", nombres_ejes_pid[i], ks[k]);
                return false;
            }
        }
        conocidos++;
    }
    if (conocidos == 0) {
        snprintf(error, tam_error, "ningún eje conocido (alabeo, cabeceo, guinada, nivel_alabeo, nivel_cabeceo)");
        return false;
    }
    for (int i = 0; i < NUM_EJES_PID; i++) {
        if (!pid_ganancias_validas((eje_pid_t)i, salida[i])) {
            if (i >= PID_NIVEL_ALABEO) {
                snprintf(error, tam_error, "%s fuera de rango (solo kp, 0..%.0f; ki y kd = 0)", nombres_ejes_pid[i],
                         (double)PID_NIVEL_KP_MAX);
            } else {
                snprintf(error, tam_error, "%s fuera de rango (kp 0..%.1f, ki 0..%.1f, kd 0..%.2f)",
                         nombres_ejes_pid[i], (double)PID_KP_MAX, (double)PID_KI_MAX, (double)PID_KD_MAX);
            }
            return false;
        }
    }
    return true;
}

/* "tabla_empuje":[[8 gramos M1],[M2],[M3],[M4]] en los puntos EMPUJE_US_TABLA.
 * Forma exacta (4 x 8), cada número finito en [0, EMPUJE_GRAMOS_MAX] y, además,
 * lo que exige el mezclador (tabla_empuje_es_valida: crecientes y último > 0). */
static bool parsear_tabla(json_trozo_t v, tabla_empuje_t *t, char *error, size_t tam_error)
{
    memset(t, 0, sizeof(*t));
    json_trozo_t filas[NUM_MOTORES];
    if (json_elementos(v, filas, NUM_MOTORES) != NUM_MOTORES) {
        snprintf(error, tam_error, "tabla_empuje debe ser una lista de %d listas", NUM_MOTORES);
        return false;
    }
    for (int m = 0; m < NUM_MOTORES; m++) {
        json_trozo_t celdas[EMPUJE_PUNTOS];
        if (json_elementos(filas[m], celdas, EMPUJE_PUNTOS) != EMPUJE_PUNTOS) {
            snprintf(error, tam_error, "M%d: se esperaban %d números (1100..1800 us)", m + 1, EMPUJE_PUNTOS);
            return false;
        }
        for (int k = 0; k < EMPUJE_PUNTOS; k++) {
            float g;
            if (!json_numero(celdas[k], &g) || g < 0.0f || g > EMPUJE_GRAMOS_MAX) {
                snprintf(error, tam_error, "M%d punto %d: gramos fuera de 0..%.0f", m + 1, k + 1,
                         (double)EMPUJE_GRAMOS_MAX);
                return false;
            }
            t->gramos[m][k] = g;
        }
    }
    // tabla_empuje_es_valida() también exige la bandera "valida" (así una tabla a
    // ceros nunca pasa por buena): se levanta y se deja que la regla decida.
    t->valida = true;
    t->valida = tabla_empuje_es_valida(t);
    if (!t->valida) {
        // Para decir QUÉ motor falla sin repetir la regla del mezclador: se prueba
        // una tabla con las 4 filas iguales a la del motor m.
        int malo = 0;
        for (int m = 0; m < NUM_MOTORES && malo == 0; m++) {
            tabla_empuje_t prueba = {.valida = true};
            for (int j = 0; j < NUM_MOTORES; j++) memcpy(prueba.gramos[j], t->gramos[m], sizeof(prueba.gramos[j]));
            if (!tabla_empuje_es_valida(&prueba)) malo = m + 1;
        }
        if (malo) {
            snprintf(error, tam_error, "M%d: los gramos deben crecer en cada punto y el último ser > 0", malo);
        } else {
            snprintf(error, tam_error, "la tabla no es válida para el mezclador");
        }
        return false;
    }
    return true;
}

/* Acciones que solo pasan un comando al núcleo 1 (sin respuesta propia: el
 * resultado se ve en estado_dron/telemetría, con "motivo" si el núcleo 1 lo rechaza).
 * Devuelve 1 = comando listo, 0 = no es una de estas acciones, -1 = campos inválidos. */
static int parsear_comando_vuelo(json_trozo_t msg, const char *accion, comando_vuelo_t *cmd, char *error,
                                 size_t tam_error)
{
    memset(cmd, 0, sizeof(*cmd));
    if (strcmp(accion, "armar") == 0) {
        cmd->tipo = CMD_ARMAR;
    } else if (strcmp(accion, "desarmar") == 0) {
        cmd->tipo = CMD_DESARMAR;
    } else if (strcmp(accion, "paro_emergencia") == 0) {
        cmd->tipo = CMD_PARO;
    } else if (strcmp(accion, "modo") == 0) {
        char modo[16];
        cmd->tipo = CMD_MODO;
        if (!json_campo_texto(msg, "modo", modo, sizeof(modo))) {
            snprintf(error, tam_error, "modo: falta \"modo\"");
            return -1;
        }
        if (strcmp(modo, nombres_modo[MODO_VUELO]) == 0) {
            cmd->dato.modo = MODO_VUELO;
        } else if (strcmp(modo, nombres_modo[MODO_BANCO]) == 0) {
            cmd->dato.modo = MODO_BANCO;
        } else {
            snprintf(error, tam_error, "modo desconocido (vuelo o banco)");
            return -1;
        }
    } else if (strcmp(accion, "probar_motor") == 0) {
        long motor, us;
        cmd->tipo = CMD_PROBAR_MOTOR;
        if (!json_campo_entero(msg, "motor", &motor) || motor < 1 || motor > NUM_MOTORES) {
            snprintf(error, tam_error, "probar_motor: motor debe ser 1..%d", NUM_MOTORES);
            return -1;
        }
        if (!json_campo_entero(msg, "us", &us) || us < (long)ESC_US_PARADO || us > (long)ESC_US_MAXIMO) {
            snprintf(error, tam_error, "probar_motor: us debe ser %u..%u", ESC_US_PARADO, ESC_US_MAXIMO);
            return -1;
        }
        // Motor 1..4 del panel = M1..M4 = índice 0..3 de contratos.h.
        cmd->dato.motor.indice = (uint8_t)(motor - 1);
        // BANCO_MOTOR_US_MAX (contratos.h) = ESC_US_MAXIMO desde 0.1.5: ya NO es un tope
        // "sin hélices" (se mide la tabla de empuje con hélices hasta 1800+). Este recorte y
        // el del núcleo 1 solo garantizan que nunca salga más de 2000 us (auditoría R1 L5-16).
        cmd->dato.motor.us = (uint16_t)(us > (long)BANCO_MOTOR_US_MAX ? (long)BANCO_MOTOR_US_MAX : us);
    } else if (strcmp(accion, "calibrar_esc") == 0) {
        char paso[8];
        cmd->tipo = CMD_CALIBRAR_ESC;
        if (!json_campo_texto(msg, "paso", paso, sizeof(paso))) {
            snprintf(error, tam_error, "calibrar_esc: falta \"paso\"");
            return -1;
        }
        if (strcmp(paso, "max") == 0) {
            // R3F-04: sin ADC de batería el núcleo 1 solo acepta "max" con esta confirmación.
            cmd->dato.calibrar = json_campo_verdadero(msg, "bateria_desconectada") ? CAL_MAX_CONFIRMADO : CAL_MAX;
        } else if (strcmp(paso, "min") == 0) {
            cmd->dato.calibrar = CAL_MIN;
        } else if (strcmp(paso, "fin") == 0) {
            cmd->dato.calibrar = CAL_FIN;
        } else {
            snprintf(error, tam_error, "calibrar_esc: paso debe ser max, min o fin");
            return -1;
        }
    } else {
        return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 *  Dueño de las palancas (revisión 1R, hallazgo 1; auditoría R1 L5-01 y L5-04)
 *
 *  Dos paneles abiertos sobre el mismo dron mandan palancas los dos (10 Hz, aunque
 *  estén en 0). Si se intercalan, los ceros del panel olvidado anulan al piloto y,
 *  peor, si el piloto se cae los paquetes del otro mantienen ms_sin_control < 300 ms
 *  y el failsafe NUNCA salta. Por eso:
 *    - el "from" del "armar" que el núcleo 1 ACEPTA queda como DUEÑO;
 *    - mientras el dron está armado (ARMADO o FAILSAFE) solo se publican las
 *      palancas con ese mismo "from"; las demás se tiran sin tocar el failsafe;
 *    - desarmado se aceptan de cualquiera (el núcleo 1 las necesita para la
 *      condición "potencia en 0" al armar).
 *  L5-04: el dueño ya NO se fija al encolar. El núcleo 1 vacía la cola cada pocos
 *  ms y, mientras, la telemetría sigue diciendo DESARMADO: si en ese hueco entraba
 *  el "armar" de otro panel, el dueño quedaba en el segundo aunque armara el
 *  primero. Ahora el "from" queda PENDIENTE y:
 *    - el primer vistazo con el dron armado lo convierte en dueño;
 *    - si pasan ARMAR_PENDIENTE_MS y sigue desarmado, el núcleo 1 lo rechazó (el
 *      motivo sale en estado_dron) y se olvida;
 *    - mientras hay uno pendiente, el "armar" de OTRO "from" se rechaza sin encolar.
 *  L5-01: un "armar" con el dron YA armado no se encola (el núcleo 1 lo daba por
 *  bueno y ponía el acelerador en 0 en pleno vuelo) ni cambia el dueño.
 *  "paro_emergencia" y "desarmar" se aceptan de cualquiera: cortar siempre debe ser posible.
 *  Mensaje sin "from" (o ilegible) = "" : solo coincide con un armar sin "from".
 *  Dos pestañas del MISMO usuario comparten "from": eso lo resuelve el panel.
 * ------------------------------------------------------------------------- */

#define TAM_FROM 64
/* El núcleo 1 atiende la cola al menos cada 5 ms (timeout de INT) y lo que queda
 * encolado durante la calibración del giro se descarta: 500 ms sobran. */
#define ARMAR_PENDIENTE_MS 500u

typedef struct {
    char from[TAM_FROM];        /* dueño vigente: el del último armar ACEPTADO */
    char pendiente[TAM_FROM];   /* from del armar encolado que el núcleo 1 aún no resuelve */
    bool hay_pendiente;
    uint32_t t_pendiente_ms;
} dueno_palancas_t;

typedef enum {
    ARMAR_ENCOLAR = 0,      /* se manda al núcleo 1 */
    ARMAR_YA_ARMADO,        /* ya armado: no se encola (L5-01) */
    ARMAR_OTRO_PENDIENTE,   /* otro panel acaba de pedir armar (L5-04) */
} decision_armar_t;

/* El "from" del mensaje, o "" si falta, no es texto o no cabe. */
static void leer_from(json_trozo_t msg, char *from, size_t tam)
{
    if (!json_campo_texto(msg, "from", from, tam)) from[0] = '\0';
}

static void copiar_from(char destino[TAM_FROM], const char *from)
{
    strncpy(destino, from, TAM_FROM - 1);
    destino[TAM_FROM - 1] = '\0';
}

/* Resuelve el armar pendiente con lo que publica el núcleo 1. armado = ARMADO o FAILSAFE. */
static void dueno_resolver(dueno_palancas_t *d, bool armado, uint32_t ahora_ms)
{
    if (!d->hay_pendiente) return;
    if (armado) {
        copiar_from(d->from, d->pendiente);
        d->hay_pendiente = false;
    } else if ((uint32_t)(ahora_ms - d->t_pendiente_ms) > ARMAR_PENDIENTE_MS) {
        d->hay_pendiente = false;   // el núcleo 1 lo rechazó: el porqué va en "motivo"
    }
}

/* ¿Se encola este "armar"? (el llamador además mira OTA y NVS: rechazo_previo) */
static decision_armar_t dueno_pedir_armar(dueno_palancas_t *d, bool armado, const char *from, uint32_t ahora_ms)
{
    dueno_resolver(d, armado, ahora_ms);
    if (armado) return ARMAR_YA_ARMADO;
    if (d->hay_pendiente && strcmp(d->pendiente, from) != 0) return ARMAR_OTRO_PENDIENTE;
    return ARMAR_ENCOLAR;
}

/* Llamar SOLO si el "armar" sí entró en la cola. */
static void dueno_armar_encolado(dueno_palancas_t *d, const char *from, uint32_t ahora_ms)
{
    copiar_from(d->pendiente, from);
    d->hay_pendiente = true;
    d->t_pendiente_ms = ahora_ms;
}

/* ¿Se publican estas palancas? */
static bool palancas_del_dueno(dueno_palancas_t *d, bool armado, const char *from, uint32_t ahora_ms)
{
    dueno_resolver(d, armado, ahora_ms);
    return !armado || strcmp(d->from, from) == 0;
}

/* ---------------------------------------------------------------------------
 *  PID con el dron armado (auditoría R1 L5-02)
 *
 *  Desarmado: cualquier panel (la API ya exige el rol) dentro de los rangos de
 *  contratos.h (parsear_pid). Armado (ARMADO o FAILSAFE, o con un "armar" aún
 *  pendiente) solo si TODO esto se cumple:
 *    - estado ARMADO y modo "banco" (en modo vuelo o en FAILSAFE no se ajusta:
 *      se desarma, se ajusta y se vuelve a armar);
 *    - lo manda el DUEÑO de las palancas (el "from" que armó);
 *    - cada ganancia que cambia queda por debajo del tope "armado" de su eje
 *      (PID_TOPE_ARMADO) y, por comando, a lo más se duplica o baja a la mitad
 *      (de 0 puede subir hasta PID_PASO_DESDE_CERO; ki y kd pueden volver a 0).
 *  Topes armados (unidades de pid.h: los de velocidad en fracción de u por °/s,
 *  los de nivel en (°/s) por °). Por defecto: velocidad kp 0.002-0.003, nivel kp 3.
 *      eje                       kp      ki      kd
 *      alabeo/cabeceo/guinada    0.02    0.2     0.005    (10x el kp por defecto)
 *      nivel_alabeo/cabeceo      10      0       0
 *  contratos.h permite más (kp 5.0) porque desarmado se puede experimentar; con
 *  hélices girando un salto de x2500 era oscilación divergente y caída.
 * ------------------------------------------------------------------------- */

#define PID_FACTOR_SALTO_ARMADO 2.0f

static const ganancias_pid_t PID_TOPE_ARMADO[NUM_EJES_PID] = {
    [PID_VEL_ALABEO] = {.kp = 0.02f, .ki = 0.2f, .kd = 0.005f},
    [PID_VEL_CABECEO] = {.kp = 0.02f, .ki = 0.2f, .kd = 0.005f},
    [PID_VEL_GUINADA] = {.kp = 0.02f, .ki = 0.2f, .kd = 0.005f},
    [PID_NIVEL_ALABEO] = {.kp = 10.0f, .ki = 0.0f, .kd = 0.0f},
    [PID_NIVEL_CABECEO] = {.kp = 10.0f, .ki = 0.0f, .kd = 0.0f},
};

static const ganancias_pid_t PID_PASO_DESDE_CERO[NUM_EJES_PID] = {
    [PID_VEL_ALABEO] = {.kp = 0.001f, .ki = 0.01f, .kd = 0.0005f},
    [PID_VEL_CABECEO] = {.kp = 0.001f, .ki = 0.01f, .kd = 0.0005f},
    [PID_VEL_GUINADA] = {.kp = 0.001f, .ki = 0.01f, .kd = 0.0005f},
    [PID_NIVEL_ALABEO] = {.kp = 0.5f, .ki = 0.0f, .kd = 0.0f},
    [PID_NIVEL_CABECEO] = {.kp = 0.5f, .ki = 0.0f, .kd = 0.0f},
};

/* k = 0 kp, 1 ki, 2 kd. */
static bool salto_pid_ok(int k, float actual, float nueva, float tope, float paso_cero)
{
    if (nueva == actual) return true;                 // lo que no cambia no se juzga
    if (nueva > tope) return false;
    if (k > 0 && nueva == 0.0f) return true;          // quitar la I o la D siempre se puede
    if (actual <= 0.0f) return nueva <= paso_cero;
    return nueva <= actual * PID_FACTOR_SALTO_ARMADO && nueva >= actual / PID_FACTOR_SALTO_ARMADO;
}

/* true = se puede aplicar "nuevas". false = el motivo queda en "error". */
static bool pid_permitido(const dueno_palancas_t *d, estado_vuelo_t estado, modo_t modo, const char *from,
                          const ganancias_pid_t actuales[NUM_EJES_PID], const ganancias_pid_t nuevas[NUM_EJES_PID],
                          char *error, size_t tam_error)
{
    const bool armado = estado == VUELO_ARMADO || estado == VUELO_FAILSAFE;
    if (!armado && !d->hay_pendiente) return true;
    if (estado != VUELO_ARMADO) {
        snprintf(error, tam_error, "%s", armado ? "en FAILSAFE no se cambia el PID" : "armando: reintenta en 1 s");
        return false;
    }
    if (modo != MODO_BANCO) {
        snprintf(error, tam_error, "armado solo en modo banco: desarma para ajustar el PID");
        return false;
    }
    if (strcmp(d->from, from) != 0) {
        snprintf(error, tam_error, "armado solo lo cambia el panel que armo (dueno de las palancas)");
        return false;
    }
    static const char *const ks[3] = {"kp", "ki", "kd"};
    for (int i = 0; i < NUM_EJES_PID; i++) {
        const float a[3] = {actuales[i].kp, actuales[i].ki, actuales[i].kd};
        const float n[3] = {nuevas[i].kp, nuevas[i].ki, nuevas[i].kd};
        const float tope[3] = {PID_TOPE_ARMADO[i].kp, PID_TOPE_ARMADO[i].ki, PID_TOPE_ARMADO[i].kd};
        const float cero[3] = {PID_PASO_DESDE_CERO[i].kp, PID_PASO_DESDE_CERO[i].ki, PID_PASO_DESDE_CERO[i].kd};
        for (int k = 0; k < 3; k++) {
            if (!salto_pid_ok(k, a[k], n[k], tope[k], cero[k])) {
                snprintf(error, tam_error, "%s.%s armado: max x2 o /2 por paso (de 0 hasta %g), tope %g",
                         nombres_ejes_pid[i], ks[k], (double)cero[k], (double)tope[k]);
                return false;
            }
        }
    }
    return true;
}

/* ---------------------------------------------------------------------------
 *  Comandos que se miran ANTES de encolarlos (auditoría R1 L5-01, L5-05, L5-09)
 *
 *  ota = hay una OTA en curso; reservas_nvs = escrituras de NVS en marcha (un
 *  CONTADOR: dos tareas pueden reservar a la vez y la primera que libera ya no
 *  borra la reserva de la otra); armado = ARMADO o FAILSAFE.
 *  Devuelve NULL si se encola, o el motivo (va en estado_dron, <= 47 caracteres).
 *    - armar: nunca con OTA, con NVS escribiendo ni ya armado (L5-01);
 *    - probar_motor y calibrar_esc (salvo "fin"): nunca con OTA ni NVS en curso (L5-05):
 *      reiniciar o congelar la flash con un motor girando en la mesa deja el ESC sin
 *      control (ni el corte de 3 s ni el de 30 s se atienden durante el congelamiento).
 * ------------------------------------------------------------------------- */
static const char *rechazo_previo_ota(const comando_vuelo_t *cmd, bool ota, int reservas_nvs, bool armado,
                                      bool ota_sin_confirmar)
{
    switch (cmd->tipo) {
    case CMD_ARMAR:
        if (ota) return "armar: hay una OTA en curso";
        /* R2F-05: la versión recién instalada por OTA aún no se confirmó: su rollback
         * reinicia el ESP32 (se pospone con motores activos, pero no se arma). */
        if (ota_sin_confirmar) return "armar: version OTA sin confirmar";
        if (reservas_nvs > 0) return "armar: guardando en NVS, reintenta";
        if (armado) return "armar: ya esta armado";
        return NULL;
    case CMD_CALIBRAR_ESC:
        if (cmd->dato.calibrar == CAL_FIN) return NULL;   // terminar nunca es peligroso
        /* fallthrough */
    case CMD_PROBAR_MOTOR:
        if (ota) return "banco: hay una OTA en curso";
        if (reservas_nvs > 0) return "banco: guardando en NVS, reintenta";
        return NULL;
    default:
        return NULL;
    }
}

/* ---------------------------------------------------------------------------
 *  Misiones con el dron armado (auditoría R2, R2F-07)
 *
 *  La geocerca protege un vuelo de misión: nadie debe poder quitarla o moverla con el
 *  dron en el aire desde otro panel.
 *    - iniciar_mision: solo DESARMADO (el home del plan y la altura del despegue se fijan
 *      en tierra). La demostración (sin geocerca) además solo en MODO_BANCO.
 *    - abortar_mision con el dron armado: solo el dueño de las palancas; y aun así el núcleo
 *      1 conserva la geocerca hasta desarmar (aterrizar).
 *    - R3F-11: desarmado, una misión activa solo la REEMPLAZA el panel que la inició ("from"
 *      de su iniciar_mision); mision_ajena = hay misión y el from es otro.
 *    - R4F-08: desarmado, ABORTARLA puede cualquier panel autorizado (la API ya autenticó al
 *      usuario): si quien la inició no vuelve, otro la quita y luego puede iniciar la suya.
 *      Abortar en tierra no pone a nadie en riesgo; armado sigue siendo solo del piloto.
 *  Devuelve NULL si se acepta, o el motivo.
 * ------------------------------------------------------------------------- */
static const char *rechazo_mision(bool iniciar, bool demostracion, bool armado, modo_t modo, bool es_dueno,
                                  bool mision_ajena)
{
    if (iniciar) {
        if (armado) return "iniciar_mision: desarma primero";
        /* R3F-11: con una misión de OTRO panel activa, nadie más la reemplaza (tampoco con una
         * demostración, que quitaría su geocerca). */
        if (mision_ajena) return "iniciar_mision: hay una mision de otro panel";
        if (demostracion && modo != MODO_BANCO) return "demostracion: solo en modo banco";
        return NULL;
    }
    if (armado) return es_dueno ? NULL : "abortar_mision: solo el piloto (dueno)";
    (void)mision_ajena;   /* R4F-08: desarmado, cualquier panel autorizado la aborta */
    return NULL;
}

/* R5F-06: si OTRO panel abortó la misión en tierra (R4F-08), el dron ya no tiene geocerca y
 * quien iba a volar puede no saberlo (el abortar pudo llegar justo antes de su "armar"). El
 * primer ARMAR en MODO_VUELO después se rechaza con este motivo; el siguiente ya pasa (quedó
 * avisado y confirma volar sin misión) y una misión nueva también lo borra. En banco no hay
 * vuelo: no se consume. Devuelve NULL si se acepta, o el motivo. */
static const char *rechazo_armar_tras_abortar(bool abortada_por_otro, modo_t modo)
{
    if (abortada_por_otro && modo == MODO_VUELO)
        return "armar: mision abortada por otro; arma de nuevo";
    return NULL;
}

/* R6F-07: el aviso solo lo consume la CONFIRMACIÓN del panel que lo recibió: el primer armar de
 * cada "from" se rechaza (y queda anotado quién fue avisado); pasa el siguiente armar del MISMO
 * from. Que otro panel arme antes (el que abortó o un tercero) ya no le quita el aviso al piloto. */
typedef struct {
    bool activo;                /* hubo un abortar ajeno en tierra y nadie confirmó */
    bool hay_avisado;           /* R7F-09: ya se rechazó a alguien (un from "" también cuenta) */
    char avisado[TAM_FROM];     /* último from rechazado con el aviso */
} aviso_abortar_t;

static void aviso_abortar_activar(aviso_abortar_t *av)
{
    av->activo = true;
    av->hay_avisado = false;
    av->avisado[0] = '\0';
}

static void aviso_abortar_borrar(aviso_abortar_t *av)
{
    av->activo = false;
    av->hay_avisado = false;
    av->avisado[0] = '\0';
}

/* Devuelve el motivo del rechazo o NULL (y actualiza el aviso). */
static const char *aviso_abortar_armar(aviso_abortar_t *av, modo_t modo, const char *from)
{
    const char *m = rechazo_armar_tras_abortar(av->activo, modo);
    if (m == NULL) return NULL;
    if (av->hay_avisado && strcmp(av->avisado, from) == 0) {
        aviso_abortar_borrar(av);   /* el mismo panel vuelve a pedir armar: confirmó (también con from "") */
        return NULL;
    }
    copiar_from(av->avisado, from);
    av->hay_avisado = true;
    return m;
}

/* R7F-09: el modo para el aviso. La telemetría puede ir atrasada respecto de un "modo vuelo" que este
 * mismo enlace ya encoló (el núcleo 1 lo aplica en su siguiente ciclo): si cualquiera de los dos dice
 * vuelo, cuenta como vuelo (el lado seguro: pedir la confirmación). */
static modo_t modo_para_aviso(modo_t modo_telemetria, bool hay_modo_encolado, modo_t modo_encolado)
{
    if (modo_telemetria == MODO_VUELO) return MODO_VUELO;
    if (hay_modo_encolado && modo_encolado == MODO_VUELO) return MODO_VUELO;
    return modo_telemetria;
}

/* La de siempre, con la versión OTA ya confirmada. */
static inline const char *rechazo_previo(const comando_vuelo_t *cmd, bool ota, int reservas_nvs, bool armado)
{
    return rechazo_previo_ota(cmd, ota, reservas_nvs, armado, false);
}

/* Motores con señal: armado (ralentí o más) o una prueba de banco en marcha
 * (probar_motor / calibrar_esc "max" dejan algún pulso por encima de 1000 us con el
 * dron DESARMADO). Es lo que bloquea OTA y escrituras de NVS (L5-05). */
static bool motores_activos_segun(const telemetria_vuelo_t *t)
{
    if (t->estado == VUELO_ARMADO || t->estado == VUELO_FAILSAFE) return true;
    for (int i = 0; i < NUM_MOTORES; i++) {
        if (t->motores_us[i] > ESC_US_PARADO) return true;
    }
    return false;
}

/* ---------------------------------------------------------------------------
 *  Cliente WebSocket compartido entre tareas (auditoría R1 L5-06)
 *
 *  tarea_enlace destruye y recrea el cliente; la tarea del WebSocket, tarea_enlace
 *  y la tarea "ota" envían por él. Antes, destroy() podía liberar el cliente
 *  mientras la OTA estaba dentro de send_text (uso tras liberar). Ahora:
 *    - quien envía TOMA el cliente (usos++) bajo candado, envía SIN el candado
 *      (un envío puede tardar hasta TIMEOUT_ENVIO) y lo SUELTA (usos--);
 *    - quien lo destruye lo RETIRA (nadie más lo puede tomar) y espera usos == 0.
 *  El candado lo pone la parte 2 (FreeRTOS); esto es solo la cuenta.
 * ------------------------------------------------------------------------- */
typedef struct {
    void *cliente;
    int usos;
} uso_cliente_t;

static void *uso_tomar(uso_cliente_t *u)
{
    if (u->cliente == NULL) return NULL;
    u->usos++;
    return u->cliente;
}

static void uso_soltar(uso_cliente_t *u)
{
    if (u->usos > 0) u->usos--;
}

/* Devuelve el cliente que había (o NULL); desde aquí uso_tomar da NULL. */
static void *uso_retirar(uso_cliente_t *u)
{
    void *c = u->cliente;
    u->cliente = NULL;
    return c;
}

static bool uso_libre(const uso_cliente_t *u) { return u->usos == 0; }

/* ---------------------------------------------------------------------------
 *  Vigilante del enlace (auditoría R1 L5-08)
 *
 *  Antes, tras un cierre 1008 llegaban BIT_TOKEN_MALO y BIT_CERRADO: la rama del
 *  token pedía uno nuevo y, al ciclo siguiente, la del cierre destruía el cliente
 *  y pedía OTRO (dos POST, más tiempo en failsafe). Ahora una sola decisión:
 *  RECREAR = destruir el cliente, limpiar los bits, UN token nuevo, cliente nuevo.
 * ------------------------------------------------------------------------- */
#define SIN_CONEXION_MAX_MS 60000u  // medido en la placa: tras horas sin API el cliente dejaba de reintentar
#define REINTENTO_CIERRE_MS 3000u   // tras un cierre limpio del servidor el cliente NO reintenta solo

typedef enum { VIGILANTE_SEGUIR = 0, VIGILANTE_RECREAR } accion_vigilante_t;

static accion_vigilante_t decidir_vigilante(bool autorizado, bool cerrado, bool token_malo, uint32_t ms_sin_autorizar)
{
    if (token_malo) return VIGILANTE_RECREAR;    // 1008: token vencido (24 h) o máquina dada de baja
    if (autorizado) return VIGILANTE_SEGUIR;
    if (ms_sin_autorizar > SIN_CONEXION_MAX_MS) return VIGILANTE_RECREAR;
    if (cerrado && ms_sin_autorizar > REINTENTO_CIERRE_MS) return VIGILANTE_RECREAR;
    return VIGILANTE_SEGUIR;
}


/* ---------------------------------------------------------------------------
 *  Armado de los mensajes del dron (con control de desborde)
 *
 *  snprintf devuelve cuánto HABRÍA escrito: si se suma a ciegas (como el
 *  ejemplo) y el búfer se llena, "m + n" apunta fuera del búfer y "tam - n" da la
 *  vuelta (size_t) -> se escribe en memoria ajena. salida_json_t lo evita: al
 *  primer desborde deja de escribir y el mensaje entero se descarta (-1).
 * ------------------------------------------------------------------------- */

typedef struct {
    char *m;
    size_t tam;
    size_t n;
    bool desbordado;
} salida_json_t;

static salida_json_t sj_iniciar(char *m, size_t tam)
{
    if (tam > 0) m[0] = '\0';
    return (salida_json_t){.m = m, .tam = tam, .n = 0, .desbordado = tam == 0};
}

static void sj_printf(salida_json_t *s, const char *formato, ...) __attribute__((format(printf, 2, 3)));
static void sj_printf(salida_json_t *s, const char *formato, ...)
{
    if (s->desbordado) return;
    va_list args;
    va_start(args, formato);
    const int k = vsnprintf(s->m + s->n, s->tam - s->n, formato, args);
    va_end(args);
    if (k < 0 || (size_t)k >= s->tam - s->n) {
        s->desbordado = true;
        return;
    }
    s->n += (size_t)k;
}

/* Un número que no es finito (NaN de un sensor roto) se manda como null:
 * "nan" no es JSON y la API rechazaría el mensaje entero. */
static void sj_numero(salida_json_t *s, float x, int decimales)
{
    if (isfinite(x)) {
        sj_printf(s, "%.*f", decimales, (double)x);
    } else {
        sj_printf(s, "null");
    }
}

static void sj_bool(salida_json_t *s, bool b) { sj_printf(s, "%s", b ? "true" : "false"); }

/* Latitud/longitud: double. En float (7 cifras) -99.1234567 se redondea a ~1 m. */
static void sj_doble(salida_json_t *s, double x, int decimales)
{
    if (isfinite(x)) {
        sj_printf(s, "%.*f", decimales, x);
    } else {
        sj_printf(s, "null");
    }
}

/* Texto entre comillas con los caracteres que JSON obliga a escapar. */
static void sj_texto(salida_json_t *s, const char *t)
{
    sj_printf(s, "\"");
    for (; t && *t; t++) {
        const unsigned char c = (unsigned char)*t;
        if (c == '"' || c == '\\') {
            sj_printf(s, "\\%c", c);
        } else if (c < 0x20) {
            sj_printf(s, "\\u%04x", c);
        } else {
            sj_printf(s, "%c", c);
        }
    }
    sj_printf(s, "\"");
}

static int sj_fin(const salida_json_t *s) { return s->desbordado ? -1 : (int)s->n; }

/* ---------------------------------------------------------------------------
 *  OTA: partes puras que usa ota_dron.c (auditoría R1 L5-03, L5-11, L5-15)
 * ------------------------------------------------------------------------- */

/* "1.2.3" -> hasta 4 números. Lo que sigue al último número ("-dev") se ignora.
 * Devuelve cuántos números leyó (0 = ilegible). */
static int leer_version(const char *v, long partes[4])
{
    int n = 0;
    const char *p = v;
    while (n < 4 && es_digito(*p)) {
        long x = 0;
        while (es_digito(*p)) {
            if (x > 100000000L) return 0;            // absurdo: mejor ilegible que desbordado
            x = x * 10 + (*p - '0');
            p++;
        }
        partes[n++] = x;
        if (*p != '.') break;
        p++;
    }
    return n;
}

bool enlace_comparar_versiones(const char *a, const char *b, int *cmp)
{
    long pa[4] = {0}, pb[4] = {0};
    if (a == NULL || b == NULL || leer_version(a, pa) == 0 || leer_version(b, pb) == 0) return false;
    *cmp = 0;
    for (int i = 0; i < 4 && *cmp == 0; i++) {
        if (pa[i] != pb[i]) *cmp = pa[i] < pb[i] ? -1 : 1;
    }
    return true;
}

/* {"tipo":"ota","estado":...,"version":...,"version_actual":...[,"porcentaje"][,"detalle"]}
 * con salida_json_t: un detalle o una versión larga ya no desbordan la pila (L5-11)
 * y las comillas se escapan. -1 si no cabe. */
int enlace_armar_aviso_ota(char *m, size_t tam, const char *estado, const char *version,
                           const char *version_actual, int porcentaje, const char *detalle)
{
    salida_json_t s = sj_iniciar(m, tam);
    sj_printf(&s, "{\"tipo\":\"ota\",\"estado\":");
    sj_texto(&s, estado);
    sj_printf(&s, ",\"version\":");
    sj_texto(&s, version);
    sj_printf(&s, ",\"version_actual\":");
    sj_texto(&s, version_actual);
    if (porcentaje >= 0) sj_printf(&s, ",\"porcentaje\":%d", porcentaje);
    if (detalle) {
        sj_printf(&s, ",\"detalle\":");
        sj_texto(&s, detalle);
    }
    sj_printf(&s, "}");
    return sj_fin(&s);
}

/* Una versión recién instalada por OTA se confirma (fin del rollback) solo si además
 * de llegar a la API VUELA: IMU lista a >= 900 Hz, ESC iniciados y sin ERROR (L5-15). */
bool enlace_salud_para_confirmar_ota(const telemetria_vuelo_t *t)
{
    return t->imu_lista && t->lazo_hz >= 900.0f && t->esc_ok && t->estado != VUELO_ERROR;
}

/* "sha256" de la orden OTA (64 cifras hex, may. o min.) -> 32 bytes. false si no es eso.
 * La API guarda el sha256 de cada .bin; si lo manda en la orden, ota_dron.c compara el
 * de lo que quedó escrito en la partición antes de marcarla para arrancar. */
bool enlace_hex_a_sha256(const char *hex, uint8_t sha[32])
{
    if (hex == NULL || strlen(hex) != 64) return false;
    for (int i = 0; i < 32; i++) {
        int v = 0;
        for (int k = 0; k < 2; k++) {
            const char c = hex[2 * i + k];
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return false;
            v = v * 16 + d;
        }
        sha[i] = (uint8_t)v;
    }
    return true;
}

/* ---------------------------------------------------------------------------
 *  iniciar_mision (contrato docs/mapa/contratos_mapa.md §7, corrección R1 B1b)
 *
 *  La API ya valida el plan, el fix del GPS y la distancia al home; el dron lo vuelve
 *  a revisar (defensa en profundidad) y RECHAZA con {"tipo":"mision","evento":"rechazada",
 *  "mission_number":M,"motivo":...} si:
 *    - falta mission_number (entero >= 1), geocerca_m (0 < g <= 8000) o altura_max_m
 *      (0 < h <= 122, NOM-107);
 *    - no es demostración y falta "home" o no trae 3..50 waypoints;
 *    - algún waypoint no es {latitude, longitude, altitude} válido, está a más de
 *      geocerca_m del home (haversine) o su altitude no está en [0, altura_max_m].
 *  Demostración (modo banco): sin coordinates_list y sin exigir home.
 *  Esta versión del firmware NO navega sola: la misión aceptada deja armada la geocerca
 *  (home, radio y altura máxima) para el núcleo 1 (enlace_api_geocerca, la usa B4) y el
 *  pilotaje sigue siendo manual. Todos los eventos llevan mission_number.
 *  La validación geográfica es la de components/control/geocerca.c (B4): la misma que usa
 *  el núcleo 1 para vigilar en vuelo. La misión aceptada va al núcleo 1 con
 *  vuelo_fijar_geocerca() (CMD_GEOCERCA); fin/abortar = geocerca inactiva.
 * ------------------------------------------------------------------------- */
#define MISION_WAYPOINTS_MIN 3
#define MISION_WAYPOINTS_MAX GEOCERCA_MAX_WAYPOINTS

typedef struct {
    long mission_number;
    char tipo[12];                 /* "seco", "inundado" o "" */
    bool demostracion;
    bool con_home;
    geocerca_punto_t home;
    float geocerca_m;
    float altura_max_m;
    int n_waypoints;
    geocerca_punto_t wp[MISION_WAYPOINTS_MAX];
} mision_t;

/* Número JSON en double (lat/lon con 7 decimales: en float se pierde ~1 m). */
static bool json_doble(json_trozo_t v, double *salida)
{
    const size_t largo = (size_t)(v.fin - v.ini);
    char buf[40];
    if (largo == 0 || largo >= sizeof(buf) || !json_gramatica_numero(v.ini, v.fin, false)) return false;
    memcpy(buf, v.ini, largo);
    buf[largo] = '\0';
    char *fin = NULL;
    const double x = strtod(buf, &fin);
    if (fin != buf + largo || !isfinite(x)) return false;
    *salida = x;
    return true;
}

static bool json_campo_doble(json_trozo_t obj, const char *clave, double *salida)
{
    json_trozo_t v;
    return json_miembro(obj, clave, &v) && json_doble(v, salida);
}

/* "mision":{...} de la orden. *numero queda en el mission_number si se pudo leer
 * (para que el rechazo lo lleve) o en -1. Las reglas geográficas son las de
 * components/control/geocerca.c (las mismas que vigila el núcleo 1 en vuelo). */
static bool parsear_mision(json_trozo_t v, mision_t *m, long *numero, char *error, size_t tam_error)
{
    memset(m, 0, sizeof(*m));
    *numero = -1;
    if (!json_es_objeto(v)) {
        snprintf(error, tam_error, "mision no es un objeto");
        return false;
    }
    long n;
    if (!json_campo_entero(v, "mission_number", &n) || n < 1 || n > 2147483647L) {
        snprintf(error, tam_error, "falta mission_number (entero >= 1)");
        return false;
    }
    *numero = n;
    m->mission_number = n;
    json_trozo_t t;
    if (json_miembro(v, "tipo", &t)) {
        if (!json_texto(t, m->tipo, sizeof(m->tipo)) || (strcmp(m->tipo, "seco") != 0 && strcmp(m->tipo, "inundado") != 0)) {
            snprintf(error, tam_error, "tipo debe ser seco o inundado");
            return false;
        }
    }
    double g, h;
    if (!json_campo_doble(v, "geocerca_m", &g) || !json_campo_doble(v, "altura_max_m", &h)
        || !geocerca_parametros_validos((float)g, (float)h)) {
        snprintf(error, tam_error, "geocerca_m en (0, %.0f] y altura_max_m en (0, %.0f]",
                 (double)GEOCERCA_RADIO_MAX_M, (double)GEOCERCA_ALTURA_MAX_M);
        return false;
    }
    m->geocerca_m = (float)g;
    m->altura_max_m = (float)h;
    json_trozo_t demo, home, lista;
    m->demostracion = json_miembro(v, "demostracion", &demo) && (size_t)(demo.fin - demo.ini) == 4
                      && memcmp(demo.ini, "true", 4) == 0;
    const bool con_lista = json_miembro(v, "coordinates_list", &lista);
    if (json_miembro(v, "home", &home)) {
        if (!json_campo_doble(home, "latitude", &m->home.lat) || !json_campo_doble(home, "longitude", &m->home.lon)
            || !geocerca_coordenada_valida(m->home.lat, m->home.lon)) {
            snprintf(error, tam_error, "home sin latitude/longitude validas");
            return false;
        }
        m->con_home = true;
    }
    if (m->demostracion) {
        if (con_lista) {
            snprintf(error, tam_error, "demostracion no lleva coordinates_list");
            return false;
        }
        return true;
    }
    if (!m->con_home) {
        snprintf(error, tam_error, "falta home");
        return false;
    }
    static json_trozo_t elementos[MISION_WAYPOINTS_MAX];   // solo la tarea del WebSocket (o la prueba)
    const int cuantos = con_lista ? json_elementos(lista, elementos, MISION_WAYPOINTS_MAX) : -1;
    if (cuantos < MISION_WAYPOINTS_MIN) {
        snprintf(error, tam_error, "coordinates_list debe traer %d..%d waypoints", MISION_WAYPOINTS_MIN,
                 MISION_WAYPOINTS_MAX);
        return false;
    }
    for (int i = 0; i < cuantos; i++) {
        geocerca_punto_t *w = &m->wp[i];
        double alt;
        if (!json_campo_doble(elementos[i], "latitude", &w->lat) || !json_campo_doble(elementos[i], "longitude", &w->lon)
            || !json_campo_doble(elementos[i], "altitude", &alt)) {
            snprintf(error, tam_error, "waypoint %d: falta latitude/longitude/altitude", i);
            return false;
        }
        w->alt_m = (float)alt;
    }
    int malo = -1;
    const geocerca_resultado_t r = geocerca_valida_plan(&m->home, m->wp, cuantos, m->geocerca_m, m->altura_max_m, &malo);
    if (r != GEOCERCA_OK) {
        snprintf(error, tam_error, "waypoint %d: %s", malo, geocerca_texto(r));
        return false;
    }
    m->n_waypoints = cuantos;
    return true;
}

/* {"tipo":"mision","evento":...,"mission_number":M[,"mision":tipo][,"total":N][,"motivo":...]}.
 * numero < 1 = sin mission_number (no se pudo leer); tipo NULL o "" = sin "mision". */
static int armar_evento_mision(char *m, size_t tam, const char *evento, long numero, const char *tipo, int total,
                               const char *motivo)
{
    salida_json_t s = sj_iniciar(m, tam);
    sj_printf(&s, "{\"tipo\":\"mision\",\"evento\":");
    sj_texto(&s, evento);
    if (numero >= 1) sj_printf(&s, ",\"mission_number\":%ld", numero);
    if (tipo && tipo[0]) {
        sj_printf(&s, ",\"mision\":");
        sj_texto(&s, tipo);
    }
    if (total >= 0) sj_printf(&s, ",\"total\":%d", total);
    if (motivo && motivo[0]) {
        sj_printf(&s, ",\"motivo\":");
        sj_texto(&s, motivo);
    }
    sj_printf(&s, "}");
    return sj_fin(&s);
}

static const char *nombre_estado(estado_vuelo_t e)
{
    return (unsigned)e < sizeof(nombres_estado) / sizeof(nombres_estado[0]) ? nombres_estado[e] : "ERROR";
}

static const char *nombre_modo(modo_t m)
{
    return (unsigned)m < sizeof(nombres_modo) / sizeof(nombres_modo[0]) ? nombres_modo[m] : "vuelo";
}

/* Linealización de empuje que el mezclador usa de verdad (vuelo_estado.h, B4). */
static const char *nombre_fuente_empuje(fuente_empuje_t f)
{
    switch (f) {
    case FUENTE_EMPUJE_TABLA: return "tabla";
    case FUENTE_EMPUJE_CURVAS: return "curvas";
    default: return "lineal";
    }
}

static bool armado_segun_estado(estado_vuelo_t e) { return e == VUELO_ARMADO || e == VUELO_FAILSAFE; }

/* PROTOCOLO.md §2.2. con_bateria = Kconfig DRON_BATERIA_ADC (el bloque "batery"
 * solo va si hay medida). El bloque acelerometer_gyroscope solo va con la IMU lista:
 * como en el ejemplo, el panel pinta "—" en vez de un 0 falso. */
/* Bloques de barómetro, GPS y LiDAR dentro de "datos", con la forma del BaseModel
 * sensor_data de la API (los mismos que manda Examples/Dron_telemetria_ws). Solo
 * van los que tienen datos: el panel pinta "—" en los que faltan. */
static void sj_sensores_datos(salida_json_t *s, const estado_sensores_t *e)
{
    if (e->con_baro && e->baro.listo) {
        sj_printf(s, ",\"barometer\":{\"pressure\":");
        sj_numero(s, e->baro.presion_hpa, 2);
        sj_printf(s, ",\"temperature\":");
        sj_numero(s, e->baro.temp_c, 2);
        sj_printf(s, ",\"altitude\":");
        sj_numero(s, e->baro.altura_m, 2);
        sj_printf(s, "}");
    }
    // El bloque gps va siempre que el GPS responda: satélites y HDOP sirven justo
    // cuando aún NO hay fix. Sin fix la posición va en null, nunca 0,0 (es un punto
    // real del mar frente a África).
    if (e->con_gps && e->gps.listo) {
        sj_printf(s, ",\"gps\":{\"latitude\":");
        // R3F-09: con coordenadas fuera de rango (dato corrupto) se publican como sin fix:
        // un -1e300 ocupaba 300 B y la telemetría no cabía.
        const bool coord_ok = e->gps.fix && fabs(e->gps.latitud) <= 90.0 && fabs(e->gps.longitud) <= 180.0;
        if (coord_ok) {
            sj_doble(s, e->gps.latitud, 7);
            sj_printf(s, ",\"longitude\":");
            sj_doble(s, e->gps.longitud, 7);
            sj_printf(s, ",\"altitude\":");
            sj_numero(s, e->gps.altitud_m, 1);
            sj_printf(s, ",\"speed\":");
            sj_numero(s, e->gps.velocidad_ms, 2);
        } else {
            sj_printf(s, "null,\"longitude\":null,\"altitude\":null,\"speed\":null");
        }
        sj_printf(s, ",\"fix\":");
        sj_bool(s, e->gps.fix);
        sj_printf(s, ",\"fix_type\":%u,\"satellites\":%u,\"satellites_in_view\":%u,\"hdop\":",
                  (unsigned)e->gps.tipo_fix, (unsigned)e->gps.satelites_usados, (unsigned)e->gps.satelites_vista);
        sj_numero(s, e->gps.hdop, 1);
        sj_printf(s, "}");
    }
    // Sin medida válida no se manda distancia (mejor "—" que un 0 falso).
    if (e->con_lidar && e->lidar.listo && e->lidar.valido) {
        sj_printf(s, ",\"lidar_distance\":{\"distance\":");
        sj_numero(s, e->lidar.distancia_m, 2);
        sj_printf(s, ",\"strength\":%u}", (unsigned)e->lidar.fuerza);
    }
}

/* PROTOCOLO.md §2.2. sens puede ser NULL (firmware sin esos sensores: no van sus
 * bloques ni "frecuencias"). */
/* ,"geocerca":{...}: la geocerca de misión TAL COMO LA VE EL NÚCLEO 1 (R2F-02): activa (persiste
 * tras desarmar en tierra hasta fin/abortar), vigilando (motores activos en MODO_VUELO),
 * fin_pendiente (fin/abortar llegó en vuelo: se quita al aterrizar), mision y, vigilando, la
 * distancia al home del plan y la altura sobre el despegue. */
static void sj_geocerca(salida_json_t *s, const telemetria_vuelo_t *t, bool con_medidas)
{
    sj_printf(s, ",\"geocerca\":{\"activa\":");
    sj_bool(s, t->geocerca_activa);
    if (t->geocerca_activa) {
        sj_printf(s, ",\"mision\":%lu,\"vigilando\":", (unsigned long)t->geocerca_mision);
        sj_bool(s, t->geocerca_vigilando);
        sj_printf(s, ",\"fin_pendiente\":");
        sj_bool(s, t->geocerca_fin_pendiente);
        if (con_medidas && t->geocerca_vigilando && t->geocerca_dist_m >= 0.0f) {
            sj_printf(s, ",\"distancia_m\":");
            sj_numero(s, t->geocerca_dist_m, 0);
        }
        if (con_medidas && t->geocerca_vigilando && t->geocerca_alt_m >= 0.0f) {
            sj_printf(s, ",\"altura_m\":");
            sj_numero(s, t->geocerca_alt_m, 1);
        }
    }
    sj_printf(s, "}");
}

static int armar_telemetria(char *m, size_t tam, const telemetria_vuelo_t *t, const estado_sensores_t *sens,
                            int rssi, bool con_bateria)
{
    salida_json_t s = sj_iniciar(m, tam);
    sj_printf(&s, "{\"tipo\":\"telemetria\",\"datos\":{");
    if (t->imu_lista) {
        sj_printf(&s, "\"acelerometer_gyroscope\":{\"pitch_angle\":");
        sj_numero(&s, t->kalman.cabeceo, 2);
        sj_printf(&s, ",\"roll_angle\":");
        sj_numero(&s, t->kalman.alabeo, 2);
        sj_printf(&s, ",\"yaw_angle\":");
        sj_numero(&s, t->kalman.guinada, 2);
        sj_printf(&s, ",\"pitch_velocity\":");
        sj_numero(&s, t->kalman.vel_cabeceo, 2);
        sj_printf(&s, ",\"roll_velocity\":");
        sj_numero(&s, t->kalman.vel_alabeo, 2);
        sj_printf(&s, ",\"yaw_velocity\":");
        sj_numero(&s, t->kalman.vel_guinada, 2);
        sj_printf(&s, "},");
    }
    sj_printf(&s, "\"vuelo\":{\"estado\":");
    sj_texto(&s, nombre_estado(t->estado));
    sj_printf(&s, ",\"modo\":");
    sj_texto(&s, nombre_modo(t->modo));
    sj_printf(&s, ",\"motores_us\":[%u,%u,%u,%u],\"potencia\":", (unsigned)t->motores_us[0],
              (unsigned)t->motores_us[1], (unsigned)t->motores_us[2], (unsigned)t->motores_us[3]);
    sj_numero(&s, t->acelerador, 3);
    sj_printf(&s, ",\"failsafe\":");
    sj_bool(&s, t->failsafe);
    sj_printf(&s, ",\"ms_sin_control\":%lu,\"lazo_hz\":", (unsigned long)t->ms_sin_control);
    sj_numero(&s, t->lazo_hz, 0);
    sj_printf(&s, ",\"saturado\":");
    sj_bool(&s, t->saturado);
    sj_printf(&s, ",\"tabla_empuje\":");
    sj_bool(&s, t->tabla_empuje_valida);
    sj_printf(&s, ",\"fuente_empuje\":");
    sj_texto(&s, nombre_fuente_empuje(t->fuente_empuje));
    sj_printf(&s, ",\"bateria_baja\":");
    sj_bool(&s, t->bateria_baja);
    sj_geocerca(&s, t, true);
    sj_printf(&s, "}");
    if (con_bateria && isfinite(t->v_bateria) && t->v_bateria >= 0.0f) {
        sj_printf(&s, ",\"batery\":{\"voltaje\":");
        sj_numero(&s, t->v_bateria, 2);
        sj_printf(&s, ",\"celdas\":%d}", BATERIA_CELDAS);
    }
    if (sens) sj_sensores_datos(&s, sens);
    sj_printf(&s, "},\"comparacion\":{\"kalman\":{\"alabeo\":");
    sj_numero(&s, t->kalman.alabeo, 2);
    sj_printf(&s, ",\"cabeceo\":");
    sj_numero(&s, t->kalman.cabeceo, 2);
    sj_printf(&s, "},\"complementario\":{\"alabeo\":");
    sj_numero(&s, t->complementario.alabeo, 2);
    sj_printf(&s, ",\"cabeceo\":");
    sj_numero(&s, t->complementario.cabeceo, 2);
    sj_printf(&s, "}}");
    if (sens) {
        // Extras que el panel no muestra hoy, útiles para diagnosticar (como el ejemplo).
        sj_printf(&s, ",\"frecuencias\":{\"lazo_hz\":");
        sj_numero(&s, t->lazo_hz, 0);
        sj_printf(&s, ",\"barometro_hz\":");
        sj_numero(&s, sens->baro.hz, 1);
        sj_printf(&s, ",\"gps_hz\":");
        sj_numero(&s, sens->gps.hz, 1);
        sj_printf(&s, ",\"lidar_hz\":");
        sj_numero(&s, sens->lidar.hz, 0);
        sj_printf(&s, "}");
    }
    sj_printf(&s, ",\"diagnostico\":{\"rssi\":%d,\"imu_errores_i2c\":%lu,\"lazo_atraso_max_us\":%lu", rssi,
              (unsigned long)t->imu_errores_i2c, (unsigned long)t->lazo_atraso_max_us);
    if (sens) {
        sj_printf(&s, ",\"barometro_errores_i2c\":%lu,\"gps_frases_malas\":%lu,\"lidar_tramas_malas\":%lu",
                  (unsigned long)sens->baro.errores_i2c, (unsigned long)sens->gps.frases_malas,
                  (unsigned long)sens->lidar.tramas_malas);
    }
    sj_printf(&s, "}}");
    return sj_fin(&s);
}

/* PROTOCOLO.md §2.1. "acciones" = lo que entiende este firmware: la API solo le
 * reenvía eso y el panel solo muestra esos botones. */
/* con_ota = false si el firmware no puede hacer OTA (sin TLS, L5-13): no se anuncia. */
/* Identifica el encendido (R3F-06/R4F-06; 0 en la PC): contador de encendidos de NVS mezclado
 * (biyección) con esp_random() tomado DESPUÉS de conectar el WiFi (RF activa = entropía real).
 * Cambia en cada encendido aunque el generador repitiera; solo se envía tras autorizar. */
static uint32_t arranque_id;

static int armar_estado_dron(char *m, size_t tam, const telemetria_vuelo_t *t, const estado_sensores_t *sens,
                             const char *version, const char *maquina, bool con_bateria, bool con_ota)
{
    salida_json_t s = sj_iniciar(m, tam);
    sj_printf(&s, "{\"tipo\":\"estado_dron\",\"version\":");
    sj_texto(&s, version);
    sj_printf(&s, ",\"maquina\":");
    sj_texto(&s, maquina);
    const bool baro = sens && sens->con_baro, gps = sens && sens->con_gps, lidar = sens && sens->con_lidar;
    sj_printf(&s, ",\"sensores\":[\"acelerometer_gyroscope\"%s%s%s%s],", con_bateria ? ",\"batery\"" : "",
              baro ? ",\"barometer\"" : "", gps ? ",\"gps\"" : "", lidar ? ",\"lidar_distance\"" : "");
    sj_printf(&s, "\"acciones\":[\"armar\",\"desarmar\",\"paro_emergencia\",\"modo\",\"pid\",\"pid_leer\","
                  "\"iniciar_autoprueba\",\"probar_motor\",\"calibrar_esc\",\"empuje_guardar\",\"empuje_leer\","
                  "\"iniciar_mision\",\"abortar_mision\"%s%s],\"max_mensaje\":%d,\"armado\":",
              con_ota ? ",\"ota\"" : "", baro ? ",\"cero_altura\"" : "", TAM_MENSAJE_MAX);
    sj_bool(&s, armado_segun_estado(t->estado));
    sj_printf(&s, ",\"estado\":");
    sj_texto(&s, nombre_estado(t->estado));
    sj_printf(&s, ",\"modo\":");
    sj_texto(&s, nombre_modo(t->modo));
    sj_printf(&s, ",\"motivo\":");
    // motivo es un char[48] escrito por el núcleo 1: se limita por si no trae '\0'.
    // R3F-09: comillas, barras y controles van como ' (escapados ocupaban el doble y el
    // estado_dron no cabía: no se enviaba). Los motivos del firmware no los llevan.
    char motivo[sizeof(t->motivo)];
    memcpy(motivo, t->motivo, sizeof(motivo));
    motivo[sizeof(motivo) - 1] = '\0';
    for (char *c = motivo; *c; c++) {
        if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = '\'';
    }
    sj_texto(&s, motivo);
    // R3F-06: id de este arranque (al azar en cada encendido) y la geocerca que el dron TIENE
    // de verdad: tras un reinicio (cambio de batería) la misión se perdió y la API debe saberlo.
    sj_printf(&s, ",\"arranque\":\"%08lx\"", (unsigned long)arranque_id);
    sj_geocerca(&s, t, false);
    sj_printf(&s, "}");
    return sj_fin(&s);
}

/* PROTOCOLO.md §2.3. Siempre los 5 ejes que entiende el firmware.
 * extra (puede ser NULL): campos adicionales ya en JSON, p. ej. "\"guardar_al_desarmar\":true". */
static int armar_pid(char *m, size_t tam, const ganancias_pid_t g[NUM_EJES_PID], bool guardado, const char *error,
                     const char *extra)
{
    salida_json_t s = sj_iniciar(m, tam);
    sj_printf(&s, "{\"tipo\":\"pid\",\"pid\":{");
    for (int i = 0; i < NUM_EJES_PID; i++) {
        sj_printf(&s, "%s\"%s\":{\"kp\":", i ? "," : "", nombres_ejes_pid[i]);
        // %g: 0.002 sale "0.002" y 3 sale "3" (como el ejemplo de PROTOCOLO.md).
        if (isfinite(g[i].kp) && isfinite(g[i].ki) && isfinite(g[i].kd)) {
            sj_printf(&s, "%.6g,\"ki\":%.6g,\"kd\":%.6g}", (double)g[i].kp, (double)g[i].ki, (double)g[i].kd);
        } else {
            sj_printf(&s, "null,\"ki\":null,\"kd\":null}");
        }
    }
    sj_printf(&s, "},\"guardado\":");
    sj_bool(&s, guardado);
    sj_printf(&s, ",\"error\":");
    if (error && error[0]) {
        sj_texto(&s, error);
    } else {
        sj_printf(&s, "null");
    }
    if (extra && extra[0]) sj_printf(&s, ",%s", extra);
    sj_printf(&s, "}");
    return sj_fin(&s);
}

/* PROTOCOLO.md §2.4. Sin tabla válida los gramos van en 0 y comun_g = 0. */
static int armar_empuje(char *m, size_t tam, const tabla_empuje_t *t, bool guardado, const char *error)
{
    static const uint16_t puntos_us[EMPUJE_PUNTOS] = EMPUJE_US_TABLA;
    salida_json_t s = sj_iniciar(m, tam);
    sj_printf(&s, "{\"tipo\":\"empuje\",\"us\":[");
    for (int k = 0; k < EMPUJE_PUNTOS; k++) sj_printf(&s, "%s%u", k ? "," : "", (unsigned)puntos_us[k]);
    sj_printf(&s, "],\"gramos\":[");
    for (int i = 0; i < NUM_MOTORES; i++) {
        sj_printf(&s, "%s[", i ? "," : "");
        for (int k = 0; k < EMPUJE_PUNTOS; k++) {
            sj_printf(&s, "%s", k ? "," : "");
            sj_numero(&s, t->valida ? t->gramos[i][k] : 0.0f, 1);
        }
        sj_printf(&s, "]");
    }
    sj_printf(&s, "],\"valida\":");
    sj_bool(&s, t->valida);
    sj_printf(&s, ",\"comun_g\":");
    sj_numero(&s, t->valida ? tabla_empuje_comun_g(t) : 0.0f, 1);
    sj_printf(&s, ",\"guardado\":");
    sj_bool(&s, guardado);
    sj_printf(&s, ",\"error\":");
    if (error && error[0]) {
        sj_texto(&s, error);
    } else {
        sj_printf(&s, "null");
    }
    sj_printf(&s, "}");
    return sj_fin(&s);
}

/* PROTOCOLO.md §2.5: cada campo bool de auto_test_machine (base_model_bm.py).
 * acelerometer_gyroscope = IMU lista y lazo >= 900 Hz (tolera el 10 % de pasos
 * perdidos por un hueco de WiFi/TLS, como el ejemplo). esc_motor = ESC iniciados.
 * Barómetro, GPS y LiDAR: los criterios del ejemplo (un sensor pasa si está iniciado
 * Y trabaja a su ritmo; el fix del GPS y la medida válida del LiDAR dependen del cielo
 * y de a qué apunta: van en "detalle"). Lo que no lleva (cámara, servos) sale false. */
static int armar_autoprueba(char *m, size_t tam, const telemetria_vuelo_t *t, bool esc_ok,
                            const estado_sensores_t *sens)
{
    const bool imu_ok = t->imu_lista && t->lazo_hz >= 900.0f;
    const bool baro_ok = sens && sens->con_baro && sens->baro.listo && sens->baro.hz > 50.0f
                         && sens->baro.presion_hpa > 300.0f && sens->baro.presion_hpa < 1100.0f;
    const bool gps_ok = sens && sens->con_gps && sens->gps.listo && sens->gps.hz > 0.5f;   // 1 Hz en solo lectura
    const bool lidar_ok = sens && sens->con_lidar && sens->lidar.listo && sens->lidar.hz > 80.0f;
    salida_json_t s = sj_iniciar(m, tam);
    sj_printf(&s, "{\"tipo\":\"autoprueba\",\"resultado\":{\"microcontroller\":true,\"acelerometer_gyroscope\":");
    sj_bool(&s, imu_ok);
    sj_printf(&s, ",\"magnetometer\":false,\"barometer\":");
    sj_bool(&s, baro_ok);
    sj_printf(&s, ",\"gps\":");
    sj_bool(&s, gps_ok);
    sj_printf(&s, ",\"lidar_distance\":");
    sj_bool(&s, lidar_ok);
    sj_printf(&s, ",\"servo_motor\":false,\"camera\":false,\"esc_motor\":");
    sj_bool(&s, esc_ok);
    sj_printf(&s, "},\"detalle\":{\"lazo_hz\":");
    sj_numero(&s, t->lazo_hz, 0);
    sj_printf(&s, ",\"imu_errores_i2c\":%lu,\"lazo_atraso_max_us\":%lu,\"estado\":",
              (unsigned long)t->imu_errores_i2c, (unsigned long)t->lazo_atraso_max_us);
    sj_texto(&s, nombre_estado(t->estado));
    sj_printf(&s, ",\"tabla_empuje\":");
    sj_bool(&s, t->tabla_empuje_valida);
    if (sens) {
        sj_printf(&s, ",\"barometro_hz\":");
        sj_numero(&s, sens->baro.hz, 1);
        sj_printf(&s, ",\"gps_hz\":");
        sj_numero(&s, sens->gps.hz, 1);
        sj_printf(&s, ",\"gps_fix\":");
        sj_bool(&s, sens->gps.fix);
        sj_printf(&s, ",\"lidar_hz\":");
        sj_numero(&s, sens->lidar.hz, 0);
        sj_printf(&s, ",\"lidar_valido\":");
        sj_bool(&s, sens->lidar.valido);
    }
    sj_printf(&s, "}}");
    return sj_fin(&s);
}

/* ===========================================================================
 *  PARTE 2 — ESP-IDF (no se compila en la prueba de la PC)
 * ======================================================================== */
#ifndef ENLACE_API_PRUEBA_PC

#include "ajustes_nvs.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net_wifi.h"
#include "ota_dron.h"
#include "nucleos.h"

static const char *TAG = "enlace";

/* Núcleo y prioridad: nucleos.h (coordinador). El núcleo 1 es SOLO del lazo de
 * vuelo; la red, el TLS y el JSON van al 0 con la prioridad más baja de las tareas
 * propias (la pila de red, lwIP = 18, va por encima). */

// Un envío que no termina a tiempo hace que el cliente dé la conexión por rota y
// reconecte (~7 s sin datos). Por internet (WiFi -72 dBm + TLS + Cloudflare) 1 s
// no alcanzaba a veces: con 5 s el envío lento se completa y la conexión sigue.
#define TIMEOUT_ENVIO       pdMS_TO_TICKS(5000)
#define REINTENTOS_PARO     20      // paro/desarmar: reintentos de 1 ms si la cola está llena
#define PASO_ESPERA_MS      100     // las esperas largas (WiFi, token) atienden el PID pendiente a este ritmo

// Con TLS (API detrás del túnel de Cloudflare) cambia el esquema y se valida
// el certificado del servidor con el bundle de CAs de ESP-IDF.
#if CONFIG_DRON_API_TLS
#define ESQUEMA_HTTP      "https"
#define ESQUEMA_WS        "wss"
#define CRT_BUNDLE        esp_crt_bundle_attach
#else
#define ESQUEMA_HTTP      "http"
#define ESQUEMA_WS        "ws"
#define CRT_BUNDLE        NULL
#endif

#if CONFIG_DRON_BATERIA_ADC
#define CON_BATERIA       true
#else
#define CON_BATERIA       false
#endif

// Sin TLS la OTA no puede funcionar (esp_https_ota rechaza http://) y el token y el
// firmware irían en claro: no se anuncia "ota" (auditoría R1 L5-13; ota_dron.c la rechaza).
#if CONFIG_DRON_API_TLS
#define CON_OTA           true
#else
#define CON_OTA           false
#endif

#define BIT_AUTORIZADO    BIT0   // la API respondió auth_ok
#define BIT_TOKEN_MALO    BIT1   // la API cerró con 1008: pedir otro token
#define BIT_CERRADO       BIT2   // el SERVIDOR cerró el WebSocket (WEBSOCKET_EVENT_CLOSED)
// Medido en la placa (27-nov-2026): tras un cierre limpio del servidor (reinicio de la
// API, conexión reemplazada) esp_websocket_client NO reintenta solo; esperaba al
// vigilante de 60 s. Con BIT_CERRADO el cliente se recrea a los REINTENTO_CIERRE_MS
// (decidir_vigilante, parte 1).

static EventGroupHandle_t eventos;

/* Cliente WebSocket: SOLO por cliente_tomar/cliente_soltar (enviar) y destruir_websocket,
 * siempre bajo candado_ws (ver "Cliente WebSocket compartido" en la parte 1, L5-06). */
static SemaphoreHandle_t candado_ws;
static uso_cliente_t cliente_ws;

/* Token de máquina (L5-08): tarea_enlace lo renueva mientras la tarea del WebSocket y
 * la de la OTA lo leen. Se pide a un búfer propio y se copia entero bajo candado_token. */
static char token[512];
static portMUX_TYPE candado_token = portMUX_INITIALIZER_UNLOCKED;

/* WiFi y contraseña de la máquina: Kconfig, o la partición "cred" si existe (L5-07). */
static credenciales_t cred;

/* Copia del enlace de lo que tiene el núcleo 1. Solo las toca la tarea del
 * WebSocket (los comandos llegan todos por ahí) y, para el PID pendiente,
 * tarea_enlace bajo "candado_pid". */
static ganancias_pid_t pid_actual[NUM_EJES_PID];
static tabla_empuje_t tabla_actual;
static bool pid_pendiente_guardar;          // llegó un PID con el dron armado: se guarda al desarmar
static portMUX_TYPE candado_pid = portMUX_INITIALIZER_UNLOCKED;
static volatile bool forzar_estado_dron;    // auth_ok: mandar estado_dron en el próximo ciclo

/* Dueño de las palancas (ver "Dueño de las palancas" en la parte 1). Solo lo toca
 * la tarea del WebSocket: armar, pid y palancas llegan todos por ahí. */
static dueno_palancas_t dueno_palancas;

/* Escritura en NVS en curso (revisión 1R, hallazgo 2; auditoría R1 L5-05 y L5-09).
 * Escribir la flash congela el núcleo 1 decenas de ms; con motores activos eso es
 * > LAZO_ATRASO_MAX_MS -> ERROR, y con un motor de banco girando nadie atiende su
 * corte de 3 s. "Mirar y luego escribir" no basta: un "armar" o un "probar_motor"
 * podría colarse entre las dos cosas (el guardado del PID pendiente corre en otra
 * tarea). Regla: quien va a escribir SUMA una reserva BAJO candado_nvs, espera a que
 * el núcleo 1 procese lo ya encolado y SOLO ENTONCES mira si hay motores activos
 * (armado o banco). armar/probar_motor/calibrar_esc miran las reservas y encolan bajo
 * el MISMO candado: o se encolaron antes (y la espera los ve -> no se escribe) o ven
 * la reserva y se rechazan. Es un CONTADOR (L5-09): con un bool, la primera tarea que
 * terminaba de escribir borraba la reserva de la otra. */
static SemaphoreHandle_t candado_nvs;
static int reservas_nvs;                    // solo bajo candado_nvs
// El núcleo 1 vacía la cola en cada vuelta del lazo: cada 2 ms (INT o FIFO) y como
// mucho cada 5 ms (timeout de INT). 6 ms cubren el peor caso.
#define NVS_ESPERA_COLA_MS  6

/* Motivo propio del enlace (un armar o un probar_motor rechazado antes de encolar):
 * sale UNA vez en el siguiente estado_dron, en lugar del motivo del núcleo 1. */
static char motivo_enlace[48];
static bool hay_motivo_enlace;
static portMUX_TYPE candado_motivo = portMUX_INITIALIZER_UNLOCKED;

/* Búferes de los mensajes (static: la pila de la tarea del WebSocket es de 8 KB
 * y la usa también mbedTLS). Solo los usa la tarea del WebSocket. */
static char rx_mensaje[TAM_MENSAJE_MAX + 1];
static int rx_largo_esperado = -1;          // -1 = no hay mensaje a medias
static bool rx_descartando;                 // mensaje demasiado grande: tirar sus trozos
static char respuesta[768];

bool enlace_api_conectado(void)
{
    return eventos && (xEventGroupGetBits(eventos) & BIT_AUTORIZADO);
}

static uint32_t ahora_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* ---------------------------------------------------------------------------
 *  Token de la máquina: POST /machine_rt/token_machine
 * ------------------------------------------------------------------------- */

// application/x-www-form-urlencoded: una contraseña con '&' o '=' rompería el formulario.
static void urlencode(const char *entrada, char *salida, size_t tam)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (; *entrada && n + 4 < tam; entrada++) {
        unsigned char c = (unsigned char)*entrada;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'
            || c == '.' || c == '~') {
            salida[n++] = (char)c;
        } else {
            salida[n++] = '%';
            salida[n++] = hex[c >> 4];
            salida[n++] = hex[c & 15];
        }
    }
    salida[n] = '\0';
}

// codigo: HTTP de la respuesta, o -1 si no hubo conexión (WiFi, DNS, túnel o API apagada).
static bool pedir_token(int *codigo)
{
    *codigo = -1;
    char url[128], usuario[96], clave[192], cuerpo[320];
    static char resp[640];               // solo la usa tarea_enlace
    static char nuevo[sizeof(token)];    // el token vigente no se toca hasta tener el nuevo entero
    snprintf(url, sizeof(url), ESQUEMA_HTTP "://%s:%d/machine_rt/token_machine", CONFIG_DRON_API_HOST,
             CONFIG_DRON_API_PORT);
    urlencode(CONFIG_DRON_MACHINE_NAME, usuario, sizeof(usuario));
    urlencode(cred.maquina_pass, clave, sizeof(clave));
    int largo = snprintf(cuerpo, sizeof(cuerpo), "username=%s&password=%s", usuario, clave);

    esp_http_client_config_t cfg = {
        .url = url, .method = HTTP_METHOD_POST, .timeout_ms = 10000, .crt_bundle_attach = CRT_BUNDLE,
    };
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    if (http == NULL) {   // sin memoria (L5-14): se reintenta como un fallo de red
        ESP_LOGE(TAG, "sin memoria para el cliente HTTP del token");
        return false;
    }
    esp_http_client_set_header(http, "Content-Type", "application/x-www-form-urlencoded");
    bool ok = false;
    if (esp_http_client_open(http, largo) == ESP_OK && esp_http_client_write(http, cuerpo, largo) == largo
        && esp_http_client_fetch_headers(http) >= 0) {
        *codigo = esp_http_client_get_status_code(http);
        int n = esp_http_client_read_response(http, resp, sizeof(resp) - 1);
        n = n > 0 ? n : 0;
        resp[n] = '\0';
        json_trozo_t obj;
        ok = *codigo == 200 && json_objeto_completo(resp, (size_t)n, &obj)
             && json_campo_texto(obj, "token", nuevo, sizeof(nuevo));
        if (ok) {
            taskENTER_CRITICAL(&candado_token);
            memcpy(token, nuevo, sizeof(token));
            taskEXIT_CRITICAL(&candado_token);
        }
        if (!ok && *codigo == 503) {
            ESP_LOGW(TAG, "la API está en línea pero su base de datos no (HTTP 503)");
        } else if (!ok) {
            ESP_LOGE(TAG, "la API rechazó a la máquina '%s' (HTTP %d): %s", CONFIG_DRON_MACHINE_NAME, *codigo, resp);
        }
    } else {
        ESP_LOGE(TAG, "no se pudo conectar a %s", url);
    }
    esp_http_client_cleanup(http);
    return ok;
}

/*
 * Cuánto esperar antes de volver a pedir el token.
 *   intento:     0 en el primer fallo, 1 en el segundo, ...
 *   codigo_http: -1 sin conexión · 503 API viva sin base de datos (MongoDB caído)
 *                401 máquina o contraseña mal (Kconfig) · 502/504 el túnel no llega a la PC
 * Antes era siempre 5 s: con la API colgada, el dron insistía cada ~20 s durante horas
 * y cada intento ocupaba un hilo de la API 30 s.
 */
#define TOKEN_ESPERA_MIN_MS 5000
#define TOKEN_ESPERA_MAX_MS 60000
static uint32_t espera_reintento_token_ms(int intento, int codigo_http)
{
    // 401/403: nombre o contraseña de la máquina mal en Kconfig. Reintentar rápido no lo arregla
    // (y llena el log de la API); se insiste cada minuto por si la dan de alta en el panel.
    if (codigo_http == 401 || codigo_http == 403) return TOKEN_ESPERA_MAX_MS;
    // Resto (-1 sin conexión, 503 sin base, 502/504 túnel): 5, 10, 20, 40, 60, 60... s.
    // El tope de desplazamiento evita que 5000 << intento se desborde con muchos intentos.
    uint32_t espera = TOKEN_ESPERA_MIN_MS << (intento < 4 ? intento : 4);
    if (espera > TOKEN_ESPERA_MAX_MS) espera = TOKEN_ESPERA_MAX_MS;
    // Hasta 1 s al azar: si se cae la API, los drones no reintentan todos en el mismo instante.
    return espera + esp_random() % 1000;
}

static void guardar_pid_pendiente(void);

/* Espera "ms" sin dejar de guardar un PID pendiente (L5-10): sin API, el dron
 * desarmado debe guardar igual lo que el panel aplicó antes del corte. */
static void esperar_atendiendo(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += PASO_ESPERA_MS) {
        guardar_pid_pendiente();
        vTaskDelay(pdMS_TO_TICKS(PASO_ESPERA_MS));
    }
}

static void esperar_wifi(void)
{
    for (int i = 0; !net_wifi_wait_connected(PASO_ESPERA_MS); i++) {
        guardar_pid_pendiente();
        if (i % 100 == 99) ESP_LOGW(TAG, "esperando WiFi \"%s\"...", cred.wifi_ssid);
    }
}

// Bloquea hasta tener token. Solo la llama tarea_enlace (el dron ya está en failsafe sin enlace).
static void obtener_token(void)
{
    for (int intento = 0;; intento++) {
        int codigo;
        if (pedir_token(&codigo)) return;
        const uint32_t espera = espera_reintento_token_ms(intento, codigo);
        ESP_LOGW(TAG, "token: intento %d falló (HTTP %d), reintento en %lu ms", intento + 1, codigo,
                 (unsigned long)espera);
        esperar_atendiendo(espera);
    }
}

/* ---------------------------------------------------------------------------
 *  Envío
 * ------------------------------------------------------------------------- */

/* Envía por el cliente vigente sin que nadie lo destruya a mitad (L5-06). Devuelve lo
 * de esp_websocket_client_send_text, o -1 si no hay cliente, no está conectado o el
 * mensaje no cupo en su búfer (largo < 0). */
static int enviar(const char *texto, int largo)
{
    if (largo < 0) {
        ESP_LOGE(TAG, "mensaje demasiado largo para su búfer: no se envía");
        return -1;
    }
    if (largo == 0 || candado_ws == NULL) return -1;
    xSemaphoreTake(candado_ws, portMAX_DELAY);
    esp_websocket_client_handle_t c = uso_tomar(&cliente_ws);
    xSemaphoreGive(candado_ws);
    if (c == NULL) return -1;
    // Fuera del candado: un envío lento (hasta TIMEOUT_ENVIO) no frena a las demás tareas.
    const int r = esp_websocket_client_is_connected(c) ? esp_websocket_client_send_text(c, texto, largo, TIMEOUT_ENVIO)
                                                       : -1;
    xSemaphoreTake(candado_ws, portMAX_DELAY);
    uso_soltar(&cliente_ws);
    xSemaphoreGive(candado_ws);
    return r;
}

void enlace_api_enviar(const char *texto, int largo)
{
    enviar(texto, largo);
}

void enlace_api_copiar_token(char *salida, size_t tam)
{
    if (tam == 0) return;
    taskENTER_CRITICAL(&candado_token);
    strlcpy(salida, token, tam);
    taskEXIT_CRITICAL(&candado_token);
}

bool enlace_api_motores_activos(void)
{
    telemetria_vuelo_t t;
    vuelo_leer_telemetria(&t);
    return motores_activos_segun(&t);
}

/* El siguiente estado_dron lleva este motivo (rechazos que el núcleo 1 nunca ve). */
static void avisar_rechazo(const char *texto)
{
    ESP_LOGW(TAG, "%s", texto);
    taskENTER_CRITICAL(&candado_motivo);
    strlcpy(motivo_enlace, texto, sizeof(motivo_enlace));
    hay_motivo_enlace = true;
    taskEXIT_CRITICAL(&candado_motivo);
}

int enlace_api_url(char *salida, size_t tam, const char *ruta)
{
    int n = snprintf(salida, tam, ESQUEMA_HTTP "://%s:%d%s", CONFIG_DRON_API_HOST, CONFIG_DRON_API_PORT, ruta);
    return n < (int)tam ? n : -1;
}

static void responder_pid(bool guardado, const char *error, const char *extra)
{
    ganancias_pid_t copia[NUM_EJES_PID];
    taskENTER_CRITICAL(&candado_pid);
    memcpy(copia, pid_actual, sizeof(copia));
    taskEXIT_CRITICAL(&candado_pid);
    enviar(respuesta, armar_pid(respuesta, sizeof(respuesta), copia, guardado, error, extra));
}

static void responder_empuje(bool guardado, const char *error)
{
    enviar(respuesta, armar_empuje(respuesta, sizeof(respuesta), &tabla_actual, guardado, error));
}

/* ESC iniciados: esc_iniciar() devolvió ESP_OK (telemetria_vuelo_t.esc_ok) y el lazo
 * de vuelo corre sin ERROR (si el lazo murió, los pulsos ya no se actualizan). */
static bool esc_parecen_ok(const telemetria_vuelo_t *t)
{
    return t->esc_ok && t->lazo_hz > 0.0f && t->estado != VUELO_ERROR;
}

static void enviar_autoprueba(void)
{
    telemetria_vuelo_t t;
    estado_sensores_t sens;
    vuelo_leer_telemetria(&t);
    sensores_leer(&sens);
    const bool esc_ok = esc_parecen_ok(&t);
    ESP_LOGI(TAG, "autoprueba: IMU %s (%.0f Hz), ESC %s, barómetro %.1f Hz, GPS %.1f Hz%s, LiDAR %.0f Hz",
             t.imu_lista && t.lazo_hz >= 900.0f ? "OK" : "FALLA", (double)t.lazo_hz, esc_ok ? "OK" : "FALLA",
             (double)sens.baro.hz, (double)sens.gps.hz, sens.gps.fix ? " con fix" : "", (double)sens.lidar.hz);
    enviar(respuesta, armar_autoprueba(respuesta, sizeof(respuesta), &t, esc_ok, &sens));
}

/* ---------------------------------------------------------------------------
 *  Comandos del panel (tarea del WebSocket, núcleo 0)
 * ------------------------------------------------------------------------- */

/* paro_emergencia y desarmar NO se pueden perder: si la cola está llena (el
 * núcleo 1 la vacía cada 1 ms, así que sería algo muy raro) se reintenta un rato. */
static bool enviar_comando(const comando_vuelo_t *cmd, bool insistir)
{
    for (int i = 0; i <= (insistir ? REINTENTOS_PARO : 0); i++) {
        if (vuelo_enviar_comando(cmd)) return true;
        if (insistir) vTaskDelay(1);
    }
    ESP_LOGE(TAG, "cola de comandos llena: comando %d perdido", (int)cmd->tipo);
    return false;
}

static void nvs_liberar(void)
{
    xSemaphoreTake(candado_nvs, portMAX_DELAY);
    if (reservas_nvs > 0) reservas_nvs--;
    xSemaphoreGive(candado_nvs);
}

/* true = la flash queda reservada (motores parados y ningún armar/probar_motor/
 * calibrar_esc puede pasar hasta nvs_liberar). false = motores activos: no se escribe. */
static bool nvs_reservar(void)
{
    xSemaphoreTake(candado_nvs, portMAX_DELAY);
    reservas_nvs++;
    xSemaphoreGive(candado_nvs);
    vTaskDelay(pdMS_TO_TICKS(NVS_ESPERA_COLA_MS));   // lo ya encolado (armar, banco) ya se aplicó
    if (enlace_api_motores_activos()) {
        nvs_liberar();
        return false;
    }
    return true;
}

/* R5F-06/R6F-07: la última misión la abortó en tierra un panel que no la inició (ver
 * aviso_abortar_armar). Solo la tarea del WebSocket la lee y escribe. */
static aviso_abortar_t aviso_abortar;
/* R7F-09: último "modo" que este enlace encoló (para no adelantarse a la telemetría). */
#define MODO_ENCOLADO_MS 500u
static bool modo_encolado_hay;
static modo_t modo_encolado;
static uint32_t modo_encolado_ms;

/* armar, probar_motor y calibrar_esc: OTA, reservas de NVS, estado y dueño se miran
 * y el comando se encola BAJO candado_nvs (ver arriba y rechazo_previo en la parte 1). */
static void atender_comando_vigilado(json_trozo_t msg, const comando_vuelo_t *cmd)
{
    char from[TAM_FROM];
    leer_from(msg, from, sizeof(from));
    const uint32_t ahora = ahora_ms();
    xSemaphoreTake(candado_nvs, portMAX_DELAY);
    const bool armado = vuelo_esta_armado();
    const char *rechazo = rechazo_previo_ota(cmd, ota_en_curso(), reservas_nvs, armado, ota_version_sin_confirmar());
    if (rechazo == NULL && cmd->tipo == CMD_ARMAR && !armado) {
        telemetria_vuelo_t t;
        vuelo_leer_telemetria(&t);
        const bool reciente = modo_encolado_hay && (uint32_t)(ahora - modo_encolado_ms) < MODO_ENCOLADO_MS;
        rechazo = aviso_abortar_armar(&aviso_abortar, modo_para_aviso(t.modo, reciente, modo_encolado), from);
    }
    if (rechazo == NULL && cmd->tipo == CMD_ARMAR
        && dueno_pedir_armar(&dueno_palancas, armado, from, ahora) == ARMAR_OTRO_PENDIENTE) {
        rechazo = "armar: otro panel esta armando";
    }
    if (rechazo == NULL && enviar_comando(cmd, false) && cmd->tipo == CMD_ARMAR) {
        dueno_armar_encolado(&dueno_palancas, from, ahora);
    }
    xSemaphoreGive(candado_nvs);
    if (rechazo) avisar_rechazo(rechazo);
}

static void atender_pid(json_trozo_t msg)
{
    static ganancias_pid_t nuevas[NUM_EJES_PID];
    char error[96] = "";
    json_trozo_t pid;
    ganancias_pid_t actuales[NUM_EJES_PID];
    taskENTER_CRITICAL(&candado_pid);
    memcpy(actuales, pid_actual, sizeof(actuales));
    taskEXIT_CRITICAL(&candado_pid);

    if (!json_miembro(msg, "pid", &pid)) {
        responder_pid(false, "falta \"pid\"", NULL);
        return;
    }
    if (!parsear_pid(pid, actuales, nuevas, error, sizeof(error))) {
        ESP_LOGW(TAG, "PID rechazado: %s", error);
        responder_pid(false, error, NULL);   // no se aplica NADA
        return;
    }
    // L5-02: armado, solo el dueño, en banco y con saltos acotados.
    char from[TAM_FROM];
    leer_from(msg, from, sizeof(from));
    telemetria_vuelo_t t;
    vuelo_leer_telemetria(&t);
    dueno_resolver(&dueno_palancas, armado_segun_estado(t.estado), ahora_ms());
    if (!pid_permitido(&dueno_palancas, t.estado, t.modo, from, actuales, nuevas, error, sizeof(error))) {
        ESP_LOGW(TAG, "PID rechazado: %s", error);
        responder_pid(false, error, NULL);
        return;
    }
    comando_vuelo_t cmd = {.tipo = CMD_PID};
    memcpy(cmd.dato.pid, nuevas, sizeof(cmd.dato.pid));
    if (!enviar_comando(&cmd, false)) {
        responder_pid(false, "cola de comandos llena: reintenta", NULL);
        return;
    }
    taskENTER_CRITICAL(&candado_pid);
    memcpy(pid_actual, nuevas, sizeof(pid_actual));
    taskEXIT_CRITICAL(&candado_pid);

    // Escribir la flash congela los dos núcleos unos ms (ver ajustes_nvs.c): con
    // motores activos (armado en banco) el PID se APLICA ya, pero se guarda al desarmar.
    if (!nvs_reservar()) {
        taskENTER_CRITICAL(&candado_pid);
        pid_pendiente_guardar = true;
        taskEXIT_CRITICAL(&candado_pid);
        ESP_LOGI(TAG, "PID aplicado; se guardará en NVS al desarmar");
        responder_pid(false, NULL, "\"guardar_al_desarmar\":true");
        return;
    }
    esp_err_t err = ajustes_guardar_pid(nuevas);
    nvs_liberar();
    if (err == ESP_OK) {
        // Lo recién guardado ya incluye cualquier PID que hubiera quedado pendiente.
        taskENTER_CRITICAL(&candado_pid);
        pid_pendiente_guardar = false;
        taskEXIT_CRITICAL(&candado_pid);
    }
    ESP_LOGI(TAG, "PID aplicado%s", err == ESP_OK ? " y guardado" : "; NO se pudo guardar");
    responder_pid(err == ESP_OK, err == ESP_OK ? NULL : "aplicado, pero no se pudo guardar en NVS", NULL);
}

static void atender_empuje_guardar(json_trozo_t msg)
{
    static tabla_empuje_t nueva;
    char error[96] = "";
    json_trozo_t v;
    telemetria_vuelo_t t;
    vuelo_leer_telemetria(&t);
    if (t.estado != VUELO_DESARMADO) {
        responder_empuje(false, "solo con el dron DESARMADO");
        return;
    }
    if (!json_miembro(msg, "tabla_empuje", &v)) {
        responder_empuje(false, "falta \"tabla_empuje\"");
        return;
    }
    if (!parsear_tabla(v, &nueva, error, sizeof(error))) {
        ESP_LOGW(TAG, "tabla de empuje rechazada: %s", error);
        responder_empuje(false, error);
        return;
    }
    // Reserva la flash ANTES de aplicar: si no se puede guardar, tampoco se aplica.
    if (!nvs_reservar()) {
        responder_empuje(false, "solo con el dron DESARMADO y sin prueba de banco en marcha");
        return;
    }
    comando_vuelo_t cmd = {.tipo = CMD_EMPUJE};
    cmd.dato.tabla = nueva;
    if (!enviar_comando(&cmd, false)) {
        nvs_liberar();
        responder_empuje(false, "cola de comandos llena: reintenta");
        return;
    }
    tabla_actual = nueva;
    esp_err_t err = ajustes_guardar_empuje(&nueva);
    nvs_liberar();
    ESP_LOGI(TAG, "tabla de empuje aplicada%s (común %.0f g)", err == ESP_OK ? " y guardada" : "; NO guardada",
             (double)tabla_empuje_comun_g(&nueva));
    responder_empuje(err == ESP_OK, err == ESP_OK ? NULL : "aplicada, pero no se pudo guardar en NVS");
}

/* Misión vigente (solo la tarea del WebSocket): para que "abortar_mision" y los
 * eventos lleven su mission_number. */
static mision_t mision_recibida;
static long mision_activa_numero = -1;
static char mision_activa_tipo[12];

static void responder_mision(const char *evento, long numero, const char *tipo, int total, const char *motivo)
{
    enviar(respuesta, armar_evento_mision(respuesta, sizeof(respuesta), evento, numero, tipo, total, motivo));
}

/* R3F-11: "from" del panel que inició la misión activa. */
static char mision_from[TAM_FROM];

static bool mision_ajena(const char *from)
{
    return mision_activa_numero > 0 && strcmp(mision_from, from) != 0;
}
/* iniciar_mision (contrato §7): valida, arma la geocerca del núcleo 1 y responde
 * "iniciada" o "rechazada", siempre con mission_number. */
static void atender_mision(json_trozo_t msg)
{
    char error[96] = "";
    long numero = -1;
    json_trozo_t v;
    if (!json_miembro(msg, "mision", &v)) {
        responder_mision("rechazada", -1, NULL, -1, "falta \"mision\"");
        return;
    }
    if (!parsear_mision(v, &mision_recibida, &numero, error, sizeof(error))) {
        ESP_LOGW(TAG, "misión %ld rechazada: %s", numero, error);
        responder_mision("rechazada", numero, NULL, -1, error);
        return;
    }
    const mision_t *m = &mision_recibida;
    telemetria_vuelo_t t;
    vuelo_leer_telemetria(&t);
    char from[TAM_FROM];
    leer_from(msg, from, sizeof(from));
    const char *rechazo = rechazo_mision(true, m->demostracion, armado_segun_estado(t.estado), t.modo, false,
                                         mision_ajena(from));
    if (rechazo) {
        responder_mision("rechazada", m->mission_number, m->tipo, -1, rechazo);
        return;
    }
    geocerca_t g = {
        .activa = !m->demostracion,             // demostración (banco): sin geocerca, no hay GPS que exigir
        .mission_number = (uint32_t)m->mission_number,
        .home = m->home,
        .radio_m = m->geocerca_m,
        .altura_max_m = m->altura_max_m,
    };
    if (!vuelo_fijar_geocerca(&g)) {
        responder_mision("rechazada", m->mission_number, m->tipo, -1, "cola de comandos llena: reintenta");
        return;
    }
    mision_activa_numero = m->mission_number;
    strlcpy(mision_activa_tipo, m->tipo, sizeof(mision_activa_tipo));
    copiar_from(mision_from, from);
    aviso_abortar_borrar(&aviso_abortar);   /* R5F-06: vuelve a haber geocerca */
    ESP_LOGI(TAG, "misión %ld aceptada (%d waypoints%s, geocerca %.0f m, altura %.0f m)", m->mission_number,
             m->n_waypoints, m->demostracion ? ", demostración" : "", (double)m->geocerca_m, (double)m->altura_max_m);
    // Esta versión no navega sola: se pilota a mano con la geocerca vigilada a bordo.
    responder_mision("iniciada", m->mission_number, m->tipo, m->n_waypoints, "geocerca activa, pilotaje manual");
}

static void abortar_mision(json_trozo_t msg)
{
    char from[TAM_FROM];
    leer_from(msg, from, sizeof(from));
    telemetria_vuelo_t t;
    vuelo_leer_telemetria(&t);
    const bool armado = armado_segun_estado(t.estado);
    dueno_resolver(&dueno_palancas, armado, ahora_ms());
    const char *rechazo = rechazo_mision(false, false, armado, t.modo, strcmp(dueno_palancas.from, from) == 0,
                                         mision_ajena(from));
    if (rechazo) {
        avisar_rechazo(rechazo);
        return;
    }
    const geocerca_t g = {.activa = false, .mission_number = (uint32_t)(mision_activa_numero > 0 ? mision_activa_numero : 0)};
    if (!vuelo_fijar_geocerca(&g)) {
        avisar_rechazo("abortar_mision: cola llena, reintenta");
        return;
    }
    /* R5F-06: en tierra y por un panel que no la inició: el próximo armar (vuelo) avisa. */
    const bool ajena = !armado && mision_ajena(from);
    if (ajena) aviso_abortar_activar(&aviso_abortar);
    responder_mision("abortada", mision_activa_numero, mision_activa_tipo, -1,
                     armado ? "abortada; la geocerca se quita al aterrizar"
                            : (ajena ? "abortada por otro panel: armar pide confirmar"
                                     : "abortada desde el panel"));
    mision_activa_numero = -1;
    mision_activa_tipo[0] = '\0';
    mision_from[0] = '\0';
}

static void atender_comando(json_trozo_t msg, const char *accion)
{
    char error[96] = "";
    comando_vuelo_t cmd;
    const int simple = parsear_comando_vuelo(msg, accion, &cmd, error, sizeof(error));
    if (simple < 0) {
        ESP_LOGW(TAG, "comando %s inválido: %s", accion, error);
        return;
    }
    if (simple > 0) {
        if (cmd.tipo == CMD_ARMAR || cmd.tipo == CMD_PROBAR_MOTOR || cmd.tipo == CMD_CALIBRAR_ESC) {
            atender_comando_vigilado(msg, &cmd);
            return;
        }
        // El núcleo 1 decide si se acepta (condiciones de 5.8, banco + DESARMADO para
        // probar_motor/calibrar_esc...): es el único que conoce el estado en ese ms.
        // Si lo rechaza, pone el porqué en "motivo" y sale en estado_dron.
        if (enviar_comando(&cmd, cmd.tipo == CMD_PARO || cmd.tipo == CMD_DESARMAR) && cmd.tipo == CMD_MODO) {
            modo_encolado_hay = true;   /* R7F-09 */
            modo_encolado = cmd.dato.modo;
            modo_encolado_ms = ahora_ms();
        }
        return;
    }
    if (strcmp(accion, "pid") == 0) {
        atender_pid(msg);
    } else if (strcmp(accion, "pid_leer") == 0) {
        responder_pid(false, NULL, NULL);
    } else if (strcmp(accion, "empuje_guardar") == 0) {
        atender_empuje_guardar(msg);
    } else if (strcmp(accion, "empuje_leer") == 0) {
        responder_empuje(false, NULL);
    } else if (strcmp(accion, "iniciar_autoprueba") == 0) {
        enviar_autoprueba();
    } else if (strcmp(accion, "cero_altura") == 0) {
        // Lo atiende la tarea del barómetro en su siguiente vuelta (toma 64 muestras).
        // Armado no: cambiaría la altura de referencia en pleno vuelo (la tarea del
        // barómetro también lo ignora; aquí además se avisa por qué).
        if (vuelo_esta_armado()) {
            avisar_rechazo("cero_altura: solo desarmado");
        } else {
            sensores_pedir_cero_altura();
        }
    } else if (strcmp(accion, "iniciar_mision") == 0) {
        atender_mision(msg);
    } else if (strcmp(accion, "abortar_mision") == 0) {
        abortar_mision(msg);
    } else if (strcmp(accion, "ota") == 0) {
        // ota_iniciar() rechaza con motores activos (armado o banco), sin TLS o con
        // versión no mayor que la instalada fuera de banco, y avisa al panel.
        char ruta[96], version[32], sha[72] = "";
        long tam = 0;
        if (json_campo_texto(msg, "url", ruta, sizeof(ruta)) && json_campo_texto(msg, "version", version, sizeof(version))) {
            json_campo_entero(msg, "size", &tam);
            // "sha256" es opcional (la API lo guarda; si lo manda, ota_dron.c lo verifica).
            json_trozo_t vsha;
            const bool hay_sha = json_miembro(msg, "sha256", &vsha);
            if (hay_sha && !json_texto(vsha, sha, sizeof(sha))) strlcpy(sha, "x", sizeof(sha));   // -> inválido
            ota_iniciar(ruta, version, (int)tam, hay_sha ? sha : NULL);
        } else {
            ESP_LOGW(TAG, "ota sin url o version");
        }
    } else {
        ESP_LOGW(TAG, "acción desconocida: %s", accion);
    }
}

/* Un mensaje de texto completo de la API. */
static void atender_texto(const char *texto, size_t largo)
{
    json_trozo_t msg;
    char tipo[24], accion[32];
    if (!json_objeto_completo(texto, largo, &msg)) {
        ESP_LOGW(TAG, "mensaje que no es un objeto JSON válido (%u B): se ignora", (unsigned)largo);
        return;
    }
    if (!json_campo_texto(msg, "tipo", tipo, sizeof(tipo))) return;

    if (strcmp(tipo, "control") == 0) {
        // Palancas a 10 Hz: lo más frecuente, va primero y sin log (saturaría la consola).
        json_trozo_t ejes;
        palancas_t p;
        if (json_campo_texto(msg, "action", accion, sizeof(accion)) && strcmp(accion, "movimiento") == 0
            && json_miembro(msg, "ejes", &ejes) && parsear_palancas(ejes, &p)) {
            // Armado, solo las del panel que armó (si no, otro panel tapa el failsafe).
            char from[TAM_FROM];
            leer_from(msg, from, sizeof(from));
            if (palancas_del_dueno(&dueno_palancas, vuelo_esta_armado(), from, ahora_ms())) {
                p.t_ms = ahora_ms();
                vuelo_publicar_palancas(&p);
            }
        }
    } else if (strcmp(tipo, "comando") == 0 && json_campo_texto(msg, "action", accion, sizeof(accion))) {
        ESP_LOGI(TAG, "comando del panel: %s", accion);
        atender_comando(msg, accion);
    } else if (strcmp(tipo, "auth_ok") == 0) {
        ESP_LOGI(TAG, "token aceptado: empieza la telemetría");
        xEventGroupSetBits(eventos, BIT_AUTORIZADO);
        vuelo_publicar_enlace(true);
        forzar_estado_dron = true;   // tarea_enlace lo manda antes de la siguiente telemetría
        ota_al_autorizar();          // si veníamos de una OTA: llega a la API (falta la salud, ota_dron.c)
    } else if (strcmp(tipo, "error") == 0) {
        ESP_LOGW(TAG, "la API respondió: %.*s", (int)largo, texto);
    }
}

/* El cliente entrega un mensaje grande en VARIOS eventos DATA (trozos de hasta
 * buffer_size): payload_len es el total y payload_offset dónde va este trozo.
 * Se juntan en rx_mensaje; uno de más de TAM_MENSAJE_MAX se descarta completo
 * (mejor nada que medio JSON). */
static void recibir_trozo(const esp_websocket_event_data_t *d)
{
    if (d->payload_offset == 0) {
        rx_descartando = d->payload_len > TAM_MENSAJE_MAX || d->payload_len < 0;
        rx_largo_esperado = rx_descartando ? -1 : d->payload_len;
        if (rx_descartando) ESP_LOGW(TAG, "mensaje de %d B (> %d): se descarta", d->payload_len, TAM_MENSAJE_MAX);
    }
    if (rx_descartando || rx_largo_esperado < 0) return;   // trozo de un mensaje descartado o perdido
    if (d->payload_len != rx_largo_esperado || d->payload_offset < 0 || d->data_len < 0
        || d->payload_offset + d->data_len > rx_largo_esperado) {
        ESP_LOGW(TAG, "trozo de WebSocket fuera de orden: se descarta el mensaje");
        rx_largo_esperado = -1;
        return;
    }
    memcpy(rx_mensaje + d->payload_offset, d->data_ptr, (size_t)d->data_len);
    if (d->payload_offset + d->data_len == rx_largo_esperado) {
        rx_mensaje[rx_largo_esperado] = '\0';
        const int largo = rx_largo_esperado;
        rx_largo_esperado = -1;
        atender_texto(rx_mensaje, (size_t)largo);
    }
}

static void al_evento_ws(void *arg, esp_event_base_t base, int32_t id, void *datos)
{
    esp_websocket_event_data_t *d = datos;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED: {
        // Verificación inicial: el token tiene que ser el PRIMER mensaje (la API espera 5 s).
        static char copia[sizeof(token)];
        static char primero[sizeof(token) + 16];
        enlace_api_copiar_token(copia, sizeof(copia));
        int n = snprintf(primero, sizeof(primero), "{\"token\":\"%s\"}", copia);
        rx_largo_esperado = -1;
        rx_descartando = false;
        if (n > 0 && n < (int)sizeof(primero)) enviar(primero, n);
        break;
    }
    case WEBSOCKET_EVENT_DATA:
        if (d->op_code == 0x1) {
            recibir_trozo(d);
        } else if (d->op_code == 0x0) {
            // Continuación de un mensaje partido en varios FRAMES (FIN = 0). Starlette
            // (la API) no los usa; si llegara, se descarta en vez de mezclar textos.
            ESP_LOGW(TAG, "frame de continuación no soportado: se descarta");
            rx_largo_esperado = -1;
        } else if (d->op_code == 0x8 && d->data_len >= 2) {
            int codigo = ((uint8_t)d->data_ptr[0] << 8) | (uint8_t)d->data_ptr[1];
            ESP_LOGW(TAG, "la API cerró la conexión (código %d)", codigo);
            if (codigo == 1008) {  // policy violation = token inválido o vencido (dura 24 h)
                xEventGroupSetBits(eventos, BIT_TOKEN_MALO);
            }
        }
        break;
    case WEBSOCKET_EVENT_CLOSED:
        xEventGroupSetBits(eventos, BIT_CERRADO);   // ver REINTENTO_CIERRE_MS
        /* fallthrough */
    case WEBSOCKET_EVENT_DISCONNECTED:
        // Plan 5.8: perder el WebSocket = failsafe YA (no esperar 1 s de silencio).
        xEventGroupClearBits(eventos, BIT_AUTORIZADO);
        vuelo_publicar_enlace(false);
        break;
    default:
        break;
    }
}

static void iniciar_websocket(void)
{
    char uri[128];
    snprintf(uri, sizeof(uri), ESQUEMA_WS "://%s:%d/ws/machine", CONFIG_DRON_API_HOST, CONFIG_DRON_API_PORT);
    const esp_websocket_client_config_t cfg = {
        .uri = uri,
        .crt_bundle_attach = CRT_BUNDLE,
        .task_stack = 8192,            // con TLS el handshake de mbedTLS pide bastante pila
        .task_prio = PRIORIDAD_ENLACE,
        // Fijada al núcleo 0: sin esto el cliente crea su tarea sin afinidad y el
        // TLS podría caer en el núcleo 1, el del lazo de vuelo.
        .task_core_id_set = true,
        .task_core_id = NUCLEO_SISTEMA,
        // Un comando de hasta TAM_MENSAJE_MAX cabe en un solo evento (menos trozos).
        .buffer_size = TAM_TELEMETRIA,   // la telemetría sale en UNA trama; los entrantes (hasta TAM_MENSAJE_MAX) llegan en trozos
        .reconnect_timeout_ms = 3000,  // se reconecta solo y vuelve a mandar el token
        .network_timeout_ms = 10000,
        .ping_interval_sec = 10,
    };
    esp_websocket_client_handle_t c = esp_websocket_client_init(&cfg);
    if (c == NULL) {
        ESP_LOGE(TAG, "sin memoria para el cliente WebSocket");
        return;   // el vigilante de tarea_enlace lo reintenta
    }
    esp_websocket_register_events(c, WEBSOCKET_EVENT_ANY, al_evento_ws, NULL);
    // Se publica ANTES de start: el evento CONNECTED ya envía el token por enviar().
    xSemaphoreTake(candado_ws, portMAX_DELAY);
    cliente_ws.cliente = c;
    xSemaphoreGive(candado_ws);
    if (esp_websocket_client_start(c) != ESP_OK) {
        ESP_LOGE(TAG, "no arrancó el cliente WebSocket: lo reintenta el vigilante");
        return;
    }
    ESP_LOGI(TAG, "conectando a %s como '%s'", uri, CONFIG_DRON_MACHINE_NAME);
}

/* Retira el cliente (ya nadie lo puede tomar), espera a que terminen los envíos que
 * lo tenían (cada uno dura como mucho TIMEOUT_ENVIO) y SOLO entonces lo destruye. */
static void destruir_websocket(void)
{
    xSemaphoreTake(candado_ws, portMAX_DELAY);
    esp_websocket_client_handle_t c = uso_retirar(&cliente_ws);
    xSemaphoreGive(candado_ws);
    if (c == NULL) return;
    for (;;) {
        xSemaphoreTake(candado_ws, portMAX_DELAY);
        const bool libre = uso_libre(&cliente_ws);
        xSemaphoreGive(candado_ws);
        if (libre) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    esp_websocket_client_destroy(c);
}

/* ---------------------------------------------------------------------------
 *  Tarea del enlace (núcleo 0, prioridad baja)
 * ------------------------------------------------------------------------- */

/* estado_dron al autorizar y cada vez que el núcleo 1 cambia estado/modo
 * ("cambios") o el texto de "motivo" (un rechazo no siempre cambia el estado). */
static void revisar_estado_dron(const telemetria_vuelo_t *t, uint32_t *ultimo_cambios, char *ultimo_motivo,
                                size_t tam_motivo)
{
    static char m[TAM_ESTADO_DRON];
    static estado_sensores_t sens;
    static telemetria_vuelo_t copia;
    bool propio = false;
    taskENTER_CRITICAL(&candado_motivo);
    if (hay_motivo_enlace) {
        copia = *t;
        memcpy(copia.motivo, motivo_enlace, sizeof(copia.motivo));
        hay_motivo_enlace = false;
        propio = true;
    }
    taskEXIT_CRITICAL(&candado_motivo);
    const bool motivo_cambio = strncmp(ultimo_motivo, t->motivo, tam_motivo) != 0;
    if (!propio && !forzar_estado_dron && t->cambios == *ultimo_cambios && !motivo_cambio) return;
    forzar_estado_dron = false;
    *ultimo_cambios = t->cambios;
    strncpy(ultimo_motivo, t->motivo, tam_motivo - 1);
    ultimo_motivo[tam_motivo - 1] = '\0';
    sensores_leer(&sens);
    enviar(m, armar_estado_dron(m, sizeof(m), propio ? &copia : t, &sens, ota_version_actual(),
                                CONFIG_DRON_MACHINE_NAME, CON_BATERIA, CON_OTA));
}

/* PID que llegó armado: se guarda en cuanto el dron está desarmado. */
static void guardar_pid_pendiente(void)
{
    ganancias_pid_t copia[NUM_EJES_PID];
    taskENTER_CRITICAL(&candado_pid);
    const bool pendiente = pid_pendiente_guardar;
    memcpy(copia, pid_actual, sizeof(copia));
    taskEXIT_CRITICAL(&candado_pid);
    if (!pendiente || enlace_api_motores_activos() || !nvs_reservar()) return;

    esp_err_t err = ajustes_guardar_pid(copia);
    nvs_liberar();
    taskENTER_CRITICAL(&candado_pid);
    // Si mientras se guardaba llegó otro PID, sigue pendiente (se guarda el nuevo luego).
    if (err == ESP_OK && memcmp(copia, pid_actual, sizeof(copia)) == 0) pid_pendiente_guardar = false;
    taskEXIT_CRITICAL(&candado_pid);
    ESP_LOGI(TAG, "PID pendiente %s", err == ESP_OK ? "guardado en NVS" : "NO se pudo guardar");
    if (err == ESP_OK) {
        // Aviso al panel: ahora sí "guardado": true. Búfer propio: "respuesta" es de
        // la tarea del WebSocket y esta es tarea_enlace (podrían escribir a la vez).
        static char aviso[512];
        enviar(aviso, armar_pid(aviso, sizeof(aviso), copia, true, NULL, NULL));
    }
}

static void tarea_enlace(void *arg)
{
    if (cred.wifi_ssid[0] == '\0') {
        // Sin red configurada (ni Kconfig ni partición "cred"): el dron vuela sin panel
        // (no se puede armar sin enlace). Nada de abort(): reiniciar en bucle no ayuda.
        ESP_LOGE(TAG, "sin WiFi configurado: ni DRON_WIFI_SSID ni la partición \"cred\" (PROTOCOLO.md §6)");
        vTaskDelete(NULL);
        return;
    }
    const net_wifi_config_t wifi = {
        .ssid = cred.wifi_ssid,
        .password = cred.wifi_pass,
        .ssid2 = cred.wifi_ssid2,                 // "" = solo la primera
        .password2 = cred.wifi_pass2,
        .hostname = CONFIG_DRON_MACHINE_NAME,
    };
    ESP_ERROR_CHECK(net_wifi_start(&wifi));
    esperar_wifi();
    arranque_id ^= esp_random();   // R4F-06: con la RF activa el RNG del S3 es aleatorio de verdad
    if (arranque_id == 0) arranque_id = 1;
    obtener_token();
    iniciar_websocket();

    static char mensaje[TAM_TELEMETRIA];
    static telemetria_vuelo_t t;
    static estado_sensores_t sens;
    uint32_t ultimo_cambios = 0;
    static char ultimo_motivo[sizeof(t.motivo)];
    const TickType_t periodo = pdMS_TO_TICKS(1000 / CONFIG_DRON_TELEMETRIA_HZ);
    TickType_t siguiente = xTaskGetTickCount();
    TickType_t ultimo_conectado = xTaskGetTickCount();

    for (;;) {
        vTaskDelayUntil(&siguiente, periodo);

        // L5-10: el PID aplicado armado se guarda al desarmar AUNQUE no haya enlace
        // (failsafe -> desarme -> batería fuera sin que vuelva la API).
        guardar_pid_pendiente();

        // Vigilante del enlace (decidir_vigilante, parte 1): medido en la placa, tras
        // horas con la API caída el cliente dejó de reintentar; tras un cierre limpio
        // no reintenta; con 1008 hace falta otro token. En los tres casos: destruir
        // el cliente, UN token nuevo y cliente nuevo.
        const EventBits_t bits = xEventGroupGetBits(eventos);
        const bool autorizado = (bits & BIT_AUTORIZADO) != 0;
        if (autorizado) ultimo_conectado = xTaskGetTickCount();
        const uint32_t sin_ms = (uint32_t)((xTaskGetTickCount() - ultimo_conectado) * portTICK_PERIOD_MS);
        if (decidir_vigilante(autorizado, (bits & BIT_CERRADO) != 0, (bits & BIT_TOKEN_MALO) != 0, sin_ms)
            == VIGILANTE_RECREAR) {
            if (bits & BIT_TOKEN_MALO) {
                ESP_LOGW(TAG, "la API rechazó el token: token nuevo y cliente nuevo");
            } else if (bits & BIT_CERRADO) {
                ESP_LOGW(TAG, "la API cerró el WebSocket: recreando el cliente");
            } else {
                ESP_LOGW(TAG, "%u s sin conexión con la API: reiniciando el cliente WebSocket",
                         (unsigned)(SIN_CONEXION_MAX_MS / 1000));
            }
            // Ya estaba en failsafe (DISCONNECTED), pero se repite por si el
            // cliente murió sin llegar a avisar.
            vuelo_publicar_enlace(false);
            destruir_websocket();
            // Sin cliente ya no llegan eventos: los bits se limpian una sola vez aquí.
            xEventGroupClearBits(eventos, BIT_CERRADO | BIT_TOKEN_MALO | BIT_AUTORIZADO);
            esperar_wifi();
            obtener_token();
            iniciar_websocket();
            ultimo_conectado = siguiente = xTaskGetTickCount();
            continue;
        }
        if (!autorizado) continue;

        vuelo_leer_telemetria(&t);
        ota_revisar_confirmacion(&t);
        revisar_estado_dron(&t, &ultimo_cambios, ultimo_motivo, sizeof(ultimo_motivo));

        sensores_leer(&sens);
        int n = armar_telemetria(mensaje, sizeof(mensaje), &t, &sens, net_wifi_get_rssi(), CON_BATERIA);
        if (n < 0) {
            ESP_LOGE(TAG, "la telemetría no cabe en %d B: no se envía", TAM_TELEMETRIA);
        } else if (enviar(mensaje, n) < 0) {
            ESP_LOGW(TAG, "no se pudo enviar la telemetría");
        }
        // Si el envío tardó más de un periodo, no "recuperar" los perdidos con una
        // ráfaga: se sigue desde ahora (el panel solo quiere el dato más reciente).
        if (xTaskGetTickCount() - siguiente > periodo) siguiente = xTaskGetTickCount();
    }
}

/* Kconfig y, encima, lo que haya en la partición "cred" (L5-07). */
static void cargar_credenciales(void)
{
    strlcpy(cred.wifi_ssid, CONFIG_DRON_WIFI_SSID, sizeof(cred.wifi_ssid));
    strlcpy(cred.wifi_pass, CONFIG_DRON_WIFI_PASSWORD, sizeof(cred.wifi_pass));
    strlcpy(cred.wifi_ssid2, CONFIG_DRON_WIFI_SSID_2, sizeof(cred.wifi_ssid2));
    strlcpy(cred.wifi_pass2, CONFIG_DRON_WIFI_PASSWORD_2, sizeof(cred.wifi_pass2));
    strlcpy(cred.maquina_pass, CONFIG_DRON_MACHINE_PASSWORD, sizeof(cred.maquina_pass));
    const int n = ajustes_leer_credenciales(&cred);
    if (n > 0) {
        ESP_LOGI(TAG, "credenciales: %d campo(s) de la partición \"cred\" (no viajan en el .bin)", n);
    } else if (CONFIG_DRON_MACHINE_PASSWORD[0] != '\0' || CONFIG_DRON_WIFI_PASSWORD[0] != '\0') {
        ESP_LOGW(TAG, "credenciales compiladas en el firmware (Kconfig): viajan en cada .bin de OTA, "
                      "ver PROTOCOLO.md §6");
    }
}

void enlace_api_iniciar(void)
{
    // R4F-06: contador de encendidos (NVS); el aleatorio se mezcla tras conectar el WiFi.
    arranque_id = ajustes_contar_arranque() * 2654435761u;
    // Lo que tiene el núcleo 1 al arrancar (main.c le pasa lo mismo de NVS):
    // pid_leer y empuje_leer responden con esto y los "pid" parciales se mezclan aquí.
    ajustes_leer_pid(pid_actual);
    ajustes_leer_empuje(&tabla_actual);
    cargar_credenciales();
    eventos = xEventGroupCreate();
    candado_nvs = xSemaphoreCreateMutex();
    candado_ws = xSemaphoreCreateMutex();
    // 6 KB: el envío cifra (TLS) dentro de esta tarea.
    xTaskCreatePinnedToCore(tarea_enlace, "enlace", 6144, NULL, PRIORIDAD_ENLACE, NULL, NUCLEO_SISTEMA);
}

#endif /* ENLACE_API_PRUEBA_PC */
