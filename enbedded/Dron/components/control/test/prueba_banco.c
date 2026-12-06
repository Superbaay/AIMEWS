/*
 * prueba_banco.c — probar_motor y calibrar_esc (banco.c): reglas de seguridad de la auditoría R1
 * (L6-02 max tras min, L6-06 rampa y corte por volteo, L6-12 sin IMU lista no arranca).
 */
#include "banco.h"
#include "prueba.h"

#include <string.h>

#define MS 1000LL   /* us */

static banco_entradas_t ok(void)
{
    return (banco_entradas_t){ .permitido = true, .imu_lista = true, .alabeo = 0.0f, .cabeceo = 0.0f, .v_bateria = 12.0f };
}

static bool paso(banco_t *b, const banco_entradas_t *e, int64_t t, uint16_t us[NUM_MOTORES])
{
    return banco_paso(b, e, t, 7, us);
}

/* L6-02: max -> (conectar batería) -> min -> max repetido: debe RECHAZARSE (antes: 2000 us en los 4). */
static void prueba_max_tras_min(void)
{
    banco_t b;
    banco_iniciar(&b, 10);
    banco_entradas_t e = ok();
    uint16_t us[NUM_MOTORES];
    /* Con batería: max rechazado. */
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX, 0));
    REVISAR(!banco_activo(&b));
    /* Sin batería: max aceptado. */
    e.v_bateria = 0.3f;
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MAX, 0));
    /* Se conecta la batería y "max" repetido: no renueva el tiempo y sigue en max. */
    e.v_bateria = 12.0f;
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MAX, 5000 * MS));
    REVISAR(b.calibrar_hasta_us == 10000 * MS);
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MIN, 6000 * MS));
    /* Otro "max" tras "min" con batería -> rechazado; y aun SIN medida de batería (ADC=n). */
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX, 7000 * MS));
    e.v_bateria = -1.0f;
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX, 7000 * MS));
    for (int t = 7000; t < 7200; t++) paso(&b, &e, t * MS, us);
    for (int i = 0; i < NUM_MOTORES; i++) REVISAR(us[i] == ESC_US_PARADO);
    /* Aunque "min" termine por tiempo, el bloqueo sigue hasta "fin". */
    paso(&b, &e, (6000 + 31000) * MS, us);
    REVISAR(!banco_activo(&b));
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX, 38000 * MS));
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_FIN, 38000 * MS));
    /* R3F-04: en este arranque hubo "min" (batería puesta): sin medida, "max" rechazado aunque
     * venga confirmado y tras "fin" (antes: 4.9 s con los 4 a 2000 us). */
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX, 38000 * MS));
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX_CONFIRMADO, 38000 * MS));
    for (int t = 38000; t < 39000; t++) paso(&b, &e, t * MS, us);
    for (int i = 0; i < NUM_MOTORES; i++) REVISAR(us[i] == ESC_US_PARADO);
    /* Con medida (ADC) el bloqueo por arranque no aplica: con la batería desconectada se puede. */
    e.v_bateria = 0.2f;
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MAX, 47000 * MS));
}

