/*
 * mezclador.c — mezcla en X + saturación + linealización de empuje (plan 5.6 y 5.6b)
 * y acelerador integrado desde la palanca del panel.
 *
 * Fórmulas y numeración de motores: contratos.h §3.
 */
#include <math.h>
#include "mezclador.h"

/* Coeficientes de la mezcla por motor: { alabeo, cabeceo, guiñada } (contratos.h §3).
 *   u_alabeo  > 0 (girar a la derecha)  -> suben los de la IZQUIERDA (M3, M4)
 *   u_cabeceo > 0 (nariz arriba)        -> suben los del FRENTE (M2, M4)
 *   u_guinada > 0 (girar a la derecha)  -> suben los CCW (M2, M3): su par de
 *                                          reacción empuja el cuerpo en sentido horario */
static const float COEF_MEZCLA[NUM_MOTORES][3] = {
    [MOTOR_M1] = { -1.0f, -1.0f, -1.0f },   /* atrás-derecha,   CW  */
    [MOTOR_M2] = { -1.0f, +1.0f, +1.0f },   /* frente-derecha,  CCW */
    [MOTOR_M3] = { +1.0f, -1.0f, +1.0f },   /* atrás-izquierda, CCW */
    [MOTOR_M4] = { +1.0f, +1.0f, -1.0f },   /* frente-izquierda, CW */
};

/* Patrón espejo (mezclador_fijar_espejo): invierte la columna de guiñada. */
static float signo_guinada = 1.0f;

void mezclador_fijar_espejo(bool espejo)
{
    signo_guinada = espejo ? -1.0f : 1.0f;
}

uint16_t mezclador_rampa(uint16_t actual, uint16_t pedido, uint16_t paso_max_us)
{
    if (paso_max_us == 0u) return pedido;
    if (pedido > actual) return (uint16_t)((pedido - actual > paso_max_us) ? actual + paso_max_us : pedido);
    return (uint16_t)((actual - pedido > paso_max_us) ? actual - paso_max_us : pedido);
}

/* Puntos de la tabla de empuje (us) y el punto "parado" que se añade delante:
 * a 1000 us el motor no gira -> 0 g. */
static const uint16_t US_TABLA[EMPUJE_PUNTOS] = EMPUJE_US_TABLA;

static float acotar(float x, float min, float max)
{
    if (!(x >= min)) return min;   /* también atrapa NaN: se va al mínimo (lo seguro) */
    if (x > max) return max;
    return x;
}

/* Compensación de arranque (ver mezclador_fijar_arranque). compensar_arranque == false: identidad. */
static bool compensar_arranque = false;
static float arranque_ref = 0.0f;               /* el arranque más temprano de los 4 */
static float arranque_motor[NUM_MOTORES];

bool mezclador_fijar_arranque(const uint16_t arranque_us[NUM_MOTORES])
{
    compensar_arranque = false;
    if (arranque_us == NULL) return false;
    float menor = (float)US_LINEAL_MAX;
    for (int m = 0; m < NUM_MOTORES; m++) {
        if (arranque_us[m] <= ESC_US_PARADO || arranque_us[m] >= US_LINEAL_MAX) return false;
        if (arranque_us[m] < menor) menor = (float)arranque_us[m];
    }
    for (int m = 0; m < NUM_MOTORES; m++) arranque_motor[m] = (float)arranque_us[m];
    arranque_ref = menor;
    compensar_arranque = true;
    return true;
}

/* Pulso lineal -> pulso de ESE motor. Por tramos y creciente: debajo del arranque más temprano
 * nadie gira y los demás suben en proporción; desde ahí, cada uno parte de SU arranque. */
static float remapear_arranque(int motor, float us)
{
    if (!compensar_arranque || us <= (float)ESC_US_PARADO) return us;
    const float parado = (float)ESC_US_PARADO, tope = (float)US_LINEAL_MAX;
    const float a = arranque_motor[motor];
    if (us <= arranque_ref) return parado + (us - parado) * (a - parado) / (arranque_ref - parado);
    if (us >= tope) return us;
    return a + (us - arranque_ref) * (tope - a) / (tope - arranque_ref);
}

static uint16_t redondear_us(float us)
{
    us = acotar(us, (float)ESC_US_PARADO, (float)ESC_US_MAXIMO);
    return (uint16_t)(us + 0.5f);
}

/* ---------------------------------------------------------------------------
 *  Tabla de empuje (plan 5.6b)
 * ------------------------------------------------------------------------- */

