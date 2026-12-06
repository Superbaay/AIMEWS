/*
 * pid — PID con anti-windup y derivada sobre la MEDICIÓN filtrada (plan 5.5).
 * C puro. Interfaz fijada por el coordinador; implementa B-CONTROL en pid.c.
 * Ojo: el tipo se llama pid_ctrl_t (pid_t ya existe en POSIX).
 */
#pragma once
#include "contratos.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    ganancias_pid_t g;
    float limite_integral;      /* |ki * integral| máximo */
    float limite_salida;        /* |salida| máximo */
    float corte_derivada_hz;    /* 0 = sin filtro */
    float integral;             /* acumulado YA multiplicado por ki (así cambiar ki no da saltos) */
    float medida_previa;
    float derivada;             /* filtrada */
    bool primera;               /* el primer paso no calcula derivada (evita un pico) */
} pid_ctrl_t;

void pid_iniciar(pid_ctrl_t *p, ganancias_pid_t g, float limite_integral, float limite_salida,
                 float corte_derivada_hz);
void pid_fijar_ganancias(pid_ctrl_t *p, ganancias_pid_t g);   /* no reinicia la integral (salvo ki = 0: la borra) */
void pid_reset(pid_ctrl_t *p);                                /* integral y derivada a 0 */
/* salida = kp*e + I - kd*d(medida)/dt;  e = consigna - medida.
 * integral_en_cero = true: la integral se pone (y se mantiene) en 0 (acelerador en mínimo).
 * Anti-windup: la integral se limita a ±limite_integral y no crece si la salida satura
 * en la misma dirección del error.
 * consigna, medida o dt no finitos (NaN/inf): devuelve 0 y NO toca el estado. */
float pid_paso(pid_ctrl_t *p, float consigna, float medida, float dt, bool integral_en_cero);

/* Rango válido de ganancias para un eje (contratos.h: PID_*_MAX; nivel_* solo kp). */
bool pid_ganancias_validas(eje_pid_t eje, ganancias_pid_t g);

#ifdef __cplusplus
}
#endif
