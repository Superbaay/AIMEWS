/*
 * armado — máquina de estados DESARMADO / ARMADO / FAILSAFE / ERROR (plan 5.8).
 * C PURO (sin ESP-IDF) para probarla en la PC: el tiempo entra como argumento.
 * DUEÑO DE LA INTERFAZ: coordinador. Implementa C-HW en armado.c (+ prueba en la PC).
 * Constantes: contratos.h (ARMAR_*, DESARMAR_*, CONTROL_*, FAILSAFE_*).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "contratos.h"

typedef struct {
    bool imu_lista;
    bool imu_falla;             /* la IMU dejó de responder -> ERROR */
    bool lazo_atrasado;         /* atraso > LAZO_ATRASO_MAX_MS -> ERROR */
    float alabeo, cabeceo;      /* grados (Kalman) */
    float acelerador;           /* 0..1 integrado */
    float palanca_potencia;     /* -1..1, último paquete */
    bool enlace_autorizado;
    uint32_t ms_sin_control;    /* desde el último paquete de palancas */
    float v_celda;              /* V por celda; < 0 = sin medida (no bloquea el armado) */
} entradas_armado_t;

typedef struct {
    estado_vuelo_t estado;
    modo_t modo;
    uint32_t ms_ralenti;        /* armado con acelerador en 0 */
    float t_failsafe_s;         /* tiempo dentro de FAILSAFE */
    float acelerador_failsafe;  /* acelerador de la rampa de descenso */
    char motivo[48];
} armado_t;

void armado_iniciar(armado_t *a);                     /* DESARMADO, MODO_VUELO */

/* Devuelven true si se aceptó; si no, a->motivo dice por qué. */
bool armado_pedir_armar(armado_t *a, const entradas_armado_t *e);
void armado_desarmar(armado_t *a, const char *motivo);
void armado_paro(armado_t *a);                        /* desde cualquier estado salvo ERROR -> DESARMADO */
bool armado_pedir_modo(armado_t *a, modo_t modo);     /* solo DESARMADO */

/* Transiciones automáticas, una vez por ms (dt_s = paso real). Devuelve el acelerador
 * que debe usarse este paso: el de la entrada en ARMADO, la rampa en FAILSAFE, 0 si no.
 * Reglas (5.8): inclinación > 60° desarma; 10 s armado en ralentí desarma;
 * > CONTROL_PERDIDO_MS o enlace caído -> FAILSAFE (en MODO_BANCO -> DESARMADO);
 * fin de FAILSAFE_DURACION_S -> DESARMADO; imu_falla o lazo_atrasado -> ERROR (no sale). */
float armado_paso(armado_t *a, const entradas_armado_t *e, float dt_s);

/* true si las palancas de actitud deben ir a 0 (nivelar): > CONTROL_VIGENTE_MS o FAILSAFE. */
bool armado_nivelar(const armado_t *a, const entradas_armado_t *e);

bool armado_motores_activos(const armado_t *a);       /* ARMADO o FAILSAFE */