/* R3F-04: SIN medida de batería (ADC apagado), arranque nuevo. */
static void prueba_max_sin_adc(void)
{
    banco_t b;
    uint16_t us[NUM_MOTORES];
    banco_entradas_t e = ok();
    e.v_bateria = -1.0f;
    /* min -> fin -> max: el "max" del arranque no está gastado, pero hubo "min". */
    banco_iniciar(&b, 15);
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MIN, 0));
    for (int t = 1; t < 2000; t++) paso(&b, &e, t * MS, us);
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_FIN, 2000 * MS));
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX_CONFIRMADO, 2000 * MS));
    REVISAR(strstr(b.motivo, "reinicia") != NULL);
    /* probar_motor también delata la batería. */
    banco_iniciar(&b, 15);
    REVISAR(banco_probar_motor(&b, &e, 0, 1100, 0));
    for (int t = 1; t < 3100; t++) paso(&b, &e, t * MS, us);
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX_CONFIRMADO, 3100 * MS));
    /* R4F-04: tras volar (motores armados: tarea_vuelo llama banco_cancelar) tampoco. */
    banco_iniciar(&b, 15);
    banco_cancelar(&b, NULL);
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX_CONFIRMADO, 0));
    REVISAR(strstr(b.motivo, "reinicia") != NULL);
    for (int t = 1; t < 1000; t++) paso(&b, &e, t * MS, us);
    REVISAR(us[0] == ESC_US_PARADO);
    /* ...pero desarmar/paro/modo desde el panel (banco_parar) no dicen nada de la batería. */
    banco_iniciar(&b, 15);
    banco_parar(&b, NULL);
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MAX_CONFIRMADO, 0));
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_FIN, 0));
    /* Primer "max" del arranque SIN confirmación: rechazado (no se puede saber si hay batería). */
    banco_iniciar(&b, 15);
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX, 0));
    REVISAR(strstr(b.motivo, "bateria_desconectada") != NULL);
    for (int t = 1; t < 1000; t++) paso(&b, &e, t * MS, us);
    REVISAR(us[0] == ESC_US_PARADO);
    /* Con la confirmación: UNA vez, 5 s. */
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MAX_CONFIRMADO, 1000 * MS));
    REVISAR(b.calibrar_hasta_us == (1000 + BANCO_CAL_MAX_SIN_MEDIDA_S * 1000) * MS);
    for (int t = 1001; t <= 6001; t++) paso(&b, &e, t * MS, us);
    REVISAR(!banco_activo(&b) && us[0] == ESC_US_PARADO);
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_FIN, 6100 * MS));
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX_CONFIRMADO, 6200 * MS));
}

/* La calibración en banco SIN hélices sigue siendo posible: max (sin batería) -> min -> fin, y
 * los pulsos llegan a 2000 y a 1000 (con rampa de 150 ms). */
static void prueba_calibracion_normal(void)
{
    banco_t b;
    banco_iniciar(&b, 15);
    banco_entradas_t e = ok();
    e.v_bateria = 0.0f;
    uint16_t us[NUM_MOTORES];
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MAX, 0));
    for (int t = 1; t <= 200; t++) paso(&b, &e, t * MS, us);
    for (int i = 0; i < NUM_MOTORES; i++) REVISAR(us[i] == ESC_US_MAXIMO);
    e.v_bateria = 12.1f;   /* se conecta la batería: los ESC pitan */
    for (int t = 201; t <= 3000; t++) paso(&b, &e, t * MS, us);
    REVISAR(us[0] == ESC_US_MAXIMO);
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_MIN, 3000 * MS));
    for (int t = 3001; t <= 3200; t++) paso(&b, &e, t * MS, us);
    for (int i = 0; i < NUM_MOTORES; i++) REVISAR(us[i] == ESC_US_PARADO);
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_FIN, 4000 * MS));
    REVISAR(!banco_activo(&b));
}

/* L6-06: probar_motor a 2000 sube con rampa (antes: escalón de 1000 us en 1 ms). */
static void prueba_probar_motor_rampa(void)
{
    banco_t b;
    banco_iniciar(&b, 10);
    banco_entradas_t e = ok();
    uint16_t us[NUM_MOTORES];
    REVISAR(banco_probar_motor(&b, &e, 1, 2000, 0));
    paso(&b, &e, 1 * MS, us);
    REVISAR(us[1] <= ESC_US_PARADO + 7);
    REVISAR(us[0] == ESC_US_PARADO && us[2] == ESC_US_PARADO && us[3] == ESC_US_PARADO);
    int t = 2;
    for (; t < 400 && us[1] < 2000; t++) paso(&b, &e, t * MS, us);
    REVISAR(us[1] == 2000);
    REVISAR(t >= 140);   /* >= ~143 ms de 1000 a 2000 */
    /* Se apaga solo a los 3 s si el panel no repite. */
    for (; t <= 3002; t++) paso(&b, &e, t * MS, us);
    REVISAR(!banco_activo(&b));
    REVISAR(us[1] == ESC_US_PARADO);
}

