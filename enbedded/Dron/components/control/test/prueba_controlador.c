/*
 * prueba_controlador.c — cascada de PID y prueba de SISTEMA de signos (plan 7.1-c):
 * IMU -> estimador -> controlador -> mezclador, como en tarea_vuelo pero en la PC.
 *
 * La pregunta que responde: si el dron se inclina hacia un lado, ¿suben los
 * motores que lo ENDEREZAN? Si saliera al revés, el dron se voltearía al despegar.
 */
#include <string.h>
#include "actitud.h"
#include "controlador.h"
#include "mezclador.h"
#include "prueba.h"

#define PI_F  3.14159265358979f
#define G2R   (PI_F / 180.0f)
#define DT    LAZO_DT_S

static const ganancias_pid_t GANANCIAS_DEFECTO[NUM_EJES_PID] = PID_DEFECTO;

/* Un paso de controlador + mezclador con una actitud dada (palancas en 0). */
static void paso_sistema(controlador_t *c, const actitud_t *a, const palancas_t *p, float acelerador,
                         salida_mezcla_t *s)
{
    entrada_mezcla_t e;
    controlador_paso(c, a, p, acelerador, DT, &e);
    mezclador_mezclar(&e, NULL, RALENTI_ARMADO, s);
}

static float lado_derecho(const salida_mezcla_t *s) { return s->empuje[MOTOR_M1] + s->empuje[MOTOR_M2]; }
static float lado_izquierdo(const salida_mezcla_t *s) { return s->empuje[MOTOR_M3] + s->empuje[MOTOR_M4]; }
static float atras(const salida_mezcla_t *s) { return s->empuje[MOTOR_M1] + s->empuje[MOTOR_M3]; }
static float frente(const salida_mezcla_t *s) { return s->empuje[MOTOR_M2] + s->empuje[MOTOR_M4]; }

static void prueba_inclinado_derecha(void)
{
    /* Ala derecha ABAJO 10° (alabeo +10), palancas en 0, acelerador 0.5:
     * deben subir M1 y M2 (lado derecho) para levantar el ala caída. */
    controlador_t c;
    controlador_iniciar(&c, GANANCIAS_DEFECTO);
    actitud_t a = { .alabeo = 10.0f };
    palancas_t p = { 0 };
    salida_mezcla_t s;
    paso_sistema(&c, &a, &p, 0.5f, &s);
    REVISAR(c.consigna_vel[0] < 0.0f);   /* pide girar a la izquierda */
    REVISAR(s.empuje[MOTOR_M1] > 0.5f && s.empuje[MOTOR_M2] > 0.5f);
    REVISAR(s.empuje[MOTOR_M3] < 0.5f && s.empuje[MOTOR_M4] < 0.5f);
    REVISAR(s.us[MOTOR_M1] > s.us[MOTOR_M3] && s.us[MOTOR_M2] > s.us[MOTOR_M4]);
    /* Valor exacto con las ganancias por defecto: nivel kp 3 -> -30 °/s; vel kp
     * 0.002 -> u = -0.06 -> M1 = M2 = 0.56, M3 = M4 = 0.44. */
    REVISAR_CERCA(s.empuje[MOTOR_M1], 0.56f, 1e-4f);
    REVISAR_CERCA(s.empuje[MOTOR_M3], 0.44f, 1e-4f);
}

static void prueba_nariz_arriba(void)
{
    /* Nariz ARRIBA 10° (cabeceo +10): deben subir M1 y M3 (atrás) para bajarla. */
    controlador_t c;
    controlador_iniciar(&c, GANANCIAS_DEFECTO);
    actitud_t a = { .cabeceo = 10.0f };
    palancas_t p = { 0 };
    salida_mezcla_t s;
    paso_sistema(&c, &a, &p, 0.5f, &s);
    REVISAR(s.empuje[MOTOR_M1] > 0.5f && s.empuje[MOTOR_M3] > 0.5f);
    REVISAR(s.empuje[MOTOR_M2] < 0.5f && s.empuje[MOTOR_M4] < 0.5f);
}

