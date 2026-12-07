/*
 * prueba_actitud.c — montaje del IMU, ángulos del acelerómetro en FRD y el Kalman
 * con datos SINTÉTICOS (plan 5.4, 7.1-a y ejercicio 3).
 *
 * Datos sintéticos: se inventa un movimiento "verdadero" conocido y se fabrican
 * las lecturas que daría el IMU:
 *   giro  = velocidad verdadera + sesgo 0.5 °/s + ruido ±0.3 °/s
 *   acel  = gravedad con el ángulo verdadero + ruido ±3° en el ángulo
 * Como se conoce la verdad, se puede medir cuánto se equivoca cada filtro.
 * El ruido sale de un generador propio (LCG) con semilla fija: la prueba da
 * SIEMPRE el mismo resultado, en cualquier PC.
 *
 * Opcional:  prueba_actitud salida.csv  -> guarda la corrida "giro" para graficarla
 * (columnas: t, verdadero, acelerometro, kalman, complementario, sesgo_kalman).
 */
#include <stdint.h>
#include <string.h>
#include "actitud.h"
#include "prueba.h"

#define PI_F  3.14159265358979f
#define G2R   (PI_F / 180.0f)
#define DT    0.001f

/* --------------------------------------------------- ruido reproducible */
static uint32_t semilla;
static void lcg_semilla(uint32_t s) { semilla = s; }
/* LCG de "Numerical Recipes": x <- 1664525·x + 1013904223 (mod 2^32). Se usan los
 * 24 bits altos (los bajos de un LCG son poco aleatorios). Devuelve [-1, 1). */
static float lcg_uniforme(void)
{
    semilla = 1664525u * semilla + 1013904223u;
    return (float)(semilla >> 8) / 8388608.0f - 1.0f;
}

/* Fuerza específica en FRD para un alabeo phi y cabeceo theta (grados), en g. */
static vec3_t gravedad_frd(float alabeo, float cabeceo, float escala)
{
    float f = alabeo * G2R, t = cabeceo * G2R;
    return (vec3_t){ escala * sinf(t), -escala * sinf(f) * cosf(t), -escala * cosf(f) * cosf(t) };
}

/* Ajuste para el ruido de ESTA prueba: R = varianza del ruido uniforme ±3° del
 * acelerómetro = 3²/3 = 3 °²; Q pequeña porque el modelo (giro + sesgo constante)
 * es casi exacto. En la Fase 2 R y Q salen de los datos REALES del banco. */
static const kalman_ajuste_t AJUSTE_SINTETICO = { .q_angulo = 1e-5f, .q_sesgo = 1e-9f, .r_medida = 3.0f };

/* ---------------------------------------------------------------- pruebas */

static void prueba_imu_a_cuerpo(void)
{
    const orientacion_imu_t o = ORIENTACION_IMU_GY521_ARRIBA;
    muestra_imu_t m;
    float alabeo, cabeceo;

    /* Plano, componentes arriba: el sensor mide az_s = +1 g -> en FRD f_z = -1. */
    imu_a_cuerpo(&o, (const float[3]){ 0.0f, 0.0f, 1.0f }, (const float[3]){ 0.0f, 0.0f, 0.0f }, &m);
    REVISAR_CERCA(m.acel_g.x, 0.0f, 1e-6f);
    REVISAR_CERCA(m.acel_g.y, 0.0f, 1e-6f);
    REVISAR_CERCA(m.acel_g.z, -1.0f, 1e-6f);
    angulos_acelerometro(&m.acel_g, &alabeo, &cabeceo);
    REVISAR_CERCA(alabeo, 0.0f, 1e-4f);
    REVISAR_CERCA(cabeceo, 0.0f, 1e-4f);

    /* Lado izquierdo arriba = ala DERECHA abajo 10°: el sensor (Y a la izquierda)
     * ve ay_s = +sin 10°. Debe salir alabeo +10°. */
    imu_a_cuerpo(&o, (const float[3]){ 0.0f, sinf(10.0f * G2R), cosf(10.0f * G2R) },
                 (const float[3]){ 0.0f, 0.0f, 0.0f }, &m);
    angulos_acelerometro(&m.acel_g, &alabeo, &cabeceo);
    REVISAR_CERCA(alabeo, 10.0f, 1e-3f);
    REVISAR_CERCA(cabeceo, 0.0f, 1e-3f);

    /* Nariz arriba 10°: el eje X del sensor (hacia el frente) apunta un poco hacia
     * arriba y mide ax_s = +sin 10°. Debe salir cabeceo +10°. */
    imu_a_cuerpo(&o, (const float[3]){ sinf(10.0f * G2R), 0.0f, cosf(10.0f * G2R) },
                 (const float[3]){ 0.0f, 0.0f, 0.0f }, &m);
    angulos_acelerometro(&m.acel_g, &alabeo, &cabeceo);
    REVISAR_CERCA(alabeo, 0.0f, 1e-3f);
    REVISAR_CERCA(cabeceo, 10.0f, 1e-3f);

    /* El giro se rota igual: (x_s, -y_s, -z_s). */
    imu_a_cuerpo(&o, (const float[3]){ 0.0f, 0.0f, 1.0f }, (const float[3]){ 5.0f, 6.0f, 7.0f }, &m);
    REVISAR_CERCA(m.giro_dps.x, 5.0f, 0.0f);
    REVISAR_CERCA(m.giro_dps.y, -6.0f, 0.0f);
    REVISAR_CERCA(m.giro_dps.z, -7.0f, 0.0f);
}

