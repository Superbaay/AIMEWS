/*
 * nucleos.h — reparto de núcleos y prioridades del firmware (dueño: coordinador).
 * El núcleo 1 queda SOLO para el lazo de vuelo; WiFi, TLS, JSON y OTA van en el 0
 * (plan 3). Mismos valores que sensores.h de Examples/Dron_telemetria_ws.
 */
#pragma once

#define NUCLEO_VUELO        1
#define NUCLEO_SISTEMA      0
#define PRIORIDAD_ENLACE    2   /* telemetría y comandos: la más baja (la red no debe frenar nada) */

/* Sensores (sensores.c, núcleo 0). Valores del ejemplo, medidos ahí:
 * el barómetro comparte el candado del bus I2C con el IMU del lazo de vuelo. Si una
 * tarea de red (lwIP = 18) lo dejara sin CPU con el candado tomado, el IMU esperaría
 * el bus y su FIFO se desbordaría (visto durante los handshakes TLS). Con 19 nadie de
 * la red lo frena; casi no usa CPU (~0.3 ms de cada 10, el resto duerme). */
#define PRIORIDAD_BAROMETRO 19
#define PRIORIDAD_GPS       4
#define PRIORIDAD_LIDAR     5   /* su driver lee el UART2 con prioridad 6 */
