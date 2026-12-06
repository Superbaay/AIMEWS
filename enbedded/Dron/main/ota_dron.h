/*
 * ota_dron — actualización del firmware por WiFi (OTA) desde el panel SAMATI.
 *
 * La API (API/Routers_BM/ota_rt.py) manda por el WebSocket:
 *   {"tipo":"comando","action":"ota","url":"/ota/firmware/3","version":"0.3.0","size":1070384}
 * y el dron:
 *   1. Descarga https://<api>/ota/firmware/3 con su token de máquina.
 *   2. Lo escribe en la partición OTA que NO está corriendo (ota_0 <-> ota_1).
 *   3. Avisa el avance al panel: {"tipo":"ota","estado":"descargando","porcentaje":40,...}
 *   4. Si todo cuadra (imagen válida, misma versión que anunció la API), reinicia.
 *
 * Seguridad en vuelo: la OTA SOLO se acepta con el dron DESARMADO (plan 8). Si
 * está armado responde {"tipo":"ota","estado":"error","detalle":"armado"}; si se
 * arma a mitad de la descarga, la descarga se aborta; y el reinicio final espera
 * a que esté desarmado (reiniciar corta la señal de los ESC: el dron caería).
 *
 * Seguridad (rollback): la versión nueva arranca "pendiente de verificar". Si en
 * OTA_TIEMPO_VERIFICAR_S no logra conectarse a la API (auth_ok) Y mostrar salud de
 * vuelo (IMU lista a >= 900 Hz, ESC iniciados, sin ERROR), el dron reinicia y el
 * bootloader vuelve SOLO a la versión anterior.
 *
 * Seguridad (origen, PROTOCOLO.md §6): solo versiones mayores que la instalada (o
 * cualquiera si el dron está en modo banco), mismo project_name, solo con TLS y,
 * con CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT, solo .bin firmados con la misma
 * clave que la versión que corre. Motores activos (armado o banco) = no hay OTA.
 */
#pragma once

#include <stdbool.h>
#include "vuelo_estado.h"

/* Llamar al arrancar: si esta versión acaba de llegar por OTA, arma el
 * temporizador que hace rollback si no se confirma a tiempo. */
void ota_revisar_arranque(void);

/* Llamar cuando la API acepta el token (auth_ok). No confirma por sí sola: falta la salud. */
void ota_al_autorizar(void);

/* Llamar a 10 Hz desde tarea_enlace con la telemetría (solo esa tarea): si venía de
 * una OTA, ya hubo auth_ok y hay salud de vuelo, confirma y cancela el rollback. */
void ota_revisar_confirmacion(const telemetria_vuelo_t *t);

/* Empieza la descarga en una tarea propia (no bloquea). false si hay motores activos,
 * no hay TLS, ya hay una OTA en curso o los datos no son válidos (avisa al panel). */
bool ota_iniciar(const char *ruta, const char *version, int tam, const char *sha256_hex);   // sha NULL = no vino

/* true si esta versión llegó por OTA y aún no se confirmó (hay rollback pendiente). Con
 * ella el enlace no deja armar (R2F-05): el rollback reinicia el ESP32. */
bool ota_version_sin_confirmar(void);

/* true mientras descarga/escribe. */
bool ota_en_curso(void);

/* Versión de este firmware (PROJECT_VER del CMakeLists, viaja dentro del .bin). */
const char *ota_version_actual(void);
