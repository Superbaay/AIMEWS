/*
 * actitud.c — estimación de actitud con SOLO IMU (plan 5.4).
 *
 * Tres estimadores corren a la vez con la misma muestra:
 *   1. Kalman de 2 estados (ángulo, sesgo del giro) por eje, alabeo y cabeceo.
 *      Es el que usa el PID.
 *   2. Filtro complementario (tau = 0.5 s, el de tarea_imu.c del ejemplo) pero
 *      ya en el marco FRD. Sirve para comparar en la telemetría de banco y como
 *      respaldo si el Kalman se ajusta mal.
 *   3. Guiñada: solo integración del giro r (no hay magnetómetro que la corrija).
 *
 * Convenciones (marco FRD, signos, unidades): contratos.h §1 y §2.
 *
 * Simplificación consciente: se integra p en el alabeo y q en el cabeceo sin la
 * cinemática completa de Euler (dphi/dt = p + (q sin phi + r cos phi) tan theta).
 * Con ángulos pequeños (|ángulo| < ~20°, vuelo estabilizado) el error es chico y
 * el acelerómetro lo corrige; para acrobacias haría falta un estimador 3D.
 */
#include <math.h>
#include <string.h>
#include "actitud.h"

#define PI_F            3.14159265358979f
#define RAD_A_GRADOS    (180.0f / PI_F)

/* Constante de tiempo del complementario: por debajo de ~0.5 s manda el giro
 * (rápido y sin ruido de vibración), por encima el acelerómetro (lento, no deriva). */
#define TAU_COMPLEMENTARIO_S    0.5f

/* Paso bajo de 1er orden del giro que usa el PID de velocidad. Quita el ruido de
 * vibración de los motores sin meter mucho retraso: a 100 Hz el retraso es
 * ~1.6 ms, pequeño frente al lazo de 1 kHz. Se revisa en la Fase 2 con los datos
 * de los motores girando (prueba 7.1-a2). */

/* Incertidumbre INICIAL del Kalman. Solo afecta los primeros segundos: con P
 * grande el filtro "aprende" rápido el ángulo y el sesgo y luego P baja sola a su
 * valor estable (que fijan Q y R).
 *   ángulo: el primer valor viene de UNA muestra del acelerómetro (ruidosa).
 *   sesgo:  la calibración del arranque ya quitó casi todo; queda ~1 °/s. */

/* Lleva un ángulo a -180..180. Con fmodf y no con un while: si alguna vez llega
 * un valor enorme (dato corrupto) no se queda girando miles de vueltas. */
static float envolver_180(float grados)
{
    if (!isfinite(grados)) return 0.0f;
    if (grados > 180.0f || grados < -180.0f) {
        grados = fmodf(grados + 180.0f, 360.0f);
        if (grados < 0.0f) grados += 360.0f;
        grados -= 180.0f;
    }
    return grados;
}

/* ---------------------------------------------------------------------------
 *  Montaje y ángulos del acelerómetro
 * ------------------------------------------------------------------------- */

void imu_a_cuerpo(const orientacion_imu_t *o, const float acel_sensor[3], const float giro_sensor[3],
                  muestra_imu_t *salida)
{
    float a[3], g[3];
    for (int i = 0; i < 3; i++) {
        /* cuerpo[i] = signo[i] * sensor[eje[i]]. Un eje fuera de 0..2 sería un
         * error de configuración: se lee el eje 0 en vez de salirse del arreglo. */
        uint8_t eje = (o->eje[i] < 3u) ? o->eje[i] : 0u;
        float signo = (o->signo[i] < 0) ? -1.0f : 1.0f;
        a[i] = signo * acel_sensor[eje];
        g[i] = signo * giro_sensor[eje];   /* el giro se rota IGUAL que la aceleración */
    }
    salida->acel_g = (vec3_t){ a[0], a[1], a[2] };
    salida->giro_dps = (vec3_t){ g[0], g[1], g[2] };
}

void angulos_acelerometro(const vec3_t *f, float *alabeo, float *cabeceo)
{
    /* Quieto, el acelerómetro mide la reacción a la gravedad: en FRD apunta hacia
     * ARRIBA del mundo, o sea f = (0, 0, -1) nivelado. Con el ala derecha abajo
     * un ángulo a: f_y = -sin a, f_z = -cos a  ->  atan2(-f_y, -f_z) = +a. */
    *alabeo = atan2f(-f->y, -f->z) * RAD_A_GRADOS;
    /* Nariz arriba un ángulo b: f_x = +sin b. Se usa sqrt(f_y^2 + f_z^2) (siempre
     * >= 0) para que el cabeceo quede en -90..90 y no dependa del alabeo. */
    *cabeceo = atan2f(f->x, sqrtf(f->y * f->y + f->z * f->z)) * RAD_A_GRADOS;
}