static void prueba_angulos_frd(void)
{
    float alabeo, cabeceo;
    vec3_t f = gravedad_frd(25.0f, -15.0f, 1.0f);
    angulos_acelerometro(&f, &alabeo, &cabeceo);
    REVISAR_CERCA(alabeo, 25.0f, 1e-3f);
    REVISAR_CERCA(cabeceo, -15.0f, 1e-3f);
    f = gravedad_frd(-40.0f, 30.0f, 1.0f);
    angulos_acelerometro(&f, &alabeo, &cabeceo);
    REVISAR_CERCA(alabeo, -40.0f, 1e-3f);
    REVISAR_CERCA(cabeceo, 30.0f, 1e-3f);
}

static void prueba_kalman_envolvimiento(void)
{
    /* Boca abajo, en el borde ±180: el ángulo está en 179° y el acelerómetro dice
     * -179°. La diferencia real es +2°; el filtro no debe "dar media vuelta". */
    kalman_ajuste_t aj = KALMAN_AJUSTE_DEFECTO;
    kalman_eje_t k;
    kalman_iniciar(&k, 179.0f);
    for (int i = 0; i < 2000; i++) kalman_paso(&k, &aj, 0.0f, -179.0f, true, DT);
    float error = k.angulo - (-179.0f);
    if (error > 180.0f) error -= 360.0f;
    if (error < -180.0f) error += 360.0f;
    REVISAR_CERCA(error, 0.0f, 0.5f);
    REVISAR(k.angulo >= -180.0f && k.angulo <= 180.0f);
}

static void prueba_kalman_sin_correccion(void)
{
    /* corregir = false (aceleración rechazada): solo predicción, el ángulo sigue
     * al giro menos el sesgo estimado y P crece. */
    kalman_ajuste_t aj = KALMAN_AJUSTE_DEFECTO;
    kalman_eje_t k;
    kalman_iniciar(&k, 0.0f);
    k.sesgo = 1.0f;
    float p_antes = k.P[0][0];
    for (int i = 0; i < 1000; i++) kalman_paso(&k, &aj, 11.0f, 90.0f, false, DT);
    REVISAR_CERCA(k.angulo, 10.0f, 1e-2f);     /* (11 - 1) °/s durante 1 s */
    REVISAR_CERCA(k.sesgo, 1.0f, 0.0f);
    REVISAR(k.P[0][0] > p_antes);
}

/* Corrida "giro": el dron se balancea en alabeo 20·sin(2π·0.2·t) durante 60 s. */
typedef struct {
    float sesgo_medio;      /* sesgo estimado, media de los últimos 10 s */
    float rms_kalman;       /* error RMS del ángulo, últimos 30 s */
    float rms_comp;
    float rms_acel;         /* error RMS del acelerómetro solo (referencia) */
} resultado_giro_t;

