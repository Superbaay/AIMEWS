/*
 * ajustes_nvs — PID, tabla de empuje y Kalman guardados en flash (NVS).
 * DUEÑO DE LA INTERFAZ: coordinador. Implementa D-ENLACE en ajustes_nvs.c.
 * main.c llama ajustes_iniciar() después de nvs_flash_init() y pasa lo leído a tarea_vuelo.
 */
#pragma once
#include "esp_err.h"
#include "contratos.h"

esp_err_t ajustes_iniciar(void);
/* Si no hay nada guardado (o está corrupto) devuelve los valores por defecto de contratos.h. */
void ajustes_leer_pid(ganancias_pid_t g[NUM_EJES_PID]);
esp_err_t ajustes_guardar_pid(const ganancias_pid_t g[NUM_EJES_PID]);
void ajustes_leer_empuje(tabla_empuje_t *t);         /* valida = false si no hay tabla */
esp_err_t ajustes_guardar_empuje(const tabla_empuje_t *t);
void ajustes_leer_kalman(kalman_ajuste_t *k);        /* KALMAN_AJUSTE_DEFECTO si no hay */
esp_err_t ajustes_guardar_kalman(const kalman_ajuste_t *k);
