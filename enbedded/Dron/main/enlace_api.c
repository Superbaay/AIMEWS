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
#include "mezclador.h"
#include "pid.h"
#include "sensores.h"
#include "vuelo_estado.h"

/* ===========================================================================
 *  PARTE 1 — funciones puras
 * ======================================================================== */

#define TAM_MENSAJE_MAX     1024    /* PROTOCOLO.md §5: mensajes entrantes de hasta 1024 B */
#define TAM_TELEMETRIA      2048    /* PROTOCOLO.md §2.2: ~1.1 KB real con GPS+baro+LiDAR; 2 KB cubre el peor caso */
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

/* Número JSON finito. Se copia a un búfer corto porque strtof necesita '\0' y así
 * no lee más allá del trozo. "true", "null", "1e999" (infinito) o "nan" -> false. */
static bool json_numero(json_trozo_t v, float *salida)
{
    const size_t largo = (size_t)(v.fin - v.ini);
    char buf[32];
    if (largo == 0 || largo >= sizeof(buf)) return false;
    if (!(*v.ini == '-' || (*v.ini >= '0' && *v.ini <= '9'))) return false;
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
    if (!(*v.ini == '-' || (*v.ini >= '0' && *v.ini <= '9'))) return false;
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
        // Tope sin hélices (contratos.h). El núcleo 1 lo vuelve a limitar: dos candados.
        cmd->dato.motor.us = (uint16_t)(us > (long)BANCO_MOTOR_US_MAX ? (long)BANCO_MOTOR_US_MAX : us);
    } else if (strcmp(accion, "calibrar_esc") == 0) {
        char paso[8];
        cmd->tipo = CMD_CALIBRAR_ESC;
        if (!json_campo_texto(msg, "paso", paso, sizeof(paso))) {
            snprintf(error, tam_error, "calibrar_esc: falta \"paso\"");
            return -1;
        }
        if (strcmp(paso, "max") == 0) {
            cmd->dato.calibrar = CAL_MAX;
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
 *  Dueño de las palancas (revisión 1R, hallazgo 1)
 *
 *  Dos paneles abiertos sobre el mismo dron mandan palancas los dos (10 Hz, aunque
 *  estén en 0). Si se intercalan, los ceros del panel olvidado anulan al piloto y,
 *  peor, si el piloto se cae los paquetes del otro mantienen ms_sin_control < 300 ms
 *  y el failsafe NUNCA salta. Por eso:
 *    - el "from" del comando "armar" que se manda al núcleo 1 queda como DUEÑO;
 *    - mientras el dron está armado (ARMADO o FAILSAFE) solo se publican las
 *      palancas con ese mismo "from"; las demás se tiran sin tocar el failsafe;
 *    - desarmado se aceptan de cualquiera (el núcleo 1 las necesita para la
 *      condición "potencia en 0" al armar) y el dueño deja de aplicarse; el
 *      siguiente "armar" lo reemplaza.
 *  Un "armar" que llega YA armado no cambia el dueño (el núcleo 1 lo rechaza y
 *  otro panel no debe poder robarse las palancas así). "paro_emergencia" y
 *  "desarmar" se aceptan de cualquiera: cortar siempre debe ser posible.
 *  Mensaje sin "from" (o ilegible) = "" : solo coincide con un armar sin "from".
 *  Dos pestañas del MISMO usuario comparten "from": eso lo resuelve el panel.
 * ------------------------------------------------------------------------- */

#define TAM_FROM 64

typedef struct {
    char from[TAM_FROM];
} dueno_palancas_t;

/* El "from" del mensaje, o "" si falta, no es texto o no cabe. */
static void leer_from(json_trozo_t msg, char *from, size_t tam)
{
    if (!json_campo_texto(msg, "from", from, tam)) from[0] = '\0';
}

/* Al mandar "armar" al núcleo 1. armado = el dron YA está armado en este momento. */
static void dueno_al_armar(dueno_palancas_t *d, bool armado, const char *from)
{
    if (armado) return;
    strncpy(d->from, from, sizeof(d->from) - 1);
    d->from[sizeof(d->from) - 1] = '\0';
}

/* ¿Se publican estas palancas? */
static bool palancas_del_dueno(const dueno_palancas_t *d, bool armado, const char *from)
{
    return !armado || strcmp(d->from, from) == 0;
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

static const char *nombre_estado(estado_vuelo_t e)
{
    return (unsigned)e < sizeof(nombres_estado) / sizeof(nombres_estado[0]) ? nombres_estado[e] : "ERROR";
}

static const char *nombre_modo(modo_t m)
{
    return (unsigned)m < sizeof(nombres_modo) / sizeof(nombres_modo[0]) ? nombres_modo[m] : "vuelo";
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
        if (e->gps.fix) {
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
static int armar_estado_dron(char *m, size_t tam, const telemetria_vuelo_t *t, const estado_sensores_t *sens,
                             const char *version, const char *maquina, bool con_bateria)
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
                  "\"ota\"%s],\"armado\":", baro ? ",\"cero_altura\"" : "");
    sj_bool(&s, armado_segun_estado(t->estado));
    sj_printf(&s, ",\"estado\":");
    sj_texto(&s, nombre_estado(t->estado));
    sj_printf(&s, ",\"modo\":");
    sj_texto(&s, nombre_modo(t->modo));
    sj_printf(&s, ",\"motivo\":");
    // motivo es un char[48] escrito por el núcleo 1: se limita por si no trae '\0'.
    char motivo[sizeof(t->motivo)];
    memcpy(motivo, t->motivo, sizeof(motivo));
    motivo[sizeof(motivo) - 1] = '\0';
    sj_texto(&s, motivo);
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
#define SIN_CONEXION_MAX_MS 60000   // vigilante del enlace (ver tarea_enlace)
#define REINTENTOS_PARO     20      // paro/desarmar: reintentos de 1 ms si la cola está llena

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

#define BIT_AUTORIZADO    BIT0   // la API respondió auth_ok
#define BIT_TOKEN_MALO    BIT1   // la API cerró con 1008: pedir otro token
#define BIT_CERRADO       BIT2   // el SERVIDOR cerró el WebSocket (WEBSOCKET_EVENT_CLOSED)
// Medido en la placa (27-nov-2026): tras un cierre limpio del servidor (reinicio de la
// API, conexión reemplazada) esp_websocket_client NO reintenta solo; esperaba al
// vigilante de 60 s. Con BIT_CERRADO el cliente se recrea a los REINTENTO_CIERRE_MS.
#define REINTENTO_CIERRE_MS 3000

static EventGroupHandle_t eventos;
static esp_websocket_client_handle_t ws;
static char token[512];

/* Copia del enlace de lo que tiene el núcleo 1. Solo las toca la tarea del
 * WebSocket (los comandos llegan todos por ahí) y, para el PID pendiente,
 * tarea_enlace bajo "candado_pid". */
static ganancias_pid_t pid_actual[NUM_EJES_PID];
static tabla_empuje_t tabla_actual;
static bool pid_pendiente_guardar;          // llegó un PID con el dron armado: se guarda al desarmar
static portMUX_TYPE candado_pid = portMUX_INITIALIZER_UNLOCKED;
static volatile bool forzar_estado_dron;    // auth_ok: mandar estado_dron en el próximo ciclo

/* Dueño de las palancas (ver "Dueño de las palancas" en la parte 1). Solo lo toca
 * la tarea del WebSocket: armar y palancas llegan las dos por ahí. */
static dueno_palancas_t dueno_palancas;

/* Escritura en NVS en curso (revisión 1R, hallazgo 2). Escribir la flash congela
 * el núcleo 1 decenas de ms; con motores activos eso es > LAZO_ATRASO_MAX_MS ->
 * ERROR. "Mirar si está armado y luego escribir" no basta: un "armar" podría
 * colarse entre las dos cosas (el guardado del PID pendiente corre en otra tarea).
 * Regla: quien va a escribir pone nvs_ocupada BAJO candado_nvs, espera a que el
 * núcleo 1 procese cualquier comando ya encolado y SOLO ENTONCES mira si está
 * armado. "armar" mira la bandera y encola bajo el MISMO candado, así que o bien
 * se encoló antes (y la espera lo deja armado -> no se escribe) o ve la bandera
 * puesta y se rechaza. */
static SemaphoreHandle_t candado_nvs;
static volatile bool nvs_ocupada;
#define NVS_ESPERA_COLA_MS  3   // el núcleo 1 vacía la cola cada 1 ms: 3 ms de margen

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
    static char resp[640];   // solo la usa tarea_enlace
    snprintf(url, sizeof(url), ESQUEMA_HTTP "://%s:%d/machine_rt/token_machine", CONFIG_DRON_API_HOST,
             CONFIG_DRON_API_PORT);
    urlencode(CONFIG_DRON_MACHINE_NAME, usuario, sizeof(usuario));
    urlencode(CONFIG_DRON_MACHINE_PASSWORD, clave, sizeof(clave));
    int largo = snprintf(cuerpo, sizeof(cuerpo), "username=%s&password=%s", usuario, clave);

    esp_http_client_config_t cfg = {
        .url = url, .method = HTTP_METHOD_POST, .timeout_ms = 10000, .crt_bundle_attach = CRT_BUNDLE,
    };
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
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
             && json_campo_texto(obj, "token", token, sizeof(token));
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

// Bloquea hasta tener token. Solo la llama tarea_enlace (el dron ya está en failsafe sin enlace).
static void obtener_token(void)
{
    for (int intento = 0;; intento++) {
        int codigo;
        if (pedir_token(&codigo)) return;
        const uint32_t espera = espera_reintento_token_ms(intento, codigo);
        ESP_LOGW(TAG, "token: intento %d falló (HTTP %d), reintento en %lu ms", intento + 1, codigo,
                 (unsigned long)espera);
        vTaskDelay(pdMS_TO_TICKS(espera));
    }
}

/* ---------------------------------------------------------------------------
 *  Envío
 * ------------------------------------------------------------------------- */

static void enviar(const char *texto, int largo)
{
    if (largo > 0 && ws != NULL && esp_websocket_client_is_connected(ws)) {
        esp_websocket_client_send_text(ws, texto, largo, TIMEOUT_ENVIO);
    } else if (largo < 0) {
        ESP_LOGE(TAG, "mensaje demasiado largo para su búfer: no se envía");
    }
}

void enlace_api_enviar(const char *texto, int largo)
{
    enviar(texto, largo);
}

const char *enlace_api_token(void)
{
    return token;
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

/* true = la flash queda reservada (dron desarmado y ningún "armar" puede pasar
 * hasta nvs_liberar). false = está armado: no se escribe nada. */
static bool nvs_reservar(void)
{
    xSemaphoreTake(candado_nvs, portMAX_DELAY);
    nvs_ocupada = true;
    xSemaphoreGive(candado_nvs);
    vTaskDelay(pdMS_TO_TICKS(NVS_ESPERA_COLA_MS));   // un CMD_ARMAR ya encolado ya se aplicó
    if (vuelo_esta_armado()) {
        nvs_ocupada = false;
        return false;
    }
    return true;
}

static void nvs_liberar(void)
{
    nvs_ocupada = false;
}

/* "armar": se encola solo si no hay escritura de NVS ni OTA en curso. Mirar la
 * bandera y encolar van bajo candado_nvs (ver arriba). */
static void atender_armar(json_trozo_t msg, const comando_vuelo_t *cmd)
{
    char from[TAM_FROM];
    leer_from(msg, from, sizeof(from));
    // Armar con una OTA a medias: al terminar reiniciaría con los motores girando.
    if (ota_en_curso()) {
        ESP_LOGW(TAG, "armar rechazado: hay una OTA en curso");
        return;
    }
    xSemaphoreTake(candado_nvs, portMAX_DELAY);
    const bool ocupada = nvs_ocupada;
    if (!ocupada) {
        const bool ya_armado = vuelo_esta_armado();
        if (enviar_comando(cmd, false)) dueno_al_armar(&dueno_palancas, ya_armado, from);
    }
    xSemaphoreGive(candado_nvs);
    if (ocupada) ESP_LOGW(TAG, "armar rechazado: guardando en NVS, reintenta en un momento");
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
    // el dron armado el PID se APLICA ya, pero se guarda cuando se desarme.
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
        responder_empuje(false, "solo con el dron DESARMADO");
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
        if (cmd.tipo == CMD_ARMAR) {
            atender_armar(msg, &cmd);
            return;
        }
        // El núcleo 1 decide si se acepta (condiciones de 5.8, banco + DESARMADO para
        // probar_motor/calibrar_esc...): es el único que conoce el estado en ese ms.
        // Si lo rechaza, pone el porqué en "motivo" y sale en estado_dron.
        enviar_comando(&cmd, cmd.tipo == CMD_PARO || cmd.tipo == CMD_DESARMAR);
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
        sensores_pedir_cero_altura();
    } else if (strcmp(accion, "ota") == 0) {
        // ota_iniciar() rechaza si el dron está armado (plan 8) y avisa al panel.
        char ruta[96], version[32];
        long tam = 0;
        if (json_campo_texto(msg, "url", ruta, sizeof(ruta)) && json_campo_texto(msg, "version", version, sizeof(version))) {
            json_campo_entero(msg, "size", &tam);
            ota_iniciar(ruta, version, (int)tam);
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
            if (palancas_del_dueno(&dueno_palancas, vuelo_esta_armado(), from)) {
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
        ota_confirmar();             // si veníamos de una OTA: la versión nueva sí llega a la API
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
        static char primero[sizeof(token) + 16];
        int n = snprintf(primero, sizeof(primero), "{\"token\":\"%s\"}", token);
        rx_largo_esperado = -1;
        rx_descartando = false;
        if (n > 0 && n < (int)sizeof(primero)) esp_websocket_client_send_text(ws, primero, n, TIMEOUT_ENVIO);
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
        .buffer_size = TAM_TELEMETRIA,   // la telemetría sale en UNA trama (entrantes: hasta 1024 B)
        .reconnect_timeout_ms = 3000,  // se reconecta solo y vuelve a mandar el token
        .network_timeout_ms = 10000,
        .ping_interval_sec = 10,
    };
    ws = esp_websocket_client_init(&cfg);
    if (ws == NULL) {
        ESP_LOGE(TAG, "sin memoria para el cliente WebSocket");
        return;   // el vigilante de tarea_enlace lo reintenta
    }
    esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, al_evento_ws, NULL);
    ESP_ERROR_CHECK(esp_websocket_client_start(ws));
    ESP_LOGI(TAG, "conectando a %s como '%s'", uri, CONFIG_DRON_MACHINE_NAME);
}

/* ---------------------------------------------------------------------------
 *  Tarea del enlace (núcleo 0, prioridad baja)
 * ------------------------------------------------------------------------- */

/* estado_dron al autorizar y cada vez que el núcleo 1 cambia estado/modo
 * ("cambios") o el texto de "motivo" (un rechazo no siempre cambia el estado). */
static void revisar_estado_dron(const telemetria_vuelo_t *t, uint32_t *ultimo_cambios, char *ultimo_motivo,
                                size_t tam_motivo)
{
    static char m[640];
    static estado_sensores_t sens;
    const bool motivo_cambio = strncmp(ultimo_motivo, t->motivo, tam_motivo) != 0;
    if (!forzar_estado_dron && t->cambios == *ultimo_cambios && !motivo_cambio) return;
    forzar_estado_dron = false;
    *ultimo_cambios = t->cambios;
    strncpy(ultimo_motivo, t->motivo, tam_motivo - 1);
    ultimo_motivo[tam_motivo - 1] = '\0';
    sensores_leer(&sens);
    enviar(m, armar_estado_dron(m, sizeof(m), t, &sens, ota_version_actual(), CONFIG_DRON_MACHINE_NAME, CON_BATERIA));
}

/* PID que llegó armado: se guarda en cuanto el dron está desarmado. */
static void guardar_pid_pendiente(void)
{
    ganancias_pid_t copia[NUM_EJES_PID];
    taskENTER_CRITICAL(&candado_pid);
    const bool pendiente = pid_pendiente_guardar;
    memcpy(copia, pid_actual, sizeof(copia));
    taskEXIT_CRITICAL(&candado_pid);
    if (!pendiente || vuelo_esta_armado() || !nvs_reservar()) return;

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
    const net_wifi_config_t wifi = {
        .ssid = CONFIG_DRON_WIFI_SSID,
        .password = CONFIG_DRON_WIFI_PASSWORD,
        .ssid2 = CONFIG_DRON_WIFI_SSID_2,          // "" = solo la primera
        .password2 = CONFIG_DRON_WIFI_PASSWORD_2,
        .hostname = CONFIG_DRON_MACHINE_NAME,
    };
    ESP_ERROR_CHECK(net_wifi_start(&wifi));
    while (!net_wifi_wait_connected(10000)) {
        ESP_LOGW(TAG, "esperando WiFi \"%s\"...", CONFIG_DRON_WIFI_SSID);
    }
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

        // Vigilante del enlace: medido en la placa, tras horas con la API caída
        // (PC reiniciada, túnel sin origen) el cliente dejó de reintentar y no
        // volvió solo al regresar la API. Si pasa SIN_CONEXION_MAX_MS sin estar
        // autorizado, se destruye el cliente y se crea de cero con un token nuevo.
        if (enlace_api_conectado()) {
            ultimo_conectado = xTaskGetTickCount();
        } else if (xTaskGetTickCount() - ultimo_conectado > pdMS_TO_TICKS(SIN_CONEXION_MAX_MS)
                   || ((xEventGroupGetBits(eventos) & BIT_CERRADO)
                       && xTaskGetTickCount() - ultimo_conectado > pdMS_TO_TICKS(REINTENTO_CIERRE_MS))) {
            const bool por_cierre = (xEventGroupGetBits(eventos) & BIT_CERRADO) != 0;
            xEventGroupClearBits(eventos, BIT_CERRADO);
            if (por_cierre) {
                ESP_LOGW(TAG, "la API cerró el WebSocket: recreando el cliente");
            } else {
                ESP_LOGW(TAG, "%d s sin conexión con la API: reiniciando el cliente WebSocket",
                         SIN_CONEXION_MAX_MS / 1000);
            }
            // Ya estaba en failsafe (DISCONNECTED), pero se repite por si el
            // cliente murió sin llegar a avisar.
            vuelo_publicar_enlace(false);
            if (ws) esp_websocket_client_destroy(ws);
            ws = NULL;
            while (!net_wifi_wait_connected(10000)) {
                ESP_LOGW(TAG, "esperando WiFi \"%s\"...", CONFIG_DRON_WIFI_SSID);
            }
            obtener_token();
            xEventGroupClearBits(eventos, BIT_TOKEN_MALO);
            iniciar_websocket();
            ultimo_conectado = siguiente = xTaskGetTickCount();
            continue;
        }

        // Si la API rechazó el token (vencido a las 24 h o máquina dada de baja), pide otro.
        // El cliente se reconecta solo y entrará con el token nuevo.
        if (xEventGroupGetBits(eventos) & BIT_TOKEN_MALO) {
            xEventGroupClearBits(eventos, BIT_TOKEN_MALO);
            ESP_LOGW(TAG, "pidiendo un token nuevo");
            obtener_token();
            siguiente = xTaskGetTickCount();
            continue;
        }
        if (!enlace_api_conectado()) continue;

        vuelo_leer_telemetria(&t);
        revisar_estado_dron(&t, &ultimo_cambios, ultimo_motivo, sizeof(ultimo_motivo));
        guardar_pid_pendiente();

        sensores_leer(&sens);
        int n = armar_telemetria(mensaje, sizeof(mensaje), &t, &sens, net_wifi_get_rssi(), CON_BATERIA);
        if (n < 0) {
            ESP_LOGE(TAG, "la telemetría no cabe en %d B: no se envía", TAM_TELEMETRIA);
        } else if (esp_websocket_client_send_text(ws, mensaje, n, TIMEOUT_ENVIO) < 0) {
            ESP_LOGW(TAG, "no se pudo enviar la telemetría");
        }
        // Si el envío tardó más de un periodo, no "recuperar" los perdidos con una
        // ráfaga: se sigue desde ahora (el panel solo quiere el dato más reciente).
        if (xTaskGetTickCount() - siguiente > periodo) siguiente = xTaskGetTickCount();
    }
}

void enlace_api_iniciar(void)
{
    // Lo que tiene el núcleo 1 al arrancar (main.c le pasa lo mismo de NVS):
    // pid_leer y empuje_leer responden con esto y los "pid" parciales se mezclan aquí.
    ajustes_leer_pid(pid_actual);
    ajustes_leer_empuje(&tabla_actual);
    eventos = xEventGroupCreate();
    candado_nvs = xSemaphoreCreateMutex();
    // 6 KB: el envío cifra (TLS) dentro de esta tarea.
    xTaskCreatePinnedToCore(tarea_enlace, "enlace", 6144, NULL, PRIORIDAD_ENLACE, NULL, NUCLEO_SISTEMA);
}

#endif /* ENLACE_API_PRUEBA_PC */