/* L6-06: corte por volteo con un motor girando; y con el dron volteado no arranca. */
static void prueba_corte_por_volteo(void)
{
    banco_t b;
    banco_iniciar(&b, 10);
    banco_entradas_t e = ok();
    uint16_t us[NUM_MOTORES];
    REVISAR(banco_probar_motor(&b, &e, 0, 1800, 0));
    for (int t = 1; t <= 500; t++) paso(&b, &e, t * MS, us);
    REVISAR(us[0] == 1800);
    e.alabeo = 70.0f;
    bool sigue = paso(&b, &e, 501 * MS, us);
    REVISAR(!sigue && us[0] == ESC_US_PARADO);
    REVISAR(!banco_activo(&b));
    REVISAR(!banco_probar_motor(&b, &e, 0, 1800, 502 * MS));
    e.alabeo = NAN;   /* ángulo no fiable = no se gira */
    REVISAR(!banco_probar_motor(&b, &e, 0, 1800, 502 * MS));
    e.alabeo = 0.0f;
    e.cabeceo = -61.0f;
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX, 503 * MS));
}

/* L6-12: sin IMU lista (calibrando el giro) no se acepta, y si deja de estar lista se corta. */
static void prueba_sin_imu_lista(void)
{
    banco_t b;
    banco_iniciar(&b, 10);
    banco_entradas_t e = ok();
    uint16_t us[NUM_MOTORES];
    e.imu_lista = false;
    REVISAR(!banco_probar_motor(&b, &e, 2, 1300, 0));
    REVISAR(!banco_activo(&b));
    e.v_bateria = 0.0f;
    REVISAR(!banco_calibrar(&b, &e, BANCO_CAL_MAX, 0));
    e.imu_lista = true;
    REVISAR(banco_probar_motor(&b, &e, 2, 1300, 0));
    paso(&b, &e, 1 * MS, us);
    e.imu_lista = false;
    paso(&b, &e, 2 * MS, us);
    REVISAR(!banco_activo(&b) && us[2] == ESC_US_PARADO);
}

/* Fuera de banco/desarmado/enlace: rechazado y, si estaba en marcha, corte inmediato. */
static void prueba_permiso(void)
{
    banco_t b;
    banco_iniciar(&b, 10);
    banco_entradas_t e = ok();
    uint16_t us[NUM_MOTORES];
    e.permitido = false;
    REVISAR(!banco_probar_motor(&b, &e, 0, 1500, 0));
    e.permitido = true;
    REVISAR(banco_probar_motor(&b, &e, 0, 1500, 0));
    for (int t = 1; t <= 300; t++) paso(&b, &e, t * MS, us);
    REVISAR(us[0] == 1500);
    e.permitido = false;   /* p. ej. se cayó el WS */
    REVISAR(!paso(&b, &e, 301 * MS, us));
    REVISAR(us[0] == ESC_US_PARADO);
    /* "fin" siempre se acepta. */
    REVISAR(banco_calibrar(&b, &e, BANCO_CAL_FIN, 302 * MS));
    /* Fuera de rango e índice inválido. */
    e.permitido = true;
    REVISAR(!banco_probar_motor(&b, &e, 4, 1500, 0));
    REVISAR(!banco_probar_motor(&b, &e, -1, 1500, 0));
    REVISAR(banco_probar_motor(&b, &e, 3, 2500, 0));
    REVISAR(b.motor_us == ESC_US_MAXIMO);
}

int main(void)
{
    CORRER(prueba_max_tras_min);
    CORRER(prueba_max_sin_adc);
    CORRER(prueba_calibracion_normal);
    CORRER(prueba_probar_motor_rampa);
    CORRER(prueba_corte_por_volteo);
    CORRER(prueba_sin_imu_lista);
    CORRER(prueba_permiso);
    return resultado_pruebas();
}
