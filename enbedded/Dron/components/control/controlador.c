/*
 * controlador.c — PID en cascada (plan 5.5).
 *
 *   lazo EXTERNO (ángulo, solo P, cada LAZO_EXTERNO_DIVISOR pasos = 500 Hz):
 *       ángulo deseado − ángulo estimado  ->  velocidad deseada (°/s)
 *   lazo INTERNO (velocidad, PID completo, cada paso = 1 kHz):
 *       velocidad deseada − giro medido   ->  corrección u (fracción de empuje)
 *
 * Por qué en cascada: el giroscopio responde al instante y casi sin ruido, así que
 * el lazo interno frena rápido un golpe de viento; el externo solo decide "a qué
 * velocidad quiero girar para llegar al ángulo". Así lo hacen Betaflight y PX4.
 *
 * Comprobación de signos (prueba 7.1-c): ala derecha abajo (alabeo +10°), palancas
 * en 0 -> error de ángulo −10° -> velocidad deseada negativa -> u_alabeo < 0 ->
 * en el mezclador suben M1 y M2 (lado derecho), que levantan el ala caída.
 */
#include <math.h>
#include <string.h>
#include "controlador.h"

static float acotar(float x, float min, float max)
{
    if (!(x >= min)) return min;   /* NaN -> min; aquí min es -1 y luego se multiplica */
    if (x > max) return max;
    return x;
}

/* Palanca -1..1 "limpia": un NaN de un JSON mal formado se vuelve 0 (= nivelar). */
static float palanca(float x)
{
    return isfinite(x) ? acotar(x, -1.0f, 1.0f) : 0.0f;
}

void controlador_iniciar(controlador_t *c, const ganancias_pid_t g[NUM_EJES_PID])
{
    memset(c, 0, sizeof(*c));
    static const eje_pid_t ejes_vel[3] = { PID_VEL_ALABEO, PID_VEL_CABECEO, PID_VEL_GUINADA };
    for (int i = 0; i < 3; i++) {
        pid_iniciar(&c->vel[i], g[ejes_vel[i]], PID_LIMITE_INTEGRAL, PID_LIMITE_SALIDA,
                    PID_DERIVADA_CORTE_HZ);
    }
    /* El lazo de ángulo es solo P: sin integral (límite 0) y sin filtro de derivada.
     * Su salida es una velocidad, limitada a ±CONSIGNA_VEL_MAX. */
    pid_iniciar(&c->nivel[0], g[PID_NIVEL_ALABEO], 0.0f, CONSIGNA_VEL_MAX, 0.0f);
    pid_iniciar(&c->nivel[1], g[PID_NIVEL_CABECEO], 0.0f, CONSIGNA_VEL_MAX, 0.0f);
    controlador_reset(c);
}

void controlador_fijar_ganancias(controlador_t *c, const ganancias_pid_t g[NUM_EJES_PID])
{
    /* No reinicia integrales: se puede ajustar desde el panel con el dron en el banco. */
    pid_fijar_ganancias(&c->vel[0], g[PID_VEL_ALABEO]);
    pid_fijar_ganancias(&c->vel[1], g[PID_VEL_CABECEO]);
    pid_fijar_ganancias(&c->vel[2], g[PID_VEL_GUINADA]);
    pid_fijar_ganancias(&c->nivel[0], g[PID_NIVEL_ALABEO]);
    pid_fijar_ganancias(&c->nivel[1], g[PID_NIVEL_CABECEO]);
}

void controlador_reset(controlador_t *c)
{
    for (int i = 0; i < 3; i++) pid_reset(&c->vel[i]);
    for (int i = 0; i < 2; i++) pid_reset(&c->nivel[i]);
    for (int i = 0; i < 3; i++) c->consigna_vel[i] = 0.0f;
    c->pasos = 0;   /* el primer paso tras el reset corre también el lazo externo */
}

void controlador_paso(controlador_t *c, const actitud_t *actitud, const palancas_t *palancas,
                      float acelerador, float dt, entrada_mezcla_t *salida)
{
    /* ---- Lazo externo (ángulo) cada LAZO_EXTERNO_DIVISOR pasos ---- */
    if (c->pasos % LAZO_EXTERNO_DIVISOR == 0u) {
        float dt_externo = dt * (float)LAZO_EXTERNO_DIVISOR;
        float alabeo_deseado = palanca(palancas->alabeo) * CONSIGNA_ANGULO_MAX;
        float cabeceo_deseado = palanca(palancas->cabeceo) * CONSIGNA_ANGULO_MAX;
        /* integral_en_cero = true siempre: este lazo es solo P. */
        c->consigna_vel[0] = pid_paso(&c->nivel[0], alabeo_deseado, actitud->alabeo, dt_externo, true);
        c->consigna_vel[1] = pid_paso(&c->nivel[1], cabeceo_deseado, actitud->cabeceo, dt_externo, true);
    }
    c->pasos++;

    /* Guiñada en modo VELOCIDAD (sin magnetómetro no hay rumbo absoluto en el que
     * confiar): la palanca manda directamente °/s. Se actualiza cada paso. */
    c->consigna_vel[2] = palanca(palancas->guinada) * CONSIGNA_GUINADA_MAX;

    /* ---- Lazo interno (velocidad) cada paso ---- */
    /* Con poco acelerador el dron está en el suelo: la integral no puede hacer
     * nada útil y crecería; al despegar daría un tirón. */
    bool integral_en_cero = !(acelerador >= CONTROL_ACELERADOR_MIN_INTEGRAL);
    salida->u_alabeo = pid_paso(&c->vel[0], c->consigna_vel[0], actitud->vel_alabeo, dt, integral_en_cero);
    salida->u_cabeceo = pid_paso(&c->vel[1], c->consigna_vel[1], actitud->vel_cabeceo, dt, integral_en_cero);
    salida->u_guinada = pid_paso(&c->vel[2], c->consigna_vel[2], actitud->vel_guinada, dt, integral_en_cero);
    salida->potencia = acelerador;
}
