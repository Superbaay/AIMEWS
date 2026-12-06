/*
 * enlace_api — WiFi + token de máquina + WebSocket con la API SAMATI (dron v1 mejorado).
 *
 * Basado en Examples/Dron_telemetria_ws/main/enlace_api.c (probado en la placa).
 * Protocolo completo: PROTOCOLO.md (contrato del coordinador). Resumen:
 *   1. POST /machine_rt/token_machine            -> {"token": "..."}
 *   2. ws(s)://<api>/ws/machine, primer mensaje   {"token": "..."}
 *   3. La API responde {"tipo":"auth_ok"}: el dron manda estado_dron y desde
 *      entonces telemetría a CONFIG_DRON_TELEMETRIA_HZ (10 Hz).
 *   4. Comandos del panel {"tipo":"comando","action":...}: armar, desarmar,
 *      paro_emergencia, modo, pid, pid_leer, iniciar_autoprueba, probar_motor,
 *      calibrar_esc, empuje_guardar, empuje_leer, ota.
 *   5. Palancas {"tipo":"control","action":"movimiento","ejes":{...}} a 10 Hz.
 *
 * Todo corre en el núcleo 0 con prioridad baja. Nada de aquí toca los motores:
 * los comandos pasan al núcleo 1 por la cola de vuelo_estado.h, que es quien
 * decide si se aceptan (es el único que conoce el estado real en ese ms).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "vuelo_estado.h"

/* Arranca WiFi, pide token, abre el WebSocket y la tarea de telemetría.
 * No bloquea: si la red falla, reintenta sola en segundo plano.
 * Llamar DESPUÉS de ajustes_iniciar() (lee el PID y la tabla de empuje guardados). */
void enlace_api_iniciar(void);

/* true si la API ya aceptó el token (auth_ok). */
bool enlace_api_conectado(void);

/* Manda un texto por el WebSocket si está conectado (lo usa ota_dron.c). */
void enlace_api_enviar(const char *texto, int largo);

/* Copia del token de máquina vigente (cabecera Authorization de la descarga OTA).
 * Se copia bajo candado: tarea_enlace puede estar renovándolo (auditoría R1 L5-08). */
void enlace_api_copiar_token(char *salida, size_t tam);

/* Motores con señal: armado (ARMADO/FAILSAFE) o prueba de banco en marcha
 * (algún pulso > 1000 us desarmado). Con esto se bloquean OTA y NVS (L5-05). */
bool enlace_api_motores_activos(void);

/* ---- Partes puras (se prueban en la PC: test_pc_enlace) que usa ota_dron.c ---- */

/* Compara "1.2.3" con "1.2.4" (hasta 4 números; lo que sigue al último, p. ej.
 * "-dev", se ignora). false si alguna es ilegible; si no, *cmp = -1, 0 o 1. */
bool enlace_comparar_versiones(const char *a, const char *b, int *cmp);

/* {"tipo":"ota",...} con escape y control de desborde (L5-11). -1 si no cabe. */
int enlace_armar_aviso_ota(char *m, size_t tam, const char *estado, const char *version,
                           const char *version_actual, int porcentaje, const char *detalle);

/* "sha256" de la orden OTA (64 hex) -> 32 bytes. false si no es eso. */
bool enlace_hex_a_sha256(const char *hex, uint8_t sha[32]);

/* Salud mínima para confirmar una versión llegada por OTA (L5-15): IMU lista a
 * >= 900 Hz, ESC iniciados y sin ERROR. */
bool enlace_salud_para_confirmar_ota(const telemetria_vuelo_t *t);

/* "https://<host>:<puerto>" + ruta. Devuelve la longitud o -1 si no cabe. */
int enlace_api_url(char *salida, size_t tam, const char *ruta);
