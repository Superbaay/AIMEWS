/*
 * stub_control.c — SOLO si aún no existen components/control/pid.c o mezclador.c
 * (los escribe B-CONTROL en paralelo). Imita las reglas de pid.h y mezclador.h
 * para poder probar el parseo; correr_prueba.py usa los reales en cuanto existen.
 */
#include <math.h>
#include "contratos.h"
#include "mezclador.h"
#include "pid.h"

#ifndef CON_PID_REAL
bool pid_ganancias_validas(eje_pid_t eje, ganancias_pid_t g)
{
    if (!isfinite(g.kp) || !isfinite(g.ki) || !isfinite(g.kd)) return false;
    if (g.kp < 0 || g.ki < 0 || g.kd < 0) return false;
    if (eje >= PID_NIVEL_ALABEO) return g.kp <= PID_NIVEL_KP_MAX && g.ki == 0 && g.kd == 0;
    return g.kp <= PID_KP_MAX && g.ki <= PID_KI_MAX && g.kd <= PID_KD_MAX;
}
#endif

#ifndef CON_MEZCLADOR_REAL
bool tabla_empuje_es_valida(const tabla_empuje_t *t)
{
    if (t == NULL || !t->valida) return false;
    for (int i = 0; i < NUM_MOTORES; i++) {
        for (int k = 0; k < EMPUJE_PUNTOS; k++) {
            if (!isfinite(t->gramos[i][k]) || t->gramos[i][k] < 0) return false;
            if (k > 0 && !(t->gramos[i][k] > t->gramos[i][k - 1])) return false;
        }
        if (!(t->gramos[i][EMPUJE_PUNTOS - 1] > 0)) return false;
    }
    return true;
}

float tabla_empuje_comun_g(const tabla_empuje_t *t)
{
    if (!tabla_empuje_es_valida(t)) return 0.0f;
    float menor = t->gramos[0][EMPUJE_PUNTOS - 1];
    for (int i = 1; i < NUM_MOTORES; i++) {
        if (t->gramos[i][EMPUJE_PUNTOS - 1] < menor) menor = t->gramos[i][EMPUJE_PUNTOS - 1];
    }
    return menor;
}
#endif
