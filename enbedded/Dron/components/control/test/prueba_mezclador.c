/*
 * prueba_mezclador.c — signos de la mezcla en X, saturación, tabla de empuje y
 * acelerador integrado (plan 5.6, 5.6b y 7.1-a).
 */
#include "mezclador.h"
#include "actitud.h"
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

/* Compensación de arranque: M3 arranca a 1150 y M2 a 1350 (medido el 30-nov). Con el mismo
 * empuje, cada motor debe llegar a SU arranque a la vez; 0 y el tope no cambian. */
static void prueba_compensar_arranque(void)
{
    const uint16_t arranque[NUM_MOTORES] = { 1275, 1350, 1150, 1325 };
    REVISAR(mezclador_fijar_arranque(arranque));
    /* El empuje que lleva al más temprano (M3) justo a su arranque: 150/800. */
    const float e_arranque = 150.0f / (float)(US_LINEAL_MAX - ESC_US_PARADO);
    for (int m = 0; m < NUM_MOTORES; m++) {
        REVISAR(empuje_a_us(NULL, m, 0.0f) == ESC_US_PARADO);            /* parado sigue parado */
        REVISAR(empuje_a_us(NULL, m, e_arranque) == arranque[m]);        /* arrancan juntos */
        REVISAR(empuje_a_us(NULL, m, 1.0f) == US_LINEAL_MAX);            /* tope igual */
        uint16_t previo = ESC_US_PARADO;                                  /* creciente */
        for (int k = 1; k <= 100; k++) {
            uint16_t us = empuje_a_us(NULL, m, (float)k / 100.0f);
            REVISAR(us >= previo);
            previo = us;
        }
    }
    /* El más temprano no cambia respecto al mapeo lineal. */
    REVISAR(empuje_a_us(NULL, MOTOR_M3, 0.5f) == 1400);
    /* Valores fuera de rango: se rechaza y queda sin compensar. */
    const uint16_t malo[NUM_MOTORES] = { 1275, 1000, 1150, 1325 };
    REVISAR(!mezclador_fijar_arranque(malo));
    REVISAR(empuje_a_us(NULL, MOTOR_M2, 0.5f) == 1400);
    REVISAR(!mezclador_fijar_arranque(NULL));
}

/* Patrón espejo: con todos los giros al revés, girar a la derecha sube M1 y M4 (ahora CCW). */
static void prueba_espejo_guinada(void)
{
    salida_mezcla_t s;
    mezclador_fijar_espejo(true);
    mezclar(0.5f, 0.0f, 0.0f, 0.1f, 0.0f, &s);
    REVISAR_CERCA(s.empuje[MOTOR_M1], 0.6f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M4], 0.6f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M2], 0.4f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M3], 0.4f, TOL);
    mezclar(0.5f, 0.1f, 0.1f, 0.0f, 0.0f, &s);    /* alabeo y cabeceo no cambian */
    REVISAR_CERCA(s.empuje[MOTOR_M4], 0.7f, TOL);
    REVISAR_CERCA(s.empuje[MOTOR_M1], 0.3f, TOL);
    mezclador_fijar_espejo(false);
    mezclar(0.5f, 0.0f, 0.0f, 0.1f, 0.0f, &s);
    REVISAR_CERCA(s.empuje[MOTOR_M2], 0.6f, TOL);  /* vuelve al patrón normal */
}

static void prueba_rampa(void)
{
    REVISAR(mezclador_rampa(1000, 1800, 7) == 1007);
    REVISAR(mezclador_rampa(1800, 1000, 7) == 1793);
    REVISAR(mezclador_rampa(1400, 1403, 7) == 1403);   /* pasos chicos pasan enteros */
    REVISAR(mezclador_rampa(1400, 1395, 7) == 1395);
    REVISAR(mezclador_rampa(1000, 1800, 0) == 1800);   /* 0 = sin límite */
    uint16_t us = 1000;                                /* 1000 -> 1800 en ~115 pasos de 1 ms */
    int n = 0;
    while (us != 1800 && n < 1000) { us = mezclador_rampa(us, 1800, 7); n++; }
    REVISAR(us == 1800);
    REVISAR(n == 115);
}

