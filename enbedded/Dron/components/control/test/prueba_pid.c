/*
 * prueba_pid.c — PID: proporcional, integral ya multiplicada por ki, anti-windup,
 * integral en cero, reset, derivada sobre la medición (sin pico al cambiar la
 * consigna) y validación de rangos (plan 5.5 y 7.1-a).
 */
#include "pid.h"
#include "prueba.h"

#define DT 0.001f

static pid_ctrl_t nuevo(float kp, float ki, float kd, float lim_i, float lim_s, float corte)
{
    pid_ctrl_t p;
    pid_iniciar(&p, (ganancias_pid_t){ kp, ki, kd }, lim_i, lim_s, corte);
    return p;
}

static void prueba_proporcional(void)
{
    pid_ctrl_t p = nuevo(0.01f, 0.0f, 0.0f, 0.15f, 0.5f, 0.0f);
    REVISAR_CERCA(pid_paso(&p, 30.0f, 0.0f, DT, false), 0.3f, 1e-6f);
    REVISAR_CERCA(pid_paso(&p, -10.0f, 0.0f, DT, false), -0.1f, 1e-6f);
    REVISAR_CERCA(pid_paso(&p, 100.0f, 0.0f, DT, false), 0.5f, 1e-6f);   /* limitado */
    REVISAR_CERCA(pid_paso(&p, -100.0f, 0.0f, DT, false), -0.5f, 1e-6f);
}

static void prueba_integral(void)
{
    /* ki = 0.5, error 1 durante 0.2 s -> integral = 0.5 * 1 * 0.2 = 0.1 (ya por ki). */
    pid_ctrl_t p = nuevo(0.0f, 0.5f, 0.0f, 0.15f, 0.5f, 0.0f);
    float u = 0.0f;
    for (int i = 0; i < 200; i++) u = pid_paso(&p, 1.0f, 0.0f, DT, false);
    REVISAR_CERCA(p.integral, 0.1f, 1e-4f);
    REVISAR_CERCA(u, 0.1f, 1e-4f);
    /* Límite de la integral. */
    for (int i = 0; i < 2000; i++) u = pid_paso(&p, 1.0f, 0.0f, DT, false);
    REVISAR_CERCA(p.integral, 0.15f, 1e-6f);
    /* Cambiar ki NO cambia la salida en ese instante (la integral está en unidades de u). */
    float antes = pid_paso(&p, 0.0f, 0.0f, DT, false);
    pid_fijar_ganancias(&p, (ganancias_pid_t){ 0.0f, 2.0f, 0.0f });
    float despues = pid_paso(&p, 0.0f, 0.0f, DT, false);
    REVISAR_CERCA(antes, despues, 1e-6f);
    REVISAR_CERCA(p.integral, 0.15f, 1e-6f);   /* fijar ganancias no reinicia */
}

static void prueba_anti_windup(void)
{
    /* kp grande: con error 100 la salida satura sola (kp*e = 1 > 0.5). La integral
     * NO debe crecer mientras tanto (si creciera, al bajar el error tardaría en
     * "descargarse" y el dron se pasaría del ángulo). */
    pid_ctrl_t p = nuevo(0.01f, 1.0f, 0.0f, 0.15f, 0.5f, 0.0f);
    for (int i = 0; i < 3000; i++) pid_paso(&p, 100.0f, 0.0f, DT, false);
    REVISAR_CERCA(p.integral, 0.0f, 1e-6f);
    /* Error al revés: la integral empieza a bajar desde el primer paso. */
    pid_paso(&p, -1.0f, 0.0f, DT, false);
    REVISAR(p.integral < 0.0f);

    /* Saturando hacia arriba con la integral, el error NEGATIVO sí la descarga. */
    pid_ctrl_t q = nuevo(0.0f, 5.0f, 0.0f, 1.0f, 0.5f, 0.0f);
    for (int i = 0; i < 3000; i++) pid_paso(&q, 1.0f, 0.0f, DT, false);
    REVISAR(q.integral <= 0.5f + 5.0f * DT);   /* se para cerca del límite de salida */
    REVISAR(q.integral > 0.49f);
    float previa = q.integral;
    pid_paso(&q, -1.0f, 0.0f, DT, false);
    REVISAR(q.integral < previa);
}

