/*
 * prueba_mezclador.c — signos de la mezcla en X, saturación, tabla de empuje y
 * acelerador integrado (plan 5.6, 5.6b y 7.1-a).
 */
#include "mezclador.h"
#include "prueba.h"

#define TOL 1e-5f

static void mezclar(float potencia, float ua, float uc, float ug, float ralenti, salida_mezcla_t *s)
{
    entrada_mezcla_t e = { .potencia = potencia, .u_alabeo = ua, .u_cabeceo = uc, .u_guinada = ug };
    mezclador_mezclar(&e, NULL, ralenti, s);
}

/* Ejercicio 1 del plan: potencia 0.5, alabeo +0.1 -> suben M3 y M4 (izquierda),
 * el dron gira a la DERECHA (ala derecha abajo = alabeo positivo). */
static void prueba_signo_alabeo(void)
{
    salida_mezcla_t s;
    mezclar(0.5f, 0.1f, 0.0f, 0.0f, 0.0f, &s);
    REVISAR_CERCA(s.empuje[MOTOR_M1], 0.4f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M2], 0.4f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M3], 0.6f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M4], 0.6f, TOL);
    REVISAR(!s.saturado);
}

static void prueba_signo_cabeceo(void)
{
    salida_mezcla_t s;
    mezclar(0.5f, 0.0f, 0.1f, 0.0f, 0.0f, &s);   /* nariz arriba -> suben los del frente */
    REVISAR_CERCA(s.empuje[MOTOR_M2], 0.6f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M4], 0.6f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M1], 0.4f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M3], 0.4f, TOL);
}

static void prueba_signo_guinada(void)
{
    salida_mezcla_t s;
    mezclar(0.5f, 0.0f, 0.0f, 0.1f, 0.0f, &s);   /* girar a la derecha -> suben los CCW */
    REVISAR_CERCA(s.empuje[MOTOR_M2], 0.6f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M3], 0.6f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M1], 0.4f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M4], 0.4f, TOL);
}

static void prueba_parado(void)
{
    salida_mezcla_t s;
    /* Potencia 0 y ralentí 0: todos a 1000 us aunque el PID pida corrección. */
    mezclar(0.0f, 0.3f, -0.2f, 0.1f, 0.0f, &s);
    for (int m = 0; m < NUM_MOTORES; m++) {
        REVISAR(s.us[m] == ESC_US_PARADO);
        REVISAR_CERCA(s.empuje[m], 0.0f, TOL);
    }
    /* Armado con acelerador 0: los 4 al ralentí, iguales (sin correcciones). */
    mezclar(-0.5f, 0.3f, 0.0f, 0.0f, RALENTI_ARMADO, &s);
    for (int m = 0; m < NUM_MOTORES; m++) {
        REVISAR_CERCA(s.empuje[m], RALENTI_ARMADO, TOL);
        REVISAR(s.us[m] == 1040u);   /* lineal: 1000 + 0.05 * 800 */
    }
}

static void prueba_saturacion_arriba(void)
{
    salida_mezcla_t s;
    /* M3 y M4 pedirían 1.05: bajan los 4 en 0.05 y la diferencia (0.2) se conserva. */
    mezclar(0.95f, 0.1f, 0.0f, 0.0f, 0.0f, &s);
    REVISAR(s.saturado);
    REVISAR_CERCA(s.empuje[MOTOR_M3], 1.0f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M4], 1.0f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M3] - s.empuje[MOTOR_M1], 0.2f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M4] - s.empuje[MOTOR_M2], 0.2f, TOL);
}

static void prueba_saturacion_abajo(void)
{
    salida_mezcla_t s;
    /* M1 y M2 quedarían en 0.03 (< ralentí 0.05): suben los 4 en 0.02. */
    mezclar(0.13f, 0.1f, 0.0f, 0.0f, RALENTI_ARMADO, &s);
    REVISAR(s.saturado);
    REVISAR_CERCA(s.empuje[MOTOR_M1], RALENTI_ARMADO, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M3] - s.empuje[MOTOR_M1], 0.2f, TOL);
    /* Potencia por debajo del ralentí sin corrección: es el piso normal, no saturación. */
    mezclar(0.02f, 0.0f, 0.0f, 0.0f, RALENTI_ARMADO, &s);
    REVISAR(!s.saturado);
    REVISAR_CERCA(s.empuje[MOTOR_M1], RALENTI_ARMADO, TOL);
}

