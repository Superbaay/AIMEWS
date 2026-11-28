/*
 * sim_banco — banco de 1 eje (alabeo) SIMULADO para pre-ajustar el PID (plan 7.3).
 * Usa el componente control REAL (controlador.c, mezclador.c, actitud.c, pid.c).
 * NO sustituye a la prueba con hélices: el modelo usa datos ESTIMADOS (TODO(Baay)).
 *
 * Modelo: el dron gira solo en alabeo sobre un eje. I * dw/dt = brazo*(F_izq - F_der) - c*w
 *   - empuje por motor: F = Fmax * e_real (e_real = empuje pedido tras el retardo del motor)
 *   - motor: primer orden, tau_motor
 *   - ESC: el pulso solo se actualiza a esc_hz (retención entre pulsos)
 *   - IMU: ruido medido en la placa real (27-nov-2026)
 * Salida: CSV de métricas por caso en stdout.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "contratos.h"
#include "actitud.h"
#include "controlador.h"
#include "mezclador.h"

typedef struct {
    double inercia;      /* kg m^2 (alabeo) */
    double brazo;        /* m: distancia del motor al eje de alabeo = diagonal/2 * sin45 */
    double fmax_n;       /* N por motor */
    double tau_motor;    /* s */
    double amort;        /* N m s */
    double esc_hz;
} modelo_t;

static unsigned long semilla = 12345;
static double ruido(void) { /* normal ~N(0,1) por Box-Muller con LCG propio */
    semilla = semilla * 1103515245ul + 12345ul; double u1 = ((semilla >> 8) & 0xFFFFFF) / 16777216.0 + 1e-9;
    semilla = semilla * 1103515245ul + 12345ul; double u2 = ((semilla >> 8) & 0xFFFFFF) / 16777216.0;
    return sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
}

typedef struct { double rms_err, sobrepaso, t_asent, max_osc; int oscila; } metrica_t;

/* Escalón de consigna de 10° en alabeo (palanca 10/30) con acelerador 0.5. */
static metrica_t simular(const modelo_t *m, ganancias_pid_t g_vel, float kp_nivel, double t_total, int csv)
{
    ganancias_pid_t g[NUM_EJES_PID] = PID_DEFECTO;
    g[PID_VEL_ALABEO] = g_vel;
    g[PID_NIVEL_ALABEO].kp = kp_nivel;
    controlador_t c; controlador_iniciar(&c, g);
    estimador_t est; kalman_ajuste_t aj = KALMAN_AJUSTE_DEFECTO; estimador_iniciar(&est, &aj);
    double phi = 0, w = 0;                 /* rad, rad/s */
    double e_real[4] = {0.5, 0.5, 0.5, 0.5}, e_esc[4] = {0.5, 0.5, 0.5, 0.5};
    const double dt = 1e-3; double t_esc = 0;
    metrica_t r = {0}; double suma = 0; int n = 0; double ultimo_fuera = 0, max_osc_tarde = 0;
    const double obj = 10.0;
    for (int k = 0; k < (int)(t_total / dt); k++) {
        double t = k * dt;
        /* IMU (marco FRD): alabeo phi -> f = (0, -sin, -cos) g; giro p = w */
        muestra_imu_t mi;
        mi.acel_g.x = 0; mi.acel_g.y = (float)(-sin(phi) + 0.004 * ruido()); mi.acel_g.z = (float)(-cos(phi) + 0.004 * ruido());
        mi.giro_dps.x = (float)(w * 180 / M_PI + 0.05 * ruido()); mi.giro_dps.y = (float)(0.05 * ruido()); mi.giro_dps.z = (float)(0.05 * ruido());
        estimador_paso(&est, &mi, (float)dt);
        actitud_t a; estimador_kalman(&est, &a);
        palancas_t p = {0}; p.alabeo = (t > 0.5) ? (float)(obj / CONSIGNA_ANGULO_MAX) : 0.0f;
        entrada_mezcla_t em; controlador_paso(&c, &a, &p, 0.5f, (float)dt, &em);
        salida_mezcla_t sm; mezclador_mezclar(&em, NULL, RALENTI_ARMADO, &sm);
        t_esc += dt;
        if (t_esc >= 1.0 / m->esc_hz) { t_esc = 0; for (int i = 0; i < 4; i++) e_esc[i] = sm.empuje[i]; }
        for (int i = 0; i < 4; i++) e_real[i] += (e_esc[i] - e_real[i]) * dt / m->tau_motor;
        /* izquierda = M3, M4 ; derecha = M1, M2. Más empuje a la izquierda -> ala derecha abajo (+alabeo) */
        double f_izq = m->fmax_n * (e_real[MOTOR_M3] + e_real[MOTOR_M4]);
        double f_der = m->fmax_n * (e_real[MOTOR_M1] + e_real[MOTOR_M2]);
        double par = m->brazo * (f_izq - f_der) - m->amort * w;
        w += par / m->inercia * dt; phi += w * dt;
        double deg = phi * 180 / M_PI;
        if (deg > 80 || deg < -80) { r.oscila = 2; break; } /* se volteó en el banco */
        if (t > 0.5) {
            double e = deg - obj; suma += e * e; n++;
            if (deg - obj > r.sobrepaso) r.sobrepaso = deg - obj;
            if (fabs(e) > 0.5) ultimo_fuera = t;
            if (t > t_total - 1.5 && fabs(e) > max_osc_tarde) max_osc_tarde = fabs(e);
        }
        if (csv && k % 5 == 0) printf("%.3f,%.3f,%.3f\n", t, deg, a.alabeo);
    }
    r.rms_err = n ? sqrt(suma / n) : 1e9; r.t_asent = ultimo_fuera - 0.5; r.max_osc = max_osc_tarde;
    if (!r.oscila && max_osc_tarde > 1.0) r.oscila = 1;
    return r;
}