bool tabla_empuje_es_valida(const tabla_empuje_t *tabla)
{
    if (tabla == NULL || !tabla->valida) return false;
    for (int m = 0; m < NUM_MOTORES; m++) {
        const float *g = tabla->gramos[m];
        for (int j = 0; j < EMPUJE_PUNTOS; j++) {
            if (!isfinite(g[j]) || g[j] < 0.0f) return false;
            /* Estrictamente creciente: si dos puntos tuvieran el mismo empuje, el
             * inverso (gramos -> us) no sería único. */
            if (j > 0 && !(g[j] > g[j - 1])) return false;
        }
        if (!(g[EMPUJE_PUNTOS - 1] > 0.0f)) return false;
    }
    return true;
}

float tabla_empuje_comun_g(const tabla_empuje_t *tabla)
{
    if (!tabla_empuje_es_valida(tabla)) return 0.0f;
    /* El MENOR de los máximos: es lo más que pueden dar los 4 a la vez. Si se
     * usara el mayor, al pedir 100 % el motor débil no llegaría y el dron se
     * inclinaría hacia su lado justo cuando más potencia se pide. */
    float comun = tabla->gramos[0][EMPUJE_PUNTOS - 1];
    for (int m = 1; m < NUM_MOTORES; m++) {
        float max_m = tabla->gramos[m][EMPUJE_PUNTOS - 1];
        if (max_m < comun) comun = max_m;
    }
    return comun;
}

/* Gramos -> us en la tabla de UN motor, por interpolación lineal entre puntos
 * vecinos. Por encima del último punto se extrapola con la última pendiente. */
static float gramos_a_us(const float g_tabla[EMPUJE_PUNTOS], float gramos)
{
    if (gramos <= 0.0f) return (float)ESC_US_PARADO;

    float us_bajo = (float)ESC_US_PARADO;   /* punto añadido: 1000 us <-> 0 g */
    float g_bajo = 0.0f;
    for (int j = 0; j < EMPUJE_PUNTOS; j++) {
        float us_alto = (float)US_TABLA[j];
        float g_alto = g_tabla[j];
        if (gramos <= g_alto && g_alto > g_bajo) {
            float t = (gramos - g_bajo) / (g_alto - g_bajo);
            return us_bajo + t * (us_alto - us_bajo);
        }
        us_bajo = us_alto;
        g_bajo = g_alto;
    }
    /* Más gramos que el último punto medido. Con empuje <= 1 no pasa (el empuje
     * común es <= el máximo de cada motor), pero se cubre por seguridad. */
    float pendiente = (float)(US_TABLA[EMPUJE_PUNTOS - 1] - US_TABLA[EMPUJE_PUNTOS - 2]) /
                      (g_tabla[EMPUJE_PUNTOS - 1] - g_tabla[EMPUJE_PUNTOS - 2]);
    return (float)US_TABLA[EMPUJE_PUNTOS - 1] + (gramos - g_tabla[EMPUJE_PUNTOS - 1]) * pendiente;
}

/* ---------------------------------------------------------------------------
 *  Curvas de empuje por motor (0.1.6)
 * ------------------------------------------------------------------------- */

static bool usar_curvas = false;
static curva_empuje_t curvas_motor[NUM_MOTORES];
static float curvas_comun = 0.0f;

float curva_gramos(const curva_empuje_t *c, float us)
{
    if (c == NULL || !(us > c->u0)) return 0.0f;
    float d = ((us > c->us_max) ? c->us_max : us) - c->u0;   /* plano encima de us_max: sin extrapolar */
    switch (c->tipo) {
    case CURVA_LINEAL:      return c->a * d;
    case CURVA_EXPONENCIAL: return c->a * (expf(c->b * d) - 1.0f);
    default:                return 0.0f;
    }
}

float curva_us(const curva_empuje_t *c, float gramos)
{
    if (c == NULL || !(gramos > 0.0f)) return (float)ESC_US_PARADO;
    float d;
    switch (c->tipo) {
    case CURVA_LINEAL:      d = gramos / c->a; break;
    case CURVA_EXPONENCIAL: d = logf(1.0f + gramos / c->a) / c->b; break;
    default:                return (float)ESC_US_PARADO;
    }
    return acotar(c->u0 + d, c->u0, c->us_max);
}