static resultado_giro_t corrida_giro_reposo(const kalman_ajuste_t *aj, FILE *csv, int reposo_ms);
static resultado_giro_t corrida_giro(const kalman_ajuste_t *aj, FILE *csv) { return corrida_giro_reposo(aj, csv, 0); }

/* reposo_ms: antes de moverse, quieto (con el mismo sesgo) ese tiempo: como en el dron, que se arma
 * apoyado; con la R adaptativa (R7F-06) el sesgo se aprende quieto y en maniobra se congela. */
static resultado_giro_t corrida_giro_reposo(const kalman_ajuste_t *aj, FILE *csv, int reposo_ms)
{
    const int pasos = 60000;
    const float sesgo = 0.5f, amp = 20.0f, w = 2.0f * PI_F * 0.2f;
    estimador_t e;
    estimador_iniciar(&e, aj);
    lcg_semilla(12345u);
    resultado_giro_t r = { 0 };
    double suma_sesgo = 0, se_k = 0, se_c = 0, se_a = 0;   /* acumuladores en double: solo en la PC */
    int n_sesgo = 0, n_err = 0;
    if (csv) fprintf(csv, "t,verdadero,acelerometro,kalman,complementario,sesgo_kalman\n");
    for (int i = 0; i < reposo_ms; i++) {
        muestra_imu_t m0 = { .acel_g = gravedad_frd(3.0f * lcg_uniforme(), 0.0f, 1.0f),
                             .giro_dps = { sesgo + 0.3f * lcg_uniforme(), 0.0f, 0.0f } };
        estimador_paso(&e, &m0, DT);
    }

    for (int i = 0; i < pasos; i++) {
        float t = (float)i * DT;
        float verdadero = amp * sinf(w * t);
        float acel_ang = verdadero + 3.0f * lcg_uniforme();
        muestra_imu_t m = {
            .acel_g = gravedad_frd(acel_ang, 0.0f, 1.0f),
            .giro_dps = { amp * w * cosf(w * t) + sesgo + 0.3f * lcg_uniforme(), 0.0f, 0.0f },
        };
        estimador_paso(&e, &m, DT);
        actitud_t k, c;
        estimador_kalman(&e, &k);
        estimador_complementario(&e, &c);
        if (i >= pasos - 10000) { suma_sesgo += (double)e.alabeo.sesgo; n_sesgo++; }
        if (i >= pasos - 30000) {
            se_k += (double)((k.alabeo - verdadero) * (k.alabeo - verdadero));
            se_c += (double)((c.alabeo - verdadero) * (c.alabeo - verdadero));
            se_a += (double)((acel_ang - verdadero) * (acel_ang - verdadero));
            n_err++;
        }
        if (csv && i % 10 == 0) {
            fprintf(csv, "%.3f,%.4f,%.4f,%.4f,%.4f,%.5f\n", (double)t, (double)verdadero, (double)acel_ang,
                    (double)k.alabeo, (double)c.alabeo, (double)e.alabeo.sesgo);
        }
    }
    r.sesgo_medio = (float)(suma_sesgo / n_sesgo);
    r.rms_kalman = sqrtf((float)(se_k / n_err));
    r.rms_comp = sqrtf((float)(se_c / n_err));
    r.rms_acel = sqrtf((float)(se_a / n_err));
    return r;
}

static FILE *archivo_csv = NULL;

static void prueba_kalman_giro_con_sesgo(void)
{
    resultado_giro_t r = corrida_giro(&AJUSTE_SINTETICO, archivo_csv);
    printf("  giro (Q,R para este ruido): sesgo %.3f °/s (real 0.5) | RMS kalman %.3f°, complementario %.3f°, "
           "acelerómetro solo %.3f°\n",
           (double)r.sesgo_medio, (double)r.rms_kalman, (double)r.rms_comp, (double)r.rms_acel);
    REVISAR_CERCA(r.sesgo_medio, 0.5f, 0.1f);   /* recupera el sesgo */
    REVISAR(r.rms_kalman < 0.5f);                /* recupera el ángulo, mucho mejor que el acelerómetro */
    REVISAR(r.rms_kalman < r.rms_acel / 3.0f);

    /* Mismo movimiento con los valores de PARTIDA del contrato: solo se informa
     * (están pensados para el ruido real, aún sin medir; la Fase 2 los ajusta). */
    const kalman_ajuste_t defecto = KALMAN_AJUSTE_DEFECTO;
    resultado_giro_t d = corrida_giro_reposo(&defecto, NULL, 10000);   /* 10 s apoyado al armar */
    printf("  giro (KALMAN_AJUSTE_DEFECTO):  sesgo %.3f °/s | RMS kalman %.3f°, complementario %.3f°\n",
           (double)d.sesgo_medio, (double)d.rms_kalman, (double)d.rms_comp);
    REVISAR(isfinite(d.rms_kalman) && d.rms_kalman < r.rms_acel);
}