static void prueba_integral_en_cero(void)
{
    pid_ctrl_t p = nuevo(0.0f, 1.0f, 0.0f, 0.15f, 0.5f, 0.0f);
    for (int i = 0; i < 100; i++) pid_paso(&p, 1.0f, 0.0f, DT, false);
    REVISAR(p.integral > 0.05f);
    /* Acelerador en mínimo: la integral se pone y se queda en 0. */
    float u = 0.0f;
    for (int i = 0; i < 100; i++) u = pid_paso(&p, 1.0f, 0.0f, DT, true);
    REVISAR_CERCA(p.integral, 0.0f, 0.0f);
    REVISAR_CERCA(u, 0.0f, 0.0f);
}

static void prueba_reset(void)
{
    pid_ctrl_t p = nuevo(0.0f, 1.0f, 0.001f, 0.15f, 0.5f, 40.0f);
    for (int i = 0; i < 100; i++) pid_paso(&p, 1.0f, (float)i, DT, false);
    REVISAR(p.integral != 0.0f);
    REVISAR(p.derivada != 0.0f);
    pid_reset(&p);
    REVISAR_CERCA(p.integral, 0.0f, 0.0f);
    REVISAR_CERCA(p.derivada, 0.0f, 0.0f);
    REVISAR(p.primera);
    /* El primer paso tras el reset no deriva contra la medida vieja (sin pico). */
    float u = pid_paso(&p, 0.0f, 500.0f, DT, true);
    REVISAR_CERCA(u, 0.0f, 1e-6f);
}

static void prueba_derivada_sobre_medicion(void)
{
    /* Solo D. La consigna salta de 0 a 200 con la medida quieta: la derivada de la
     * MEDICIÓN es 0, así que no hay pico (con derivada del error habría 0.001*200/0.001 = 200). */
    pid_ctrl_t p = nuevo(0.0f, 0.0f, 0.001f, 0.15f, 0.5f, PID_DERIVADA_CORTE_HZ);
    REVISAR_CERCA(pid_paso(&p, 0.0f, 10.0f, DT, false), 0.0f, 1e-6f);
    REVISAR_CERCA(pid_paso(&p, 200.0f, 10.0f, DT, false), 0.0f, 1e-6f);
    REVISAR_CERCA(pid_paso(&p, 200.0f, 10.0f, DT, false), 0.0f, 1e-6f);

    /* Con P + D: el salto de consigna solo mueve la salida en kp * salto. */
    pid_ctrl_t q = nuevo(0.002f, 0.0f, 0.0005f, 0.15f, 0.5f, PID_DERIVADA_CORTE_HZ);
    float u0 = pid_paso(&q, 0.0f, 0.0f, DT, false);
    float u1 = pid_paso(&q, 100.0f, 0.0f, DT, false);
    REVISAR_CERCA(u1 - u0, 0.2f, 1e-6f);

    /* La medida sube a 100 °/s por segundo (rampa): la derivada filtrada tiende a
     * 100 y el término D a -kd * 100, con el signo que FRENA el movimiento. */
    pid_ctrl_t r = nuevo(0.0f, 0.0f, 0.001f, 0.15f, 0.5f, PID_DERIVADA_CORTE_HZ);
    float u = 0.0f;
    for (int i = 0; i < 500; i++) u = pid_paso(&r, 0.0f, 100.0f * (float)i * DT, DT, false);
    REVISAR_CERCA(r.derivada, 100.0f, 0.5f);
    REVISAR_CERCA(u, -0.1f, 1e-3f);

    /* El filtro suaviza: un escalón de la medida da una derivada cruda de 10/0.001
     * = 10000, pero la filtrada queda muy por debajo. */
    pid_ctrl_t f = nuevo(0.0f, 0.0f, 0.0f, 0.15f, 0.5f, PID_DERIVADA_CORTE_HZ);
    pid_paso(&f, 0.0f, 0.0f, DT, false);
    pid_paso(&f, 0.0f, 10.0f, DT, false);
    REVISAR(f.derivada > 0.0f && f.derivada < 0.3f * 10000.0f);
}