static void prueba_correccion_no_cabe(void)
{
    salida_mezcla_t s;
    /* Corrección M1 = -1, M2 = 0, M3 = 0, M4 = +1 (rango 2 > 0.95): se escala. */
    mezclar(0.5f, 0.5f, 0.5f, 0.0f, RALENTI_ARMADO, &s);
    REVISAR(s.saturado);
    REVISAR_CERCA(s.empuje[MOTOR_M1], RALENTI_ARMADO, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M4], 1.0f, TOL);
    /* La dirección se conserva: M2 y M3 en medio, iguales. */
    REVISAR_CERCA(s.empuje[MOTOR_M2], s.empuje[MOTOR_M3], TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M2], (1.0f + RALENTI_ARMADO) / 2.0f, TOL);
    for (int m = 0; m < NUM_MOTORES; m++) {
        REVISAR(s.empuje[m] >= RALENTI_ARMADO - TOL && s.empuje[m] <= 1.0f + TOL);
    }
}

static void prueba_mapeo_lineal(void)
{
    REVISAR(empuje_a_us(NULL, 0, 0.0f) == 1000u);
    REVISAR(empuje_a_us(NULL, 0, 0.5f) == 1400u);
    REVISAR(empuje_a_us(NULL, 0, 1.0f) == US_LINEAL_MAX);
    REVISAR(empuje_a_us(NULL, 0, -0.3f) == 1000u);
    REVISAR(empuje_a_us(NULL, 0, 3.0f) == US_LINEAL_MAX);
    REVISAR(empuje_a_us(NULL, 0, NAN) == 1000u);
    tabla_empuje_t no_medida = { .valida = false };
    REVISAR(empuje_a_us(&no_medida, 2, 0.5f) == 1400u);
}

/* Tabla sintética: 3 motores iguales y uno (M2) que empuja 20 % más, como el
 * A2212 de 1000 KV frente a los 2212 de 920 KV (plan 5.6b). Los gramos son de
 * prueba, NO medidos. */
static tabla_empuje_t tabla_prueba(void)
{
    static const float base[EMPUJE_PUNTOS] = { 20, 60, 120, 190, 270, 360, 450, 540 };
    tabla_empuje_t t = { .valida = true };
    for (int m = 0; m < NUM_MOTORES; m++) {
        for (int j = 0; j < EMPUJE_PUNTOS; j++) {
            t.gramos[m][j] = base[j] * (m == MOTOR_M2 ? 1.2f : 1.0f);
        }
    }
    return t;
}

static void prueba_tabla_empuje(void)
{
    tabla_empuje_t t = tabla_prueba();
    REVISAR(tabla_empuje_es_valida(&t));
    REVISAR_CERCA(tabla_empuje_comun_g(&t), 540.0f, TOL);   /* el menor de los máximos */

    /* 100 %: los débiles van a su último punto; el fuerte necesita menos us. */
    REVISAR(empuje_a_us(&t, MOTOR_M1, 1.0f) == 1800u);
    uint16_t fuerte = empuje_a_us(&t, MOTOR_M2, 1.0f);
    REVISAR(fuerte < 1800u);
    /* 540 g en la tabla de M2 (x1.2): entre 1700 (540 g) -> exactamente 1700 us. */
    REVISAR(fuerte == 1700u);

    /* 50 % = 270 g: débiles -> 1500 us; fuerte: entre 1400 (228 g) y 1500 (324 g). */
    REVISAR(empuje_a_us(&t, MOTOR_M1, 0.5f) == 1500u);
    uint16_t medio = empuje_a_us(&t, MOTOR_M2, 0.5f);
    REVISAR(medio == (uint16_t)(1400.0f + (270.0f - 228.0f) / (324.0f - 228.0f) * 100.0f + 0.5f));
    REVISAR(medio < 1500u);

    /* Primer tramo (1000 us <-> 0 g hasta 1100 us <-> 20 g): 1 % = 5.4 g -> 1027 us. */
    REVISAR(empuje_a_us(&t, MOTOR_M1, 0.01f) == 1027u);
    REVISAR(empuje_a_us(&t, MOTOR_M1, 0.0f) == 1000u);

    /* Para cualquier empuje y motor, el pulso queda en [1000, 2000] y crece con el empuje. */
    for (int m = 0; m < NUM_MOTORES; m++) {
        uint16_t previo = 0;
        for (int i = -10; i <= 120; i++) {
            uint16_t us = empuje_a_us(&t, m, (float)i / 100.0f);
            REVISAR(us >= ESC_US_PARADO && us <= ESC_US_MAXIMO);
            REVISAR(us >= previo);
            previo = us;
        }
    }

    /* La mezcla usa la tabla: mismo empuje pedido, el motor fuerte recibe menos us. */
    entrada_mezcla_t e = { .potencia = 0.5f };
    salida_mezcla_t s;
    mezclador_mezclar(&e, &t, RALENTI_ARMADO, &s);
    REVISAR(s.us[MOTOR_M2] < s.us[MOTOR_M1]);
    REVISAR(s.us[MOTOR_M1] == s.us[MOTOR_M3] && s.us[MOTOR_M3] == s.us[MOTOR_M4]);
}

