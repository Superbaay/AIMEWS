/*
 * mezclador — mezcla en X + saturación + linealización de empuje (plan 5.6 y 5.6b)
 * y acelerador integrado desde la palanca del panel.
 * C puro. Interfaz fijada por el coordinador; implementa B-CONTROL en mezclador.c.
 */
#pragma once
#include "contratos.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Mezcla (fórmulas de contratos.h §3) y saturación con ralentí mínimo.
 * Con entrada->potencia <= 0 y ralenti = 0 todos los motores salen a ESC_US_PARADO. */
void mezclador_mezclar(const entrada_mezcla_t *entrada, const tabla_empuje_t *tabla, float ralenti,
                       salida_mezcla_t *salida);

/* Empuje pedido 0..1 -> pulso del motor (contratos.h: linealización). tabla NULL o no
 * válida = mapeo lineal. Resultado SIEMPRE en [ESC_US_PARADO, ESC_US_MAXIMO]. */
uint16_t empuje_a_us(const tabla_empuje_t *tabla, int motor, float empuje);

/* Compensación del punto de arranque de cada motor+ESC, solo para el mapeo lineal (sin tabla de
 * empuje: la tabla ya trae la curva real de cada motor). arranque_us[m] = pulso al que ese motor
 * empieza a girar (medido en banco). Se remapea el pulso lineal por tramos para que los 4 arranquen
 * con el MISMO empuje pedido: 1000 -> 1000, arranque del más temprano -> arranque_us[m] y
 * US_LINEAL_MAX -> US_LINEAL_MAX. Devuelve false (y deja SIN compensar) si algún valor está fuera
 * de (ESC_US_PARADO, US_LINEAL_MAX) o si arranque_us es NULL. */
bool mezclador_fijar_arranque(const uint16_t arranque_us[NUM_MOTORES]);

/* Sentido de giro de las hélices. false = "Quad X" de Betaflight (contratos.h §3: M1 y M4 CW,
 * M2 y M3 CCW). true = ESPEJO: los cuatro al revés (M1 y M4 CCW, M2 y M3 CW, con sus hélices
 * acordes) -> solo cambia el signo de la guiñada; alabeo y cabeceo no dependen del giro. */
void mezclador_fijar_espejo(bool espejo);

/* Limitador de rampa por motor (como MOT_SLEW_UP/DN_TIME de ArduPilot): devuelve "actual"
 * movido hacia "pedido" como mucho paso_max_us. paso_max_us == 0 -> sin límite (devuelve pedido).
 * Evita escalones grandes de pulso, que con hélices grandes hacen perder la sincronía al ESC. */
uint16_t mezclador_rampa(uint16_t actual, uint16_t pedido, uint16_t paso_max_us);

/* La tabla sirve si tabla->valida == true (la puso quien la guardó) Y cada motor tiene gramos >= 0 y estrictamente crecientes y el
 * último punto > 0. Si no, se usa el mapeo lineal (y se avisa en telemetría). */
bool tabla_empuje_es_valida(const tabla_empuje_t *tabla);

/* Empuje común máximo en gramos (el menor de los máximos); 0 si la tabla no es válida. */
float tabla_empuje_comun_g(const tabla_empuje_t *tabla);

/* Acelerador integrado: palanca -1..1 (vuelve a 0 al soltarla en el panel) ->
 * acelerador 0..1 que sube/baja a ACELERADOR_TASA_POR_S y se queda al soltar.
 * Zona muerta ACELERADOR_ZONA_MUERTA. */
float acelerador_actualizar(float acelerador, float palanca_potencia, float dt);

#ifdef __cplusplus
}
#endif
