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
/* Contador de encendidos en NVS (+1 por llamada; 0 = NVS no disponible). R4F-06. */
uint32_t ajustes_contar_arranque(void);

/* Credenciales fuera del .bin (auditoría R1 L5-07). Partición "cred" (partitions.csv),
 * espacio "cred", claves de texto: wifi_ssid, wifi_pass, wifi_ssid2, wifi_pass2, maq_pass.
 * Se graba UNA vez por USB (PROTOCOLO.md §6). Solo pisa los campos que existan; devuelve
 * cuántos leyó (0 = sin partición o vacía: se quedan los de Kconfig). */
typedef struct {
    char wifi_ssid[33];
    char wifi_pass[65];
    char wifi_ssid2[33];
    char wifi_pass2[65];
    char maquina_pass[64];
} credenciales_t;
int ajustes_leer_credenciales(credenciales_t *c);