static void prueba_tabla_invalida(void)
{
    REVISAR(!tabla_empuje_es_valida(NULL));
    tabla_empuje_t t = tabla_prueba();
    t.valida = false;
    REVISAR(!tabla_empuje_es_valida(&t));
    REVISAR_CERCA(tabla_empuje_comun_g(&t), 0.0f, TOL);

    t = tabla_prueba();
    t.gramos[MOTOR_M3][4] = t.gramos[MOTOR_M3][3];   /* no estrictamente creciente */
    REVISAR(!tabla_empuje_es_valida(&t));
    /* Con tabla inválida se usa el mapeo lineal. */
    REVISAR(empuje_a_us(&t, MOTOR_M1, 0.5f) == 1400u);

    t = tabla_prueba();
    t.gramos[MOTOR_M1][0] = -1.0f;
    REVISAR(!tabla_empuje_es_valida(&t));

    t = tabla_prueba();
    t.gramos[MOTOR_M4][6] = NAN;
    REVISAR(!tabla_empuje_es_valida(&t));

    tabla_empuje_t ceros = { .valida = true };   /* todo en 0: último punto no > 0 */
    REVISAR(!tabla_empuje_es_valida(&ceros));

    t = tabla_prueba();
    t.gramos[MOTOR_M1][0] = 0.0f;                  /* 0 g a 1100 us (aún no gira): válido */
    REVISAR(tabla_empuje_es_valida(&t));
    REVISAR(empuje_a_us(&t, MOTOR_M1, 0.0f) == 1000u);
}

static void prueba_acelerador(void)
{
    const float dt = 0.001f;
    float a = 0.0f;
    for (int i = 0; i < 1000; i++) a = acelerador_actualizar(a, 1.0f, dt);   /* 1 s a fondo */
    REVISAR_CERCA(a, ACELERADOR_TASA_POR_S, 1e-3f);
    float soltado = a;
    for (int i = 0; i < 1000; i++) a = acelerador_actualizar(a, 0.0f, dt);   /* al soltar se queda */
    REVISAR_CERCA(a, soltado, TOL);
    for (int i = 0; i < 1000; i++) a = acelerador_actualizar(a, 0.03f, dt);  /* zona muerta */
    REVISAR_CERCA(a, soltado, TOL);
    for (int i = 0; i < 500; i++) a = acelerador_actualizar(a, -0.5f, dt);   /* media palanca abajo */
    REVISAR_CERCA(a, soltado - 0.5f * ACELERADOR_TASA_POR_S * 0.5f, 1e-3f);
    for (int i = 0; i < 10000; i++) a = acelerador_actualizar(a, 1.0f, dt);  /* tope arriba */
    REVISAR_CERCA(a, 1.0f, TOL);
    for (int i = 0; i < 10000; i++) a = acelerador_actualizar(a, -1.0f, dt); /* tope abajo */
    REVISAR_CERCA(a, 0.0f, TOL);
    REVISAR_CERCA(acelerador_actualizar(0.4f, NAN, dt), 0.4f, TOL);
    REVISAR_CERCA(acelerador_actualizar(0.4f, 5.0f, dt), 0.4f + ACELERADOR_TASA_POR_S * dt, TOL);
}

int main(void)
{
    CORRER(prueba_signo_alabeo);
    CORRER(prueba_signo_cabeceo);
    CORRER(prueba_signo_guinada);
    CORRER(prueba_parado);
    CORRER(prueba_saturacion_arriba);
    CORRER(prueba_saturacion_abajo);
    CORRER(prueba_correccion_no_cabe);
    CORRER(prueba_mapeo_lineal);
    CORRER(prueba_tabla_empuje);
    CORRER(prueba_tabla_invalida);
    CORRER(prueba_acelerador);
    return resultado_pruebas();
}
