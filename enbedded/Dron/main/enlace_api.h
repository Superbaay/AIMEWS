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

/* Arranca WiFi, pide token, abre el WebSocket y la tarea de telemetría.
 * No bloquea: si la red falla, reintenta sola en segundo plano.
 * Llamar DESPUÉS de ajustes_iniciar() (lee el PID y la tabla de empuje guardados). */
void enlace_api_iniciar(void);

/* true si la API ya aceptó el token (auth_ok). */
bool enlace_api_conectado(void);

/* Manda un texto por el WebSocket si está conectado (lo usa ota_dron.c). */
void enlace_api_enviar(const char *texto, int largo);

/* Token de máquina vigente (para la cabecera Authorization de la descarga OTA). */
const char *enlace_api_token(void);

/* "https://<host>:<puerto>" + ruta. Devuelve la longitud o -1 si no cabe. */
int enlace_api_url(char *salida, size_t tam, const char *ruta);
