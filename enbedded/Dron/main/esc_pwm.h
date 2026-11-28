/*
 * esc_pwm — 4 salidas de pulso de servo/ESC con el LEDC (plan 5.7).
 * DUEÑO DE LA INTERFAZ: coordinador. Implementa C-HW en esc_pwm.c.
 */
#pragma once
#include <stdint.h>
#include "esp_err.h"
#include "contratos.h"

/* hz: 50 (cualquier ESC) o hasta 400 si el firmware del ESC lo admite (Kconfig DRON_ESC_HZ).
 * Arranca TODAS las salidas en ESC_US_PARADO. Pines: pines.h. */
esp_err_t esc_iniciar(uint32_t hz);
/* Recorta cada valor a [ESC_US_PARADO, ESC_US_MAXIMO]; actualiza los 4 canales. Seguro desde el núcleo 1. */
void esc_escribir(const uint16_t us[NUM_MOTORES]);
void esc_parar_todos(void);     /* 1000 us en los 4 */