/* ---------------------------------------------------------------------------
 *  Kalman de un eje (plan 5.4)
 *
 *  Estado x = [θ, b]  (ángulo en grados, sesgo del giro en °/s).
 *  Modelo:  θ_k = θ_{k-1} + (ω − b)·dt,  b_k = b_{k-1}   ->  F = [[1, −dt], [0, 1]]
 *  Medida:  θ_acel = θ + ruido                            ->  H = [1, 0]
 *  Como H solo "ve" el ángulo, todas las cuentas matriciales se reducen a
 *  unas pocas multiplicaciones (se escriben a mano, sin librería de matrices).
 * ------------------------------------------------------------------------- */

void kalman_iniciar(kalman_eje_t *k, float angulo_inicial)
{
    k->angulo = envolver_180(angulo_inicial);
    k->sesgo = 0.0f;
    k->P[0][0] = KALMAN_P0_ANGULO;
    k->P[0][1] = 0.0f;
    k->P[1][0] = 0.0f;
    k->P[1][1] = KALMAN_P0_SESGO;
}

float kalman_paso(kalman_eje_t *k, const kalman_ajuste_t *aj, float giro_dps, float angulo_acel,
                  bool corregir, float dt)
{
    /* ---- 1) Predicción: θ ← θ + (ω − b)·dt ---- */
    k->angulo = envolver_180(k->angulo + (giro_dps - k->sesgo) * dt);

    /* P ← F·P·Fᵀ + Q, desarrollado con F = [[1, −dt], [0, 1]].
     * Q está "por paso" (contratos.h), por eso se suma tal cual, sin multiplicar por dt. */
    float p00 = k->P[0][0], p01 = k->P[0][1], p10 = k->P[1][0], p11 = k->P[1][1];
    k->P[0][0] = p00 - dt * (p01 + p10) + dt * dt * p11 + aj->q_angulo;
    k->P[0][1] = p01 - dt * p11;
    k->P[1][0] = p10 - dt * p11;
    k->P[1][1] = p11 + aj->q_sesgo;

    if (!corregir) return k->angulo;   /* el dron acelera: el acelerómetro no mide solo gravedad */

    /* ---- 2) Corrección con el acelerómetro ---- */
    /* Innovación y = θ_acel − θ, ENVUELTA: si θ = 179° y θ_acel = −179°, la diferencia
     * real es +2°, no −358° (sin envolver, el filtro daría media vuelta de golpe). */
    float y = envolver_180(angulo_acel - k->angulo);
    /* S = H·P·Hᵀ + R = P00 + R: varianza total de la innovación. */
    float s = k->P[0][0] + aj->r_medida;
    if (!(s > 0.0f)) return k->angulo;  /* ajuste inválido (R <= 0 y P = 0): no dividir entre 0 */
    /* K = P·Hᵀ / S = [P00, P10] / S. K0 cerca de 1 = "créele al acelerómetro";
     * cerca de 0 = "créele al giro". R grande baja K. */
    float k0 = k->P[0][0] / s;
    float k1 = k->P[1][0] / s;
    k->angulo = envolver_180(k->angulo + k0 * y);
    k->sesgo += k1 * y;

    /* P ← (I − K·H)·P, con los valores de ANTES de corregir. */
    p00 = k->P[0][0];
    p01 = k->P[0][1];
    k->P[0][0] -= k0 * p00;
    k->P[0][1] -= k0 * p01;
    k->P[1][0] -= k1 * p00;
    k->P[1][1] -= k1 * p01;
    return k->angulo;
}

/* ---------------------------------------------------------------------------
 *  Estimador completo
 * ------------------------------------------------------------------------- */

void estimador_iniciar(estimador_t *e, const kalman_ajuste_t *ajuste)
{
    memset(e, 0, sizeof(*e));
    if (ajuste) {
        e->ajuste = *ajuste;
    } else {
        e->ajuste = (kalman_ajuste_t)KALMAN_AJUSTE_DEFECTO;
    }
    kalman_iniciar(&e->alabeo, 0.0f);
    kalman_iniciar(&e->cabeceo, 0.0f);
    e->iniciado = false;   /* la primera muestra fija los ángulos (estimador_paso) */
}

void estimador_fijar_ajuste(estimador_t *e, const kalman_ajuste_t *ajuste)
{
    /* Solo cambian las perillas; ángulo, sesgo y P se conservan para que el
     * cambio desde el panel no dé un salto en los ángulos. */
    if (ajuste) e->ajuste = *ajuste;
}

