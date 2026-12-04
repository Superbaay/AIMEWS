/*
 * curvas_empuje.h — ecuaciones de empuje medidas con báscula el 3-dic-2026 (página samati-motores-web,
 * datos en Cloudcode/samati-motores-web/datos_empuje.json). Las aplica tarea_vuelo al arrancar si
 * Kconfig DRON_CURVAS_EMPUJE = y (prioridad sobre la tabla de empuje de NVS y el mapeo lineal).
 *
 *   EXPONENCIAL: g = a·(e^(b·(us − u0)) − 1)      LINEAL: g = a·(us − u0)
 *
 * Ajuste por mínimos cuadrados; "desvío" = error cuadrático medio contra lo medido (báscula ±5 g -> empuje ±7 g).
 *   M1: exponencial desvío  4.7 g  (lineal: a 0.6862, u0 1265, desvío 25.7 g)   medido 1200–1950 us, 530 g
 *   M2: exponencial desvío 11.3 g  (lineal: a 2.4457, u0 1361, desvío 25.4 g)   medido 1350–1600 us, 623 g
 *   M3: exponencial desvío  7.3 g  (lineal: a 0.6196, u0 1139, desvío 17.9 g)   medido 1100–1750 us, 415 g
 *   M4: exponencial desvío  4.0 g  (lineal: a 0.6030, u0 1145, desvío 16.3 g)   medido 1100–1650 us, 339 g
 * Para usar la recta en un motor: { CURVA_LINEAL, u0, a, 0.0f, us_max } con los valores de arriba.
 *
 * us_max = último pulso medido: nunca se manda más ni se supone más empuje. Empuje común máximo = 339 g
 * por motor (M4) -> 1356 g para un dron de 1144 g (relación 1.19: flota al ~84 %). Para más margen hay
 * que medir M3 y M4 a pulsos más altos y actualizar aquí.
 */
#pragma once
#include "contratos.h"

static const curva_empuje_t CURVAS_EMPUJE_MEDIDAS[NUM_MOTORES] = {
    [MOTOR_M1] = { CURVA_EXPONENCIAL, 1192.0f, 181.85f, 0.00180f, 1950.0f },
    [MOTOR_M2] = { CURVA_EXPONENCIAL, 1345.0f, 405.55f, 0.00365f, 1600.0f },
    [MOTOR_M3] = { CURVA_EXPONENCIAL, 1084.0f, 209.31f, 0.00164f, 1750.0f },
    [MOTOR_M4] = { CURVA_EXPONENCIAL, 1097.0f, 134.16f, 0.00228f, 1650.0f },
};