static void prueba_quieto_no_deriva(void)
{
    /* Dron QUIETO y nivelado, con sesgo en p y q. 40 s con el acelerómetro válido y
     * luego 10 s "acelerando" (|f| = 1.3 g, se rechaza la corrección). */
    const float sesgo_p = 0.5f, sesgo_q = -0.3f, sesgo_r = 0.2f;
    estimador_t e;
    estimador_iniciar(&e, &AJUSTE_SINTETICO);
    lcg_semilla(777u);
    double media_k = 0, media_c = 0;
    int n = 0;
    actitud_t k, c;
    for (int i = 0; i < 50000; i++) {
        bool acelerando = i >= 40000;
        float ra = 3.0f * lcg_uniforme(), ca = 3.0f * lcg_uniforme();
        muestra_imu_t m = {
            .acel_g = gravedad_frd(ra, ca, acelerando ? 1.3f : 1.0f),
            .giro_dps = { sesgo_p + 0.3f * lcg_uniforme(), sesgo_q + 0.3f * lcg_uniforme(),
                          sesgo_r + 0.3f * lcg_uniforme() },
        };
        estimador_paso(&e, &m, DT);
        estimador_kalman(&e, &k);
        estimador_complementario(&e, &c);
        if (i >= 30000 && i < 40000) { media_k += (double)k.alabeo; media_c += (double)c.alabeo; n++; }
        if (i == 39999) REVISAR(e.ultima_corregida);
        if (i == 40000) REVISAR(!e.ultima_corregida);
    }
    float mk = (float)(media_k / n), mc = (float)(media_c / n);
    printf("  quieto, 30-40 s: error medio alabeo kalman %.3f°, complementario %.3f° (teoría sesgo·tau = %.2f°); "
           "sesgos %.3f / %.3f °/s\n",
           (double)mk, (double)mc, (double)(sesgo_p * 0.5f), (double)e.alabeo.sesgo, (double)e.cabeceo.sesgo);
    printf("  tras 10 s sin acelerómetro: kalman %.2f° / %.2f°, complementario %.2f° / %.2f°, guiñada %.2f°\n",
           (double)k.alabeo, (double)k.cabeceo, (double)c.alabeo, (double)c.cabeceo, (double)k.guinada);
    /* Con el acelerómetro: el complementario se queda desviado sesgo·tau; el Kalman no. */
    REVISAR_CERCA(mk, 0.0f, 0.1f);
    REVISAR(mc > 0.15f && mc < 0.35f);
    REVISAR_CERCA(e.alabeo.sesgo, sesgo_p, 0.1f);
    REVISAR_CERCA(e.cabeceo.sesgo, sesgo_q, 0.1f);
    /* Sin acelerómetro 10 s: el complementario deriva sesgo·10 s; el Kalman casi no
     * porque ya conoce el sesgo y lo resta. */
    REVISAR(fabsf(k.alabeo) < 1.0f && fabsf(k.cabeceo) < 1.0f);
    REVISAR(c.alabeo > 4.0f && c.cabeceo < -2.4f);
    /* La guiñada no tiene corrección: deriva sesgo_r · 50 s = 10°. */
    REVISAR_CERCA(k.guinada, sesgo_r * 50.0f, 0.5f);
}