static bool acelerometro_confiable(const vec3_t *f)
{
    /* Solo con |f| cerca de 1 g el acelerómetro mide (casi) pura gravedad. */
    float g = sqrtf(f->x * f->x + f->y * f->y + f->z * f->z);
    return g >= ACEL_G_MIN && g <= ACEL_G_MAX;
}

void estimador_paso(estimador_t *e, const muestra_imu_t *m, float dt)
{
    float alabeo_acel, cabeceo_acel;
    angulos_acelerometro(&m->acel_g, &alabeo_acel, &cabeceo_acel);
    bool confiable = acelerometro_confiable(&m->acel_g);

    if (!e->iniciado) {
        /* Primera muestra: arrancar desde el acelerómetro y no desde 0. Si el dron
         * arranca inclinado 5°, empezar en 0 haría creer al PID que hay un error
         * de 5° hasta que el filtro converja. */
        kalman_iniciar(&e->alabeo, alabeo_acel);
        kalman_iniciar(&e->cabeceo, cabeceo_acel);
        e->comp_alabeo = alabeo_acel;
        e->comp_cabeceo = cabeceo_acel;
        e->guinada = 0.0f;
        e->giro_filtrado = m->giro_dps;
        e->ultima_corregida = confiable;
        e->iniciado = true;
        return;
    }
    if (!(dt > 0.0f)) return;   /* dt inválido: no integrar basura */

    const vec3_t *w = &m->giro_dps;

    /* 1) Kalman (lo que usa el PID). */
    kalman_paso(&e->alabeo, &e->ajuste, w->x, alabeo_acel, confiable, dt);
    kalman_paso(&e->cabeceo, &e->ajuste, w->y, cabeceo_acel, confiable, dt);

    /* 2) Complementario, igual que tarea_imu.c pero en FRD. La mezcla se escribe
     * como θ + (1 − alfa)·envolver(θ_acel − θ), que es lo mismo que
     * alfa·θ + (1 − alfa)·θ_acel pero no se rompe cerca de ±180°. */
    e->comp_alabeo = envolver_180(e->comp_alabeo + w->x * dt);
    e->comp_cabeceo = envolver_180(e->comp_cabeceo + w->y * dt);
    if (confiable) {
        float alfa = TAU_COMPLEMENTARIO_S / (TAU_COMPLEMENTARIO_S + dt);
        e->comp_alabeo = envolver_180(e->comp_alabeo + (1.0f - alfa) * envolver_180(alabeo_acel - e->comp_alabeo));
        e->comp_cabeceo = envolver_180(e->comp_cabeceo + (1.0f - alfa) * envolver_180(cabeceo_acel - e->comp_cabeceo));
    }

    /* 3) Guiñada: solo se integra r (deriva poco a poco; por eso se controla en
     * modo velocidad: la palanca manda °/s, no un rumbo). */
    e->guinada = envolver_180(e->guinada + w->z * dt);

    /* 4) Paso bajo de 1er orden del giro para el PID:  y += a·(x − y),
     * a = dt / (dt + 1/(2π·fc)). */
    float a = dt / (dt + 1.0f / (2.0f * PI_F * GIRO_CORTE_HZ));
    e->giro_filtrado.x += a * (w->x - e->giro_filtrado.x);
    e->giro_filtrado.y += a * (w->y - e->giro_filtrado.y);
    e->giro_filtrado.z += a * (w->z - e->giro_filtrado.z);

    e->ultima_corregida = confiable;
}

/* Las velocidades son el giro filtrado SIN restar el sesgo del Kalman: el sesgo
 * residual (tras la calibración del arranque) es de décimas de °/s y el lazo de
 * ángulo lo absorbe; así un Kalman mal ajustado en la Fase 2 no contamina también
 * el lazo de velocidad. */
static void copiar_velocidades(const estimador_t *e, actitud_t *s)
{
    s->vel_alabeo = e->giro_filtrado.x;
    s->vel_cabeceo = e->giro_filtrado.y;
    s->vel_guinada = e->giro_filtrado.z;
}

void estimador_kalman(const estimador_t *e, actitud_t *salida)
{
    salida->alabeo = e->alabeo.angulo;
    salida->cabeceo = e->cabeceo.angulo;
    salida->guinada = e->guinada;
    copiar_velocidades(e, salida);
}

void estimador_complementario(const estimador_t *e, actitud_t *salida)
{
    salida->alabeo = e->comp_alabeo;
    salida->cabeceo = e->comp_cabeceo;
    salida->guinada = e->guinada;
    copiar_velocidades(e, salida);
}
