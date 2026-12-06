/*
 * sensores.h — barómetro, GPS y LiDAR del dron v1 mejorado (núcleo 0).
 *
 * Mismo cableado y mismas tareas que Examples/Dron_telemetria_ws (verificado en
 * la placa): barómetro HW-291 en el bus I2C del IMU (12/15, 0x77), GPS NEO-6M en
 * UART1 (18/17) y LiDAR TF Mini Plus en UART2 (6/7). Ver pines.h.
 *
 * Cada tarea escribe SOLO su bloque; el enlace (telemetría 10 Hz) y el monitor
 * copian todo de una vez. Como vuelo_estado.h: spinlock con secciones que solo
 * copian números. El lazo de vuelo (núcleo 1) NO depende de estos sensores: si
 * falta uno, el dron vuela igual y el panel pinta "—".
 *
 * La primera parte (structs) es C puro: la incluye la prueba en la PC del enlace.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool listo;                 // init correcto y referencia del suelo tomada
    float presion_hpa;
    float temp_c;
    float altura_m;             // relativa al punto de arranque (o al último cero_altura)
    float hz;
    uint32_t errores_i2c;
    bool tomando_cero;          // cero_altura en curso (~1.3 s): no se arma (R3F-12)
} estado_barometro_t;

typedef struct {
    bool listo;                 // el GPS responde y llegan medidas
    bool fix;                   // posición válida
    uint8_t tipo_fix;           // 1 sin fix, 2 = 2D, 3 = 3D
    double latitud, longitud;
    float altitud_m;            // sobre el nivel del mar
    float velocidad_ms;
    float rumbo_deg;
    float hdop;
    uint8_t satelites_usados, satelites_vista;
    float hz;
    uint32_t frases_malas;
} estado_gps_t;

typedef struct {
    bool listo;                 // el sensor respondió y llegan tramas
    bool valido;                // hay medida filtrada reciente (fuerza suficiente, en rango)
    float distancia_m;          // mediana de las últimas medidas válidas, sin el offset de montaje
    uint16_t cruda_cm;          // última medida tal cual
    uint16_t fuerza;            // fuerza de la señal: <100 poco fiable
    float temp_c;               // temperatura interna del sensor
    float hz;                   // tramas/s reales
    uint32_t invalidas;         // medidas descartadas en el último segundo
    uint32_t tramas_malas;      // checksum incorrecto (acumulado)
} estado_lidar_t;

typedef struct {
    /* Qué sensores trae ESTE firmware (Kconfig DRON_BAROMETRO/GPS/LIDAR). Con uno
     * en false no se crea su tarea ni se anuncia en estado_dron. */
    bool con_baro, con_gps, con_lidar;
    estado_barometro_t baro;
    estado_gps_t gps;
    estado_lidar_t lidar;
} estado_sensores_t;

#ifndef ENLACE_API_PRUEBA_PC
#include "driver/i2c_master.h"

/* Copia atómica de todo. */
void sensores_leer(estado_sensores_t *copia);

/* Escrituras de cada tarea. */
void sensores_escribir_baro(const estado_barometro_t *baro);
void sensores_escribir_gps(const estado_gps_t *gps);
void sensores_escribir_lidar(const estado_lidar_t *lidar);

/* Comando "cero_altura" del panel: el barómetro toma la presión actual como altura 0. */
void sensores_pedir_cero_altura(void);
bool sensores_tomar_cero_altura(void);

/* main.c, ANTES de iniciar el IMU: inicia el barómetro en el bus compartido (si el
 * bus quedó trabado tras flashear, su init lo libera) y crea su tarea. */
void sensores_iniciar_i2c(i2c_master_bus_handle_t bus);

/* main.c, después de crear la tarea de vuelo: tareas del GPS y del LiDAR (se
 * inician dentro de su tarea y reintentan solas si el sensor no está). */
void sensores_iniciar_uart(void);

/* Tareas (las crea este módulo). */
void tarea_barometro(void *ms5611_handle);
void tarea_gps(void *arg);
void tarea_lidar(void *arg);
#endif
