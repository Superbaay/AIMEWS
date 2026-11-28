/*
 * tarea_vuelo — el lazo de vuelo a 1 kHz en el núcleo 1 (plan 3 y 5.3).
 *
 *   IMU (FIFO, cada 2 muestras) -> imu_a_cuerpo (FRD) -> estimador (Kalman)
 *     -> comandos (cola) -> armado -> acelerador -> controlador (PID en cascada)
 *     -> mezclador -> esc_escribir
 *
 * Por qué un núcleo solo para esto: si el WiFi o el TLS tardan 20 ms en el mismo
 * núcleo que el PID, el dron "se queda ciego" 20 ms y se ladea. El núcleo 0 (WiFi,
 * JSON, OTA) habla con este solo por vuelo_estado (cola + spinlock).
 *
 * DUEÑO: C-HW.
 */
#pragma once

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "contratos.h"
#include "mpu6x00.h"
#include "vuelo_estado.h"
#include "nucleos.h"   /* NUCLEO_VUELO / NUCLEO_SISTEMA (coordinador) */

/* Casi la máxima: por encima de todo lo del núcleo 1 salvo el temporizador del
 * sistema. Igual que PRIORIDAD_IMU del ejemplo (probado a 1 kHz sin pérdidas). */
#define PRIORIDAD_VUELO     (configMAX_PRIORITIES - 2)
#define PILA_TAREA_VUELO    6144    /* bytes; el Kalman y el PID usan pocos floats */

/* Lo que main.c le pasa a la tarea. main.c lo guarda en una variable static (la
 * tarea lo copia al arrancar, pero así no depende de cuándo se copie). */
typedef struct {
    mpu_handle_t imu;                       /* NULL si la IMU no respondió -> ERROR */
    bool esc_ok;                            /* esc_iniciar() devolvió ESP_OK; si no -> ERROR */
    ganancias_pid_t pid[NUM_EJES_PID];      /* leídas de NVS (ajustes_leer_pid) */
    tabla_empuje_t tabla;                   /* ajustes_leer_empuje */
    kalman_ajuste_t kalman;                 /* ajustes_leer_kalman */
} config_tarea_vuelo_t;

/* arg: const config_tarea_vuelo_t *. Crear con xTaskCreatePinnedToCore(..., NUCLEO_VUELO). */
void tarea_vuelo(void *arg);

/* ---------------------------------------------------------------------------
 *  Lado del NÚCLEO 1 de vuelo_estado (implementado en vuelo_estado.c).
 *  No está en vuelo_estado.h (interfaz del coordinador para el enlace) porque
 *  solo lo usa tarea_vuelo: así el enlace no puede, ni por error, sacar
 *  comandos de la cola o escribir la telemetría del vuelo.
 * ------------------------------------------------------------------------- */
typedef struct {
    palancas_t palancas;        /* último paquete "movimiento" */
    bool hay_palancas;          /* llegó al menos uno desde el arranque */
    uint32_t ms_sin_control;    /* medido con el reloj del dron al RECIBIR el paquete */
    bool enlace_autorizado;
    float v_bateria;            /* V; < 0 = sin medida */
} entradas_enlace_t;

/* No bloquea: true si había un comando y lo copia en cmd. */
bool vuelo_tomar_comando(comando_vuelo_t *cmd);
void vuelo_leer_entradas(entradas_enlace_t *e);
/* Copia la telemetría (el campo v_bateria lo pone vuelo_estado, no la tarea). */
void vuelo_escribir_telemetria(const telemetria_vuelo_t *t);