static void prueba_sistema_desde_sensor(void)
{
    /* Igual que la prueba 7.1-c en la placa, pero desde los números CRUDOS del
     * GY-521: lado izquierdo arriba 10° (ay_s = +sin 10°). Pasa por imu_a_cuerpo,
     * el estimador, el controlador y el mezclador. */
    const orientacion_imu_t o = ORIENTACION_IMU_GY521_ARRIBA;
    estimador_t est;
    estimador_iniciar(&est, NULL);
    controlador_t c;
    controlador_iniciar(&c, GANANCIAS_DEFECTO);
    palancas_t p = { 0 };
    salida_mezcla_t s = { 0 };
    actitud_t a;
    const float giro0[3] = { 0.0f, 0.0f, 0.0f };
    for (int i = 0; i < 100; i++) {
        muestra_imu_t m;
        imu_a_cuerpo(&o, (const float[3]){ 0.0f, sinf(10.0f * G2R), cosf(10.0f * G2R) }, giro0, &m);
        estimador_paso(&est, &m, DT);
        estimador_kalman(&est, &a);
        paso_sistema(&c, &a, &p, 0.5f, &s);
    }
    REVISAR_CERCA(a.alabeo, 10.0f, 0.01f);
    REVISAR(lado_derecho(&s) > lado_izquierdo(&s));
    REVISAR(s.us[MOTOR_M1] > s.us[MOTOR_M3]);

    /* Nariz arriba 10° (ax_s = +sin 10°): suben los de atrás. */
    estimador_iniciar(&est, NULL);
    controlador_reset(&c);
    for (int i = 0; i < 100; i++) {
        muestra_imu_t m;
        imu_a_cuerpo(&o, (const float[3]){ sinf(10.0f * G2R), 0.0f, cosf(10.0f * G2R) }, giro0, &m);
        estimador_paso(&est, &m, DT);
        estimador_kalman(&est, &a);
        paso_sistema(&c, &a, &p, 0.5f, &s);
    }
    REVISAR_CERCA(a.cabeceo, 10.0f, 0.01f);
    REVISAR(atras(&s) > frente(&s));
}

static void prueba_palancas(void)
{
    controlador_t c;
    controlador_iniciar(&c, GANANCIAS_DEFECTO);
    actitud_t nivelado = { 0 };
    salida_mezcla_t s;

    /* Palanca de alabeo a la derecha: consigna +30° -> suben los de la izquierda. */
    palancas_t p = { .alabeo = 1.0f };
    paso_sistema(&c, &nivelado, &p, 0.5f, &s);
    REVISAR_CERCA(c.consigna_vel[0], 3.0f * CONSIGNA_ANGULO_MAX, 1e-3f);
    REVISAR(lado_izquierdo(&s) > lado_derecho(&s));

    /* Palanca de cabeceo +1 (nariz arriba): suben los del frente. */
    controlador_reset(&c);
    p = (palancas_t){ .cabeceo = 1.0f };
    paso_sistema(&c, &nivelado, &p, 0.5f, &s);
    REVISAR(frente(&s) > atras(&s));

    /* Guiñada a la derecha: +120 °/s -> suben los CCW (M2, M3). */
    controlador_reset(&c);
    p = (palancas_t){ .guinada = 1.0f };
    paso_sistema(&c, &nivelado, &p, 0.5f, &s);
    REVISAR_CERCA(c.consigna_vel[2], CONSIGNA_GUINADA_MAX, 1e-3f);
    REVISAR(s.empuje[MOTOR_M2] > s.empuje[MOTOR_M1] && s.empuje[MOTOR_M3] > s.empuje[MOTOR_M4]);

    /* Palanca fuera de rango o NaN: se limita a ±1 / se toma como 0. */
    controlador_reset(&c);
    p = (palancas_t){ .alabeo = 7.0f, .guinada = NAN };
    paso_sistema(&c, &nivelado, &p, 0.5f, &s);
    REVISAR_CERCA(c.consigna_vel[0], 3.0f * CONSIGNA_ANGULO_MAX, 1e-3f);
    REVISAR_CERCA(c.consigna_vel[2], 0.0f, 0.0f);
}