/* Curvas de empuje (0.1.6): inversa exacta, sin extrapolar, prioridad sobre la tabla. */
/* Orientación calibrada del v1m: rotación válida (det +1) y lo medido: girar el sensor sobre su +Y
 * aparece como ALABEO negativo... (cuerpo X = −y_s, cuerpo Y = −x_s, cuerpo Z = −z_s). */
static void prueba_orientacion_v1m(void)
{
    const orientacion_imu_t o = ORIENTACION_IMU_SAMATI_V1M;
    int m[3][3] = {{0}};
    for (int i = 0; i < 3; i++) m[i][o.eje[i]] = o.signo[i];
    const int det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                    m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    REVISAR(det == 1);
    const float acel[3] = { 0.1f, 0.2f, 0.97f }, giro[3] = { 10.0f, 20.0f, 30.0f };
    muestra_imu_t s;
    imu_a_cuerpo(&o, acel, giro, &s);
    REVISAR_CERCA(s.giro_dps.x, -20.0f, 1e-6f);   /* X cuerpo = −y sensor */
    REVISAR_CERCA(s.giro_dps.y, -10.0f, 1e-6f);   /* Y cuerpo = −x sensor */
    REVISAR_CERCA(s.giro_dps.z, -30.0f, 1e-6f);
    REVISAR_CERCA(s.acel_g.z, -0.97f, 1e-6f);      /* nivelado: f_z = −1 g como en GY521_ARRIBA */
}

/* L6-04: con el dron en el aire (en_vuelo) y el acelerador en 0, las correcciones siguen
 * (antes: los 4 al ralentí igual y u_alabeo ignorado -> caída sin estabilización). */
static void prueba_airmode(void)
{
    entrada_mezcla_t e = { .potencia = 0.0f, .u_alabeo = 0.5f, .u_cabeceo = 0.0f, .u_guinada = 0.0f };
    salida_mezcla_t s;
    mezclador_mezclar_aire(&e, NULL, RALENTI_ARMADO, true, &s);
    REVISAR(s.us[MOTOR_M3] > s.us[MOTOR_M1]);          /* alabeo + -> suben los de la izquierda */
    REVISAR(s.us[MOTOR_M4] > s.us[MOTOR_M2]);
    for (int m = 0; m < NUM_MOTORES; m++) REVISAR(s.empuje[m] >= RALENTI_ARMADO - TOL);
    /* Sin despegar (en el suelo): igual que antes, todos al ralentí sin corrección. */
    mezclador_mezclar_aire(&e, NULL, RALENTI_ARMADO, false, &s);
    REVISAR(s.us[MOTOR_M3] == s.us[MOTOR_M1]);
    /* Desarmado (ralentí 0): nunca hay airmode, 1000 us exactos. */
    mezclador_mezclar_aire(&e, NULL, 0.0f, true, &s);
    for (int m = 0; m < NUM_MOTORES; m++) REVISAR(s.us[m] == ESC_US_PARADO);
    /* Potencia NaN en el aire: ralentí + corrección, nunca a fondo. */
    e.potencia = NAN;
    mezclador_mezclar_aire(&e, NULL, RALENTI_ARMADO, true, &s);
    for (int m = 0; m < NUM_MOTORES; m++) REVISAR(s.empuje[m] <= RALENTI_ARMADO + 1.0f + TOL && s.empuje[m] <= 1.0f);
}