static void prueba_estimador_inicio(void)
{
    /* La primera muestra fija el ángulo desde el acelerómetro (no desde 0). */
    estimador_t e;
    estimador_iniciar(&e, NULL);   /* NULL = KALMAN_AJUSTE_DEFECTO */
    muestra_imu_t m = { .acel_g = gravedad_frd(10.0f, -5.0f, 1.0f), .giro_dps = { 1.0f, 2.0f, 3.0f } };
    estimador_paso(&e, &m, DT);
    actitud_t k, c;
    estimador_kalman(&e, &k);
    estimador_complementario(&e, &c);
    REVISAR(e.iniciado);
    REVISAR_CERCA(k.alabeo, 10.0f, 1e-3f);
    REVISAR_CERCA(k.cabeceo, -5.0f, 1e-3f);
    REVISAR_CERCA(c.alabeo, 10.0f, 1e-3f);
    REVISAR_CERCA(k.guinada, 0.0f, 0.0f);
    REVISAR_CERCA(k.vel_alabeo, 1.0f, 0.0f);
    { const kalman_ajuste_t def = KALMAN_AJUSTE_DEFECTO; REVISAR_CERCA(e.ajuste.r_medida, def.r_medida, 0.0f); }

    /* La guiñada se envuelve a ±180: 200 °/s durante 1 s -> 200° -> -160°. */
    for (int i = 0; i < 1000; i++) {
        muestra_imu_t g = { .acel_g = gravedad_frd(0.0f, 0.0f, 1.0f), .giro_dps = { 0.0f, 0.0f, 200.0f } };
        estimador_paso(&e, &g, DT);
    }
    estimador_kalman(&e, &k);
    REVISAR_CERCA(k.guinada, -160.0f, 0.1f);
    REVISAR_CERCA(k.vel_guinada, 200.0f, 0.1f);   /* el paso bajo ya se asentó */

    /* fijar_ajuste cambia las perillas sin tocar el ángulo. */
    float antes = e.alabeo.angulo;
    estimador_fijar_ajuste(&e, &AJUSTE_SINTETICO);
    REVISAR_CERCA(e.alabeo.angulo, antes, 0.0f);
    REVISAR_CERCA(e.ajuste.r_medida, 3.0f, 0.0f);
}

/* R6F-05: guiñada con el dron inclinado. Ángulos de Euler constantes (cabeceo 10°, alabeo 0)
 * girando el rumbo a 60 °/s: el giro del CUERPO tiene p = -ψ' sin θ (≈ -10 °/s) aunque el alabeo no
 * cambie. Sin acoplar la guiñada, integrar p en el alabeo lo arrastraba; con la cinemática de Euler
 * se queda en su sitio (y la R adaptativa no deja que el acelerómetro lo "arregle" a la fuerza). */
static void prueba_guinada_acoplada(void)
{
    estimador_t e;
    estimador_iniciar(&e, NULL);
    const float cab = 10.0f, psi_p = 60.0f;
    muestra_imu_t m;
    m.acel_g = gravedad_frd(0.0f, cab, 1.0f);
    m.giro_dps = (vec3_t){ -psi_p * sinf(cab * G2R), 0.0f, psi_p * cosf(cab * G2R) };
    for (int i = 0; i < 10000; i++) estimador_paso(&e, &m, DT);
    actitud_t s;
    estimador_kalman(&e, &s);
    printf("  guiñada 60 °/s con cabeceo 10°: alabeo %.2f°, cabeceo %.2f° (factor R %.0f)\n", (double)s.alabeo,
           (double)s.cabeceo, (double)e.factor_r);
    REVISAR(fabsf(s.alabeo) < 1.0f);
    REVISAR(fabsf(s.cabeceo - cab) < 1.0f);
}

/* R6F-05: aceleración horizontal sostenida. Un multirrotor inclinado 15° que acelera mide solo el
 * empuje, a lo largo de su eje: f = (0, 0, -1/cos 15°) en el cuerpo; el "ángulo del acelerómetro"
 * dice 0° (nivelado). Con la R adaptativa (|f| = 1.035 g) el Kalman se queda más cerca de los 15°
 * reales que sin ella (en el círculo del arnés r6, con giro sostenido, el error baja de ~44° a ~5°). */