static void prueba_ganancias_validas(void)
{
    REVISAR(pid_ganancias_validas(PID_VEL_ALABEO, (ganancias_pid_t){ 0.002f, 0.0f, 0.0f }));
    REVISAR(pid_ganancias_validas(PID_VEL_GUINADA, (ganancias_pid_t){ PID_KP_MAX, PID_KI_MAX, PID_KD_MAX }));
    REVISAR(!pid_ganancias_validas(PID_VEL_CABECEO, (ganancias_pid_t){ PID_KP_MAX + 0.1f, 0.0f, 0.0f }));
    REVISAR(!pid_ganancias_validas(PID_VEL_CABECEO, (ganancias_pid_t){ 0.0f, 0.0f, PID_KD_MAX * 2.0f }));
    REVISAR(!pid_ganancias_validas(PID_VEL_ALABEO, (ganancias_pid_t){ -0.001f, 0.0f, 0.0f }));
    REVISAR(!pid_ganancias_validas(PID_VEL_ALABEO, (ganancias_pid_t){ NAN, 0.0f, 0.0f }));
    REVISAR(pid_ganancias_validas(PID_NIVEL_ALABEO, (ganancias_pid_t){ PID_NIVEL_KP_MAX, 0.0f, 0.0f }));
    REVISAR(!pid_ganancias_validas(PID_NIVEL_CABECEO, (ganancias_pid_t){ 3.0f, 0.1f, 0.0f }));
    REVISAR(!pid_ganancias_validas(PID_NIVEL_CABECEO, (ganancias_pid_t){ 3.0f, 0.0f, 0.01f }));
    REVISAR(!pid_ganancias_validas(NUM_EJES_PID, (ganancias_pid_t){ 0.0f, 0.0f, 0.0f }));
    /* Los valores por defecto del contrato deben pasar su propia validación. */
    const ganancias_pid_t defecto[NUM_EJES_PID] = PID_DEFECTO;
    for (int i = 0; i < NUM_EJES_PID; i++) REVISAR(pid_ganancias_validas((eje_pid_t)i, defecto[i]));
}

/* L6-08: una medida NaN no envenena el PID (antes: salida, integral y derivada NaN para siempre). */
static void prueba_nan_no_envenena(void)
{
    pid_ctrl_t p = nuevo(0.01f, 1.0f, 0.001f, 0.15f, 0.5f, PID_DERIVADA_CORTE_HZ);
    for (int i = 0; i < 10; i++) pid_paso(&p, 1.0f, 0.0f, DT, false);
    float u_nan = pid_paso(&p, 1.0f, NAN, DT, false);
    REVISAR_CERCA(u_nan, 0.0f, 0.0f);                 /* ese ms: "no corregir" */
    REVISAR(isfinite(p.integral) && isfinite(p.derivada) && isfinite(p.medida_previa));
    pid_paso(&p, NAN, 0.0f, DT, false);
    pid_paso(&p, 1.0f, INFINITY, DT, false);
    pid_paso(&p, 1.0f, 0.0f, NAN, false);
    float u = 0.0f;
    for (int i = 0; i < 1000; i++) u = pid_paso(&p, 1.0f, 0.0f, DT, false);
    REVISAR(isfinite(u) && isfinite(p.integral) && isfinite(p.derivada));
    REVISAR(u > 0.0f);   /* sigue corrigiendo hacia el lado correcto */
}

/* L6-09: ki = 0 en vuelo quita el término I (antes quedaba congelado hasta ±0.15). */
static void prueba_ki_cero_borra_integral(void)
{
    pid_ctrl_t p = nuevo(0.0f, 1.0f, 0.0f, 0.15f, 0.5f, 0.0f);
    for (int i = 0; i < 2000; i++) pid_paso(&p, 1.0f, 0.0f, DT, false);
    REVISAR_CERCA(p.integral, 0.15f, 1e-6f);
    pid_fijar_ganancias(&p, (ganancias_pid_t){ 0.0f, 0.0f, 0.0f });
    REVISAR_CERCA(pid_paso(&p, 0.0f, 0.0f, DT, false), 0.0f, 0.0f);
    REVISAR_CERCA(p.integral, 0.0f, 0.0f);
}

int main(void)
{
    CORRER(prueba_nan_no_envenena);
    CORRER(prueba_ki_cero_borra_integral);
    CORRER(prueba_proporcional);
    CORRER(prueba_integral);
    CORRER(prueba_anti_windup);
    CORRER(prueba_integral_en_cero);
    CORRER(prueba_reset);
    CORRER(prueba_derivada_sobre_medicion);
    CORRER(prueba_ganancias_validas);
    return resultado_pruebas();
}