bool curva_es_valida(const curva_empuje_t *c)
{
    if (c == NULL) return false;
    if (c->tipo != CURVA_LINEAL && c->tipo != CURVA_EXPONENCIAL) return false;
    if (!isfinite(c->u0) || !isfinite(c->a) || !isfinite(c->b) || !isfinite(c->us_max)) return false;
    if (!(c->a > 0.0f)) return false;
    if (c->tipo == CURVA_EXPONENCIAL && !(c->b > 0.0f && c->b < 0.1f)) return false;
    if (!(c->u0 >= (float)ESC_US_PARADO && c->us_max > c->u0 && c->us_max <= (float)ESC_US_MAXIMO)) return false;
    const float g_max = curva_gramos(c, c->us_max);
    return isfinite(g_max) && g_max >= CURVA_GRAMOS_MIN && g_max <= CURVA_GRAMOS_MAX;
}

bool mezclador_fijar_curvas(const curva_empuje_t curvas[NUM_MOTORES])
{
    usar_curvas = false;
    curvas_comun = 0.0f;
    if (curvas == NULL) return false;
    float comun = CURVA_GRAMOS_MAX;
    for (int m = 0; m < NUM_MOTORES; m++) {
        if (!curva_es_valida(&curvas[m])) return false;
        const float g = curva_gramos(&curvas[m], curvas[m].us_max);
        if (g < comun) comun = g;   /* el MENOR de los máximos: lo que los 4 pueden dar a la vez */
    }
    for (int m = 0; m < NUM_MOTORES; m++) curvas_motor[m] = curvas[m];
    curvas_comun = comun;
    usar_curvas = true;
    return true;
}

float mezclador_curvas_comun_g(void)
{
    return usar_curvas ? curvas_comun : 0.0f;
}

uint16_t empuje_a_us(const tabla_empuje_t *tabla, int motor, float empuje)
{
    empuje = acotar(empuje, 0.0f, 1.0f);
    if (usar_curvas && motor >= 0 && motor < NUM_MOTORES) {
        /* Mismos gramos para los 4: cada motor recibe el pulso que da esos gramos según SU curva. */
        return redondear_us(curva_us(&curvas_motor[motor], empuje * curvas_comun));
    }
    if (motor >= 0 && motor < NUM_MOTORES && tabla_empuje_es_valida(tabla)) {
        /* Se pide EMPUJE (gramos), no "señal": cada motor+ESC recibe el pulso que
         * da esos gramos según su propia curva. El motor más fuerte recibe menos us. */
        float gramos = empuje * tabla_empuje_comun_g(tabla);
        return redondear_us(gramos_a_us(tabla->gramos[motor], gramos));
    }
    /* Sin tabla medida: mapeo lineal hasta US_LINEAL_MAX (no hasta 2000) para
     * dejar margen mientras no se conoce la curva real; con el arranque de cada
     * motor compensado si se fijó (mezclador_fijar_arranque). */
    float us = (float)ESC_US_PARADO + empuje * (float)(US_LINEAL_MAX - ESC_US_PARADO);
    if (motor >= 0 && motor < NUM_MOTORES) us = remapear_arranque(motor, us);
    return redondear_us(us);
}

/* ---------------------------------------------------------------------------
 *  Mezcla y saturación (plan 5.6)
 * ------------------------------------------------------------------------- */

void mezclador_mezclar(const entrada_mezcla_t *entrada, const tabla_empuje_t *tabla, float ralenti,
                       salida_mezcla_t *salida)
{
    mezclador_mezclar_aire(entrada, tabla, ralenti, false, salida);
}

