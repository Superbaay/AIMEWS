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

/* VIGÍA (auditoría R1, L6-13): tarea en el núcleo 0 que corta las 4 salidas (pin en bajo, sin
 * pulsos: el ESC pierde la señal y para) si, con algún motor por encima de 1000 us, nadie
 * llama esc_escribir/esc_parar_todos en limite_ms (la tarea de vuelo se colgó). El corte se
 * QUEDA (esc_escribir ya no escribe) hasta reiniciar: es la única excepción documentada a la
 * regla de un solo escritor del LEDC, y solo actúa cuando el escritor está parado. */
esp_err_t esc_vigia_iniciar(uint32_t limite_ms);
bool esc_vigia_disparado(void);
