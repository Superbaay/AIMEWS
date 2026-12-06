/*
 * actitud — estimación de actitud con SOLO IMU (plan 5.4).
 *   - Kalman de 2 estados (ángulo, sesgo del giro) por eje: alabeo y cabeceo.
 *   - Filtro complementario en paralelo (comparación obligatoria + respaldo).
 *   - Guiñada: solo integración del giro (sin magnetómetro, deriva).
 * C puro. Interfaz fijada por el coordinador (Fase 0); implementa B-CONTROL en actitud.c.
 * Convenciones (marco FRD, signos, unidades): contratos.h.
 */
#pragma once
#include "contratos.h"

#ifdef __cplusplus
extern "C" {
#endif

/* sensor (ejes del chip, g y °/s) -> muestra en marco FRD con el montaje dado. */
void imu_a_cuerpo(const orientacion_imu_t *o, const float acel_sensor[3], const float giro_sensor[3],
                  muestra_imu_t *salida);

/* Ángulos del acelerómetro en FRD (fórmulas de contratos.h §1), grados. */
void angulos_acelerometro(const vec3_t *acel_g, float *alabeo, float *cabeceo);

/* --- Kalman de un eje --- */
typedef struct {
    float angulo;       /* grados */
    float sesgo;        /* °/s */
    float P[2][2];      /* covarianza */
} kalman_eje_t;

void kalman_iniciar(kalman_eje_t *k, float angulo_inicial);
/* Predicción con el giro y, si corregir, corrección con el ángulo del acelerómetro.
 * Devuelve el ángulo estimado. */
float kalman_paso(kalman_eje_t *k, const kalman_ajuste_t *aj, float giro_dps, float angulo_acel,
                  bool corregir, float dt);

/* --- Estimador completo (lo usa tarea_vuelo a 1 kHz) --- */
typedef struct {
    kalman_ajuste_t ajuste;
    kalman_eje_t alabeo, cabeceo;
    float comp_alabeo, comp_cabeceo;    /* filtro complementario (tau = 0.5 s, como tarea_imu.c) */
    float guinada;                      /* integrada, envuelta a -180..180 */
    vec3_t giro_filtrado;               /* p, q, r tras el paso bajo del estimador (lo usa el PID) */
    bool iniciado;
    bool ultima_corregida;              /* el último paso usó el acelerómetro (|f| en rango) */
    vec3_t f_lp;                        /* R6F-05: f filtrada (su módulo da el desvío de 1 g) */
    vec3_t w_lp;                        /* R6F-05: giro filtrado igual (la vibración no cuenta como giro) */
    float giro_lp;                      /* R6F-05: módulo del giro filtrado (giro sostenido) */
    float factor_r;                     /* R6F-05: último factor de la R adaptativa (diagnóstico) */
} estimador_t;

void estimador_iniciar(estimador_t *e, const kalman_ajuste_t *ajuste);
void estimador_fijar_ajuste(estimador_t *e, const kalman_ajuste_t *ajuste);
/* La primera muestra inicia los ángulos desde el acelerómetro (no desde 0). */
void estimador_paso(estimador_t *e, const muestra_imu_t *m, float dt);
void estimador_kalman(const estimador_t *e, actitud_t *salida);         /* lo que usa el PID */
void estimador_complementario(const estimador_t *e, actitud_t *salida); /* comparación (telemetría de banco) */

#ifdef __cplusplus
}
#endif