static void prueba_curvas(void)
{
    const curva_empuje_t lin = { CURVA_LINEAL, 1100.0f, 0.6f, 0.0f, 1700.0f };              /* 360 g a 1700 */
    const curva_empuje_t ex  = { CURVA_EXPONENCIAL, 1192.0f, 181.85f, 0.0018f, 1950.0f };  /* M1 medido */
    REVISAR(curva_es_valida(&lin) && curva_es_valida(&ex));
    REVISAR_CERCA(curva_gramos(&lin, 1400.0f), 180.0f, 0.01f);
    REVISAR_CERCA(curva_gramos(&lin, 1000.0f), 0.0f, 0.0f);      /* debajo de u0: 0 */
    REVISAR_CERCA(curva_gramos(&lin, 2000.0f), 360.0f, 0.01f);   /* encima de us_max: plano */
    REVISAR_CERCA(curva_gramos(&ex, 1950.0f), 530.0f, 2.0f);
    /* La inversa devuelve el pulso exacto (ida y vuelta) en todo el rango medido. */
    for (float g = 10.0f; g <= 350.0f; g += 20.0f) {
        REVISAR_CERCA(curva_gramos(&lin, curva_us(&lin, g)), g, 0.05f);
        REVISAR_CERCA(curva_gramos(&ex, curva_us(&ex, g)), g, 0.05f);
    }
    REVISAR_CERCA(curva_us(&ex, 0.0f), (float)ESC_US_PARADO, 0.0f);
    REVISAR_CERCA(curva_us(&ex, 5000.0f), 1950.0f, 0.0f);        /* nunca pasa de us_max */
    /* Siempre crece. */
    float previo = -1.0f;
    for (float us = 1192.0f; us <= 1950.0f; us += 10.0f) { REVISAR(curva_gramos(&ex, us) > previo); previo = curva_gramos(&ex, us); }
    /* Inválidas. */
    const curva_empuje_t malas[] = {
        { CURVA_LINEAL, 1100.0f, -0.6f, 0.0f, 1700.0f },        /* a <= 0 */
        { CURVA_EXPONENCIAL, 1100.0f, 100.0f, 0.0f, 1700.0f },  /* b = 0 */
        { CURVA_LINEAL, 1100.0f, 0.6f, 0.0f, 2100.0f },         /* us_max > 2000 */
        { CURVA_LINEAL, 1700.0f, 0.6f, 0.0f, 1600.0f },         /* us_max <= u0 */
        { CURVA_LINEAL, 1100.0f, 0.001f, 0.0f, 1200.0f },       /* < 20 g a us_max */
        { CURVA_NINGUNA, 1100.0f, 0.6f, 0.0f, 1700.0f },
    };
    for (unsigned k = 0; k < sizeof(malas) / sizeof(malas[0]); k++) REVISAR(!curva_es_valida(&malas[k]));

    /* Las 4 medidas el 3-dic: común = la menor (M4 a 1650 us ~ 339 g). */
    const curva_empuje_t medidas[NUM_MOTORES] = {
        { CURVA_EXPONENCIAL, 1192.0f, 181.85f, 0.0018f, 1950.0f },
        { CURVA_EXPONENCIAL, 1345.0f, 405.55f, 0.00365f, 1600.0f },
        { CURVA_EXPONENCIAL, 1084.0f, 209.31f, 0.00164f, 1750.0f },
        { CURVA_EXPONENCIAL, 1097.0f, 134.16f, 0.00228f, 1650.0f },
    };
    REVISAR(mezclador_fijar_curvas(medidas));
    REVISAR_CERCA(mezclador_curvas_comun_g(), 339.0f, 2.0f);
    /* Prioridad sobre la tabla y mismos gramos en los 4. */
    tabla_empuje_t t = tabla_prueba();
    for (float e = 0.1f; e <= 1.0f; e += 0.1f) {
        const float g = e * mezclador_curvas_comun_g();
        for (int m = 0; m < NUM_MOTORES; m++) REVISAR_CERCA(curva_gramos(&medidas[m], (float)empuje_a_us(&t, m, e)), g, 3.0f);
    }
    REVISAR(empuje_a_us(&t, MOTOR_M4, 1.0f) == 1650);       /* el motor más débil llega a su último pulso medido */
    REVISAR(empuje_a_us(&t, MOTOR_M2, 1.0f) < 1600);        /* el fuerte no */
    REVISAR(empuje_a_us(&t, MOTOR_M1, 0.0f) == ESC_US_PARADO);
    /* Una inválida: no se fija ninguna y vuelve la tabla. */
    curva_empuje_t una_mala[NUM_MOTORES];
    for (int m = 0; m < NUM_MOTORES; m++) una_mala[m] = medidas[m];
    una_mala[2].a = -1.0f;
    REVISAR(!mezclador_fijar_curvas(una_mala));
    REVISAR_CERCA(mezclador_curvas_comun_g(), 0.0f, 0.0f);
    REVISAR(!mezclador_fijar_curvas(NULL));
}

int main(void)
{
    CORRER(prueba_airmode);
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
    CORRER(prueba_espejo_guinada);
    CORRER(prueba_rampa);
    CORRER(prueba_curvas);
    CORRER(prueba_orientacion_v1m);
    CORRER(prueba_compensar_arranque);   /* al final: deja el mezclador sin compensar */
    return resultado_pruebas();
}