static void prueba_lazo_externo_divisor(void)
{
    /* El lazo de ángulo corre en los pasos 0, 2, 4...: en el paso 1 un cambio de
     * ángulo todavía no cambia la velocidad deseada. */
    controlador_t c;
    controlador_iniciar(&c, GANANCIAS_DEFECTO);
    palancas_t p = { 0 };
    entrada_mezcla_t e;
    actitud_t a = { .alabeo = 10.0f };
    controlador_paso(&c, &a, &p, 0.5f, DT, &e);   /* paso 0: corre */
    REVISAR_CERCA(c.consigna_vel[0], -30.0f, 1e-3f);
    a.alabeo = 20.0f;
    controlador_paso(&c, &a, &p, 0.5f, DT, &e);   /* paso 1: no corre */
    REVISAR_CERCA(c.consigna_vel[0], -30.0f, 1e-3f);
    controlador_paso(&c, &a, &p, 0.5f, DT, &e);   /* paso 2: corre */
    REVISAR_CERCA(c.consigna_vel[0], -60.0f, 1e-3f);
    REVISAR(c.pasos == 3u);

    /* Salida del lazo de ángulo limitada a ±CONSIGNA_VEL_MAX. */
    ganancias_pid_t g[NUM_EJES_PID];
    memcpy(g, GANANCIAS_DEFECTO, sizeof(g));
    g[PID_NIVEL_ALABEO].kp = PID_NIVEL_KP_MAX;
    controlador_iniciar(&c, g);
    a.alabeo = 50.0f;
    controlador_paso(&c, &a, &p, 0.5f, DT, &e);
    REVISAR_CERCA(c.consigna_vel[0], -CONSIGNA_VEL_MAX, 1e-3f);
}

static void prueba_integral_con_acelerador(void)
{
    /* Con ki en el lazo de velocidad y un error sostenido, la integral solo crece
     * con el acelerador >= CONTROL_ACELERADOR_MIN_INTEGRAL (en el suelo, no). */
    ganancias_pid_t g[NUM_EJES_PID];
    memcpy(g, GANANCIAS_DEFECTO, sizeof(g));
    g[PID_VEL_ALABEO].ki = 0.01f;
    controlador_t c;
    controlador_iniciar(&c, g);
    palancas_t p = { 0 };
    actitud_t a = { .alabeo = 5.0f };
    entrada_mezcla_t e;
    for (int i = 0; i < 500; i++) controlador_paso(&c, &a, &p, CONTROL_ACELERADOR_MIN_INTEGRAL - 0.01f, DT, &e);
    REVISAR_CERCA(c.vel[0].integral, 0.0f, 0.0f);
    REVISAR_CERCA(e.potencia, CONTROL_ACELERADOR_MIN_INTEGRAL - 0.01f, 0.0f);
    for (int i = 0; i < 500; i++) controlador_paso(&c, &a, &p, 0.5f, DT, &e);
    REVISAR(c.vel[0].integral < 0.0f);   /* mismo signo que la corrección: u_alabeo < 0 */
    /* reset (al desarmar / failsafe) la borra. */
    controlador_reset(&c);
    REVISAR_CERCA(c.vel[0].integral, 0.0f, 0.0f);
    REVISAR(c.pasos == 0u);

    /* fijar_ganancias no la reinicia. */
    for (int i = 0; i < 500; i++) controlador_paso(&c, &a, &p, 0.5f, DT, &e);
    float antes = c.vel[0].integral;
    controlador_fijar_ganancias(&c, g);
    REVISAR_CERCA(c.vel[0].integral, antes, 0.0f);
}

int main(void)
{
    CORRER(prueba_inclinado_derecha);
    CORRER(prueba_nariz_arriba);
    CORRER(prueba_sistema_desde_sensor);
    CORRER(prueba_palancas);
    CORRER(prueba_lazo_externo_divisor);
    CORRER(prueba_integral_con_acelerador);
    return resultado_pruebas();
}
