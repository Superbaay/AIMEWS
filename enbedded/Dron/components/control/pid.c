/*
 * pid.c — PID con anti-windup y derivada sobre la MEDICIÓN filtrada (plan 5.5).
 *
 *   salida = kp·e + I − kd·d(medida)/dt,   e = consigna − medida
 *
 * Detalles que evitan accidentes:
 *   - Derivada sobre la medición y no sobre el error: si la palanca salta de
 *     golpe, d(consigna)/dt sería enorme y daría un pico a los motores. La
 *     medición (el giro) no salta, así que la derivada solo frena el movimiento real.
 *   - La derivada se filtra (paso bajo de 1er orden): derivar amplifica el ruido
 *     de vibración.
 *   - La integral se guarda YA multiplicada por ki: si se cambia ki en vuelo
 *     desde el panel, el término I no salta (con "ki · suma" saltaría).
 *   - Anti-windup: la integral se limita y deja de crecer si la salida ya está
 *     saturada en la misma dirección del error (crecería sin servir de nada y
 *     luego tardaría en "descargarse", dando un sobrepaso).
 */
#include <math.h>
#include "pid.h"

#define PI_F 3.14159265358979f

/* También atrapa NaN: lo manda a 0 ("no corregir"), nunca a un extremo (L6-08). */
static float limitar(float x, float lim)
{
    if (!isfinite(x)) return 0.0f;
    if (x > lim) return lim;
    if (x < -lim) return -lim;
    return x;
}

void pid_iniciar(pid_ctrl_t *p, ganancias_pid_t g, float limite_integral, float limite_salida,
                 float corte_derivada_hz)
{
    p->g = g;
    p->limite_integral = fabsf(limite_integral);
    p->limite_salida = fabsf(limite_salida);
    p->corte_derivada_hz = corte_derivada_hz > 0.0f ? corte_derivada_hz : 0.0f;
    pid_reset(p);
}

void pid_fijar_ganancias(pid_ctrl_t *p, ganancias_pid_t g)
{
    p->g = g;   /* la integral está en unidades de salida: cambiar ki no da saltos */
    /* Pero ki = 0 significa "sin término I": si la integral se quedara congelada (hasta
     * ±limite_integral) el ajuste típico en banco ("la I oscila -> ki = 0") no haría
     * nada hasta desarmar (L6-09). */
    if (!(g.ki > 0.0f)) p->integral = 0.0f;
}

void pid_reset(pid_ctrl_t *p)
{
    p->integral = 0.0f;
    p->derivada = 0.0f;
    p->medida_previa = 0.0f;
    p->primera = true;   /* el siguiente paso no deriva: no hay medida previa válida */
}

float pid_paso(pid_ctrl_t *p, float consigna, float medida, float dt, bool integral_en_cero)
{
    /* Una medida o consigna NaN/inf (dato corrupto) NO entra al estado: si llegara a
     * medida_previa o a la integral, la salida quedaría en NaN hasta el siguiente reset
     * (L6-08). Se devuelve 0 ("no corregir" este ms) y el estado sigue como estaba. */
    if (!isfinite(consigna) || !isfinite(medida) || !isfinite(dt)) return 0.0f;
    float error = consigna - medida;

    /* ---- Derivada de la medición, filtrada ---- */
    if (p->primera || !(dt > 0.0f)) {
        /* Primer paso (o dt inválido): no hay de dónde derivar. Derivar contra
         * medida_previa = 0 daría un pico enorme justo al armar. */
        p->derivada = 0.0f;
        p->primera = false;
    } else {
        float d_cruda = (medida - p->medida_previa) / dt;
        if (p->corte_derivada_hz > 0.0f) {
            /* Paso bajo de 1er orden: y += a·(x − y), a = dt / (dt + 1/(2π·fc)). */
            float a = dt / (dt + 1.0f / (2.0f * PI_F * p->corte_derivada_hz));
            p->derivada += a * (d_cruda - p->derivada);
        } else {
            p->derivada = d_cruda;
        }
    }
    p->medida_previa = medida;

    float termino_p = p->g.kp * error;
    float termino_d = -p->g.kd * p->derivada;   /* signo menos: frena el cambio de la medida */

    /* ---- Integral con anti-windup ---- */
    if (integral_en_cero) {
        /* Acelerador en mínimo: en el suelo el dron no puede corregir y la
         * integral crecería sin fin; al despegar daría un tirón. */
        p->integral = 0.0f;
    } else if (dt > 0.0f) {
        float candidata = limitar(p->integral + p->g.ki * error * dt, p->limite_integral);
        float salida_candidata = termino_p + candidata + termino_d;
        /* Integración condicional: si con la integral nueva la salida se pasa del
         * límite y el error empuja hacia ESE mismo lado, no se integra. Si el error
         * cambia de signo, sí se integra (la integral empieza a bajar enseguida). */
        bool satura_arriba = salida_candidata > p->limite_salida && error > 0.0f;
        bool satura_abajo = salida_candidata < -p->limite_salida && error < 0.0f;
        if (!satura_arriba && !satura_abajo && isfinite(candidata)) {
            p->integral = candidata;
        }
    }

    return limitar(termino_p + p->integral + termino_d, p->limite_salida);
}

/* x en [0, max] (falso también para NaN, porque toda comparación con NaN es falsa). */
static bool en_rango(float x, float max)
{
    return x >= 0.0f && x <= max;
}

bool pid_ganancias_validas(eje_pid_t eje, ganancias_pid_t g)
{
    switch (eje) {
    case PID_VEL_ALABEO:
    case PID_VEL_CABECEO:
    case PID_VEL_GUINADA:
        return en_rango(g.kp, PID_KP_MAX) && en_rango(g.ki, PID_KI_MAX) && en_rango(g.kd, PID_KD_MAX);
    case PID_NIVEL_ALABEO:
    case PID_NIVEL_CABECEO:
        /* El lazo de ángulo es solo P (plan 5.5): ki y kd tienen que ser 0. */
        return en_rango(g.kp, PID_NIVEL_KP_MAX) && g.ki == 0.0f && g.kd == 0.0f;
    default:
        return false;
    }
}
