/*
 * controlador — PID en cascada (plan 5.5): ángulo (solo P, 500 Hz) -> velocidad (PID, 1 kHz).
 *
 *   palanca alabeo/cabeceo (-1..1) * CONSIGNA_ANGULO_MAX -> ángulo deseado
 *       -> P de nivel -> velocidad deseada (limitada a ±CONSIGNA_VEL_MAX)
 *       -> PID de velocidad con el giro medido -> u_alabeo / u_cabeceo
 *   palanca guiñada * CONSIGNA_GUINADA_MAX -> velocidad deseada -> PID -> u_guinada
 *
 * C puro. Interfaz fijada por el coordinador; implementa B-CONTROL en controlador.c.
 */
#pragma once
#include "contratos.h"
#include "pid.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Por debajo de este acelerador la integral de los 3 PID de velocidad se pone en 0
 * (en el suelo el dron no puede corregir y la integral crecería sin fin). */
#define CONTROL_ACELERADOR_MIN_INTEGRAL 0.15f

typedef struct {
    pid_ctrl_t vel[3];          /* 0 alabeo, 1 cabeceo, 2 guiñada (°/s -> u) */
    pid_ctrl_t nivel[2];        /* 0 alabeo, 1 cabeceo (° -> °/s) */
    float consigna_vel[3];      /* última salida del lazo externo (°/s), para telemetría */
    uint32_t pasos;             /* el lazo externo corre cada LAZO_EXTERNO_DIVISOR pasos */
} controlador_t;

void controlador_iniciar(controlador_t *c, const ganancias_pid_t g[NUM_EJES_PID]);
void controlador_fijar_ganancias(controlador_t *c, const ganancias_pid_t g[NUM_EJES_PID]);
void controlador_reset(controlador_t *c);   /* al armar, desarmar y entrar a failsafe */

/* Un paso de 1 kHz. palancas ya "limpias" (failsafe aplicado por quien llama: 0 en
 * alabeo/cabeceo/guiñada = nivelar). acelerador 0..1 ya integrado.
 * Devuelve la entrada del mezclador (potencia = acelerador). */
void controlador_paso(controlador_t *c, const actitud_t *actitud, const palancas_t *palancas,
                      float acelerador, float dt, entrada_mezcla_t *salida);

#ifdef __cplusplus
}
#endif