void mezclador_mezclar_aire(const entrada_mezcla_t *entrada, const tabla_empuje_t *tabla, float ralenti,
                            bool en_vuelo, salida_mezcla_t *salida)
{
    ralenti = acotar(ralenti, 0.0f, 1.0f);
    float potencia = acotar(entrada->potencia, -1.0f, 1.0f);
    salida->saturado = false;

    /* "Airmode" limitado (L6-04): si el dron YA despegó (en_vuelo) y el piloto lleva el
     * acelerador a 0 para bajar, quitar las correcciones lo dejaría caer sin control de
     * actitud. En vuelo se sigue mezclando con base = ralentí (abajo, potencia 0 ->
     * base = ralentí y la corrección sube los motores que hagan falta). Sin ralentí
     * (desarmado/banco) no hay airmode: 0 es 0. */
    if (potencia <= 0.0f && en_vuelo && ralenti > 0.0f) potencia = 0.0f;
    else if (potencia <= 0.0f) {
        /* Acelerador en 0: todos al ralentí, SIN correcciones. Con el dron en el
         * suelo las correcciones no sirven (no puede girar) y harían que los motores
         * aceleren de forma desigual sin que nadie lo pida. Con ralentí 0 (desarmado
         * o modo banco) salen todos a ESC_US_PARADO exacto. */
        for (int m = 0; m < NUM_MOTORES; m++) {
            salida->empuje[m] = ralenti;
            salida->us[m] = (ralenti > 0.0f) ? empuje_a_us(tabla, m, ralenti) : ESC_US_PARADO;
        }
        return;
    }

    /* Una corrección NaN (PID con datos corruptos) se toma como 0 y no como -1:
     * "no corregir" es menos peligroso que una corrección a fondo. */
    float u[3] = {
        isfinite(entrada->u_alabeo) ? acotar(entrada->u_alabeo, -1.0f, 1.0f) : 0.0f,
        isfinite(entrada->u_cabeceo) ? acotar(entrada->u_cabeceo, -1.0f, 1.0f) : 0.0f,
        isfinite(entrada->u_guinada) ? acotar(entrada->u_guinada, -1.0f, 1.0f) : 0.0f,
    };

    /* Corrección de cada motor (lo que se suma a la potencia común). */
    float corr[NUM_MOTORES];
    float corr_max = -2.0f, corr_min = 2.0f;
    for (int m = 0; m < NUM_MOTORES; m++) {
        corr[m] = COEF_MEZCLA[m][0] * u[0] + COEF_MEZCLA[m][1] * u[1] + signo_guinada * COEF_MEZCLA[m][2] * u[2];
        if (corr[m] > corr_max) corr_max = corr[m];
        if (corr[m] < corr_min) corr_min = corr[m];
    }

    /* 1) ¿Cabe la corrección sola en [ralentí, 1]? Si no, se escala TODA por igual:
     *    se pierde magnitud pero no la dirección (el dron sigue corrigiendo hacia el
     *    lado correcto, solo más despacio). */
    float disponible = 1.0f - ralenti;
    float rango = corr_max - corr_min;
    if (rango > disponible) {
        float escala = (rango > 0.0f) ? disponible / rango : 0.0f;
        for (int m = 0; m < NUM_MOTORES; m++) corr[m] *= escala;
        corr_max *= escala;
        corr_min *= escala;
        salida->saturado = true;
    }

    /* 2) Se mueve la potencia de los 4 (no se recorta un motor solo): así la
     *    DIFERENCIA entre motores, que es lo que corrige la actitud, se conserva.
     *    El ralentí es el piso normal del acelerador, no cuenta como saturación. */
    float base = (potencia < ralenti) ? ralenti : potencia;
    if (base + corr_max > 1.0f) {
        base = 1.0f - corr_max;          /* algún motor pedía > 100 %: bajan los 4 */
        salida->saturado = true;
    }
    if (base + corr_min < ralenti) {
        base = ralenti - corr_min;       /* algún motor quedaba bajo el ralentí: suben los 4 */
        salida->saturado = true;
    }

    for (int m = 0; m < NUM_MOTORES; m++) {
        /* El acotado final solo quita errores de redondeo del float. */
        float e = acotar(base + corr[m], ralenti, 1.0f);
        salida->empuje[m] = e;
        salida->us[m] = empuje_a_us(tabla, m, e);
    }
}

/* ---------------------------------------------------------------------------
 *  Acelerador integrado
 * ------------------------------------------------------------------------- */

float acelerador_actualizar(float acelerador, float palanca_potencia, float dt)
{
    acelerador = acotar(acelerador, 0.0f, 1.0f);
    /* La palanca del panel vuelve sola a 0: es una "velocidad de acelerador".
     * Mientras se empuja, el acelerador sube o baja; al soltar, se queda donde está. */
    if (!isfinite(palanca_potencia) || !(dt > 0.0f)) return acelerador;
    palanca_potencia = acotar(palanca_potencia, -1.0f, 1.0f);
    /* Zona muerta: un dedo apoyado sin querer (o el ruido del joystick) no debe
     * mover el acelerador poco a poco. */
    if (fabsf(palanca_potencia) < ACELERADOR_ZONA_MUERTA) return acelerador;
    return acotar(acelerador + palanca_potencia * ACELERADOR_TASA_POR_S * dt, 0.0f, 1.0f);
}