static float error_tras_acelerar(const kalman_ajuste_t *aj)
{
    estimador_t e;
    estimador_iniciar(&e, aj);
    muestra_imu_t m = { .acel_g = gravedad_frd(0.0f, -15.0f, 1.0f), .giro_dps = { 0.0f, 0.0f, 0.0f } };
    for (int i = 0; i < 5000; i++) estimador_paso(&e, &m, DT);   /* quieto 5 s en el ángulo real: P estable */
    m.acel_g = (vec3_t){ 0.0f, 0.0f, -1.0f / cosf(15.0f * G2R) };
    for (int i = 0; i < 2000; i++) estimador_paso(&e, &m, DT);
    actitud_t s;
    estimador_kalman(&e, &s);
    return fabsf(s.cabeceo - (-15.0f));
}

static void prueba_aceleracion_sostenida(void)
{
    kalman_ajuste_t sin = KALMAN_AJUSTE_DEFECTO;
    sin.acel_tol_g = 0.0f;
    sin.giro_ref_dps = 0.0f;
    float err_sin = error_tras_acelerar(&sin), err_con = error_tras_acelerar(NULL);
    printf("  2 s acelerando inclinado 15°: error %.1f° sin adaptar, %.1f° con la R adaptativa\n", (double)err_sin, (double)err_con);
    REVISAR(err_sin > 10.0f);           /* sin adaptar, sigue al acelerómetro (el problema de R6F-05) */
    REVISAR(err_con < 0.7f * err_sin);   /* (solo por |f|; con giro sostenido, círculo, baja mucho más) */
}

/* R7F-08: una muestra con NaN no deja ningún filtro en NaN (y se cuenta). */
static void prueba_nan(void)
{
    estimador_t e;
    estimador_iniciar(&e, NULL);
    muestra_imu_t m = { .acel_g = { 0.0f, 0.0f, -1.05f }, .giro_dps = { 0.0f, 0.0f, 0.0f } };
    for (int i = 0; i < 3000; i++) {
        muestra_imu_t mm = m;
        if (i == 1000) mm.acel_g.x = NAN;
        if (i == 1500) mm.giro_dps.y = INFINITY;
        estimador_paso(&e, &mm, DT);
    }
    REVISAR(isfinite(e.f_lp.x) && isfinite(e.w_lp.y) && isfinite(e.factor_r) && isfinite(e.alabeo.angulo));
    REVISAR(e.muestras_malas == 2);
    /* R7F-07: escala 1.05 quieto: la referencia de |f| la aprende y la R adaptativa vuelve a ~1 */
    REVISAR(fabsf(e.g_ref - 1.05f) < 0.01f && e.factor_r < 2.0f);
}

/* R7F-10: rangos del ajuste (los de Kconfig) */
static void prueba_ajuste_valido(void)
{
    kalman_ajuste_t k = KALMAN_AJUSTE_DEFECTO;
    REVISAR(kalman_ajuste_valido(&k));
    k.acel_tol_g = 0.0f; k.giro_ref_dps = 0.0f; REVISAR(kalman_ajuste_valido(&k));   /* sin adaptación */
    k.acel_tol_g = 1e-6f; REVISAR(!kalman_ajuste_valido(&k));
    k.acel_tol_g = 0.3f; REVISAR(!kalman_ajuste_valido(&k));
    k.acel_tol_g = 0.01f; k.giro_ref_dps = 0.05f; REVISAR(!kalman_ajuste_valido(&k));
    k.giro_ref_dps = 60.0f; REVISAR(!kalman_ajuste_valido(&k));
    k.giro_ref_dps = 2.0f; k.r_medida = NAN; REVISAR(!kalman_ajuste_valido(&k));
}

/* R7F-06: órbita coordinada (20°, guiñada 15 °/s, 60 s) tras armar quieto: el acelerómetro "ve
 * nivelado" (el empuje va por el eje del cuerpo); en órbita no corrige y manda el giro con Euler. */