int main(int argc, char **argv)
{
    modelo_t m = {
        .inercia = argc > 1 ? atof(argv[1]) : 0.012,   /* TODO(Baay): estimado (1 kg, brazos de 190 mm) */
        .brazo = 0.381 / 2 * 0.7071,                    /* diagonal provisional 381 mm */
        .fmax_n = 0.5 * 9.81,                           /* 500 g por motor (vendedor) */
        .tau_motor = 0.05, .amort = 0.002,
        .esc_hz = argc > 2 ? atof(argv[2]) : 50,
    };
    if (argc > 3 && strcmp(argv[3], "csv") == 0) {
        ganancias_pid_t g = {(float)atof(argv[4]), (float)atof(argv[5]), (float)atof(argv[6])};
        simular(&m, g, (float)atof(argv[7]), 4.0, 1);
        return 0;
    }
    printf("# I=%.4f kg m2, ESC %.0f Hz\n", m.inercia, m.esc_hz);
    /* 1) Kp de velocidad (D=I=0, nivel kp 3) hasta oscilar */
    float kp_osc = 0; metrica_t r;
    for (float kp = 0.001f; kp <= PID_KP_MAX; kp *= 1.25f) {
        r = simular(&m, (ganancias_pid_t){kp, 0, 0}, 3.0f, 5.0, 0);
        if (r.oscila) { kp_osc = kp; break; }
    }
    float kp = kp_osc > 0 ? kp_osc * 0.7f : PID_KP_MAX;
    printf("kp_oscila=%.4f  kp_elegido=%.4f (-30%%)\n", kp_osc, kp);
    /* 2) D para amortiguar: barrido */
    float mejor_kd = 0; double mejor = 1e9;
    for (float kd = 0; kd <= PID_KD_MAX; kd += kp * 0.01f + 1e-5f) {
        r = simular(&m, (ganancias_pid_t){kp, 0, kd}, 3.0f, 5.0, 0);
        if (!r.oscila && r.rms_err < mejor) { mejor = r.rms_err; mejor_kd = kd; }
        if (kd > kp * 0.5f) break;
    }
    /* 3) I pequeño */
    float mejor_ki = 0; mejor = 1e9;
    for (float ki = 0; ki <= kp * 2; ki += kp * 0.1f) {
        r = simular(&m, (ganancias_pid_t){kp, ki, mejor_kd}, 3.0f, 5.0, 0);
        if (!r.oscila && r.rms_err < mejor) { mejor = r.rms_err; mejor_ki = ki; }
    }
    /* 4) nivel kp */
    float mejor_niv = 3; mejor = 1e9;
    for (float kn = 1; kn <= PID_NIVEL_KP_MAX; kn += 0.5f) {
        r = simular(&m, (ganancias_pid_t){kp, mejor_ki, mejor_kd}, kn, 5.0, 0);
        if (!r.oscila && r.rms_err < mejor) { mejor = r.rms_err; mejor_niv = kn; }
    }
    r = simular(&m, (ganancias_pid_t){kp, mejor_ki, mejor_kd}, mejor_niv, 5.0, 0);
    printf("RESULTADO kp=%.4f ki=%.4f kd=%.5f nivel_kp=%.1f | sobrepaso %.2f deg, asentamiento %.2f s, rms %.2f deg, oscila=%d\n",
           kp, mejor_ki, mejor_kd, mejor_niv, r.sobrepaso, r.t_asent, r.rms_err, r.oscila);
    metrica_t d = simular(&m, (ganancias_pid_t){0.002f, 0, 0}, 3.0f, 5.0, 0);
    printf("DEFECTO  kp=0.0020 ki=0 kd=0 nivel_kp=3 | sobrepaso %.2f deg, asentamiento %.2f s, rms %.2f deg, oscila=%d\n",
           d.sobrepaso, d.t_asent, d.rms_err, d.oscila);
    return 0;
}
