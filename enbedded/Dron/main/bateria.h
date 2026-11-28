/*
 * bateria — voltaje del paquete 3S por el divisor de pines.h (ADC1, oneshot + calibración).
 * DUEÑO DE LA INTERFAZ: coordinador. Implementa C-HW en bateria.c.
 */
#pragma once
#include "esp_err.h"

esp_err_t bateria_iniciar(void);
/* V del paquete, promediado; < 0 si el ADC no está disponible. Llamar desde el núcleo 0 (~10 Hz). */
float bateria_leer_v(void);
