/*
 * nucleos.h — reparto de núcleos y prioridades del firmware (dueño: coordinador).
 * El núcleo 1 queda SOLO para el lazo de vuelo; WiFi, TLS, JSON y OTA van en el 0
 * (plan 3). Mismos valores que sensores.h de Examples/Dron_telemetria_ws.
 */
#pragma once

#define NUCLEO_VUELO        1
#define NUCLEO_SISTEMA      0
#define PRIORIDAD_ENLACE    2   /* telemetría y comandos: la más baja (la red no debe frenar nada) */