static void prueba_orbita(void)
{
    estimador_t e;
    estimador_iniciar(&e, NULL);
    const float bank = 20.0f, psi_p = 15.0f;
    float emax = 0.0f;
    for (int i = 0; i < 70000; i++) {
        float t = (float)i * DT;
        float tr = t - 10.0f;   /* 10 s quieto (armado) */
        float k = tr < 0.0f ? 0.0f : (tr < 2.0f ? tr / 2.0f : 1.0f);
        float fi = bank * k, rate = psi_p * k, dfi = (tr >= 0.0f && tr < 2.0f) ? bank / 2.0f : 0.0f;
        muestra_imu_t m;
        /* empuje por el eje del cuerpo (giro coordinado, sin arrastre): f = (0, 0, -1/cos fi) */
        m.acel_g = tr < 0.0f ? gravedad_frd(0.0f, 0.0f, 1.0f) : (vec3_t){ 0.0f, 0.0f, -1.0f / cosf(fi * G2R) };
        /* tasas del cuerpo para fi' y psi' (theta = 0): p = fi', q = psi' sin fi, r = psi' cos fi */
        m.giro_dps = (vec3_t){ dfi + 0.3f * lcg_uniforme(), rate * sinf(fi * G2R), rate * cosf(fi * G2R) };
        estimador_paso(&e, &m, DT);
        if (tr > 2.0f) {
            actitud_t s;
            estimador_kalman(&e, &s);
            float err = fabsf(s.alabeo - fi);
            if (err > emax) emax = err;
        }
    }
    printf("  órbita 20°/15 °/s 60 s tras 10 s quieto: error máx %.2f°\n", (double)emax);
    REVISAR(emax < 5.0f);
}

/* R8F-01: flotar inclinado contra el viento (alabeo 8°) girando lento la cámara (guiñada 6 °/s), con un
 * sesgo de 1 °/s que aparece tras armar: |f| ≈ 1 g (no es un giro coordinado), así que el acelerómetro
 * debe seguir corrigiendo (y aprendiendo el sesgo). */
static void prueba_viento_guinada_lenta(void)
{
    estimador_t e;
    estimador_iniciar(&e, NULL);
    const float fi = 8.0f, psi_p = 6.0f;
    float emax = 0.0f;
    for (int i = 0; i < 70000; i++) {
        float t = (float)i * DT;
        bool quieto = t < 10.0f;
        muestra_imu_t m;
        if (quieto) {
            m.acel_g = gravedad_frd(0.0f, 0.0f, 1.0f);
            m.giro_dps = (vec3_t){ 0.3f * lcg_uniforme(), 0.0f, 0.0f };
        } else {
            /* inclinado por el viento, sin aceleración: f = gravedad vista con fi (|f| = 1 g) */
            m.acel_g = gravedad_frd(fi, 0.0f, 1.0f);
            m.giro_dps = (vec3_t){ 1.0f + 0.3f * lcg_uniforme(), psi_p * sinf(fi * G2R), psi_p * cosf(fi * G2R) };
        }
        estimador_paso(&e, &m, DT);
        if (t > 40.0f) {
            actitud_t s;
            estimador_kalman(&e, &s);
            float err = fabsf(s.alabeo - (quieto ? 0.0f : fi));
            if (err > emax) emax = err;
        }
    }
    printf("  viento 8° + guiñada 6 °/s + sesgo 1 °/s: error máx (t > 40 s) %.2f°, órbita=%d\n", (double)emax, (int)e.orbita);
    REVISAR(!e.orbita);
    REVISAR(emax < 3.0f);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        archivo_csv = fopen(argv[1], "w");
        if (!archivo_csv) printf("no se pudo abrir %s\n", argv[1]);
    }
    CORRER(prueba_imu_a_cuerpo);
    CORRER(prueba_angulos_frd);
    CORRER(prueba_kalman_envolvimiento);
    CORRER(prueba_kalman_sin_correccion);
    CORRER(prueba_kalman_giro_con_sesgo);
    CORRER(prueba_quieto_no_deriva);
    CORRER(prueba_estimador_inicio);
    CORRER(prueba_guinada_acoplada);
    CORRER(prueba_aceleracion_sostenida);
    CORRER(prueba_nan);
    CORRER(prueba_ajuste_valido);
    CORRER(prueba_orbita);
    CORRER(prueba_viento_guinada_lenta);
    if (archivo_csv) fclose(archivo_csv);
    return resultado_pruebas();
}
