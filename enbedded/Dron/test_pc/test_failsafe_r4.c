/* test_failsafe_r4.c — auditoría R4 del firmware (R4F-01/02/03/07), portado del arnés del auditor
 * (scratchpad r4fw/prueba_fs_r4.c) + casos de la corrección. armado.c REAL; física vertical con
 * empuje lineal, arrastre cuadrático relativo al aire, golpe al tocar y baro a 10 Hz.
 * La IMU da un VECTOR con vibración por eje y error de escala; al failsafe le llega:
 *   - VERTICAL: la componente vertical (lo que calcula tarea_vuelo desde R4F-01; nivelado = az);
 *   - MODULO:   |a| (lo que llegaba antes: rectifica la vibración lateral). Se prueba igual, para
 *               que el failsafe tampoco dependa de eso. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "armado.h"
#define DT 0.001f
#define PI_F 3.14159265f
static int fallos;
/* R6: sin barómetro el acelerador es monótono no creciente (armado.h, FS_SB_*): toque más duro,
 * acotado por la velocidad terminal en el piso de la bajada (0.80 x 0.90 del flotar; ~7.4 m/s con el
 * arrastre de 0.05 de este arnés). */
#define SB_TOQUE_MAX 7.5f
#define REVISA(c, ...) do { if (c) printf("ok    "); else { printf("FALLA "); fallos++; } printf(__VA_ARGS__); printf("\n"); } while (0)
static uint32_t semilla = 4242u;
static float ruido(float amp) { semilla = semilla * 1103515245u + 12345u; return amp * (2.0f * (float)((semilla >> 8) & 0xFFFF) / 65535.0f - 1.0f); }

typedef enum { VERTICAL, MODULO } entrada_t;
typedef struct {
    entrada_t entrada;
    float h0, u_real, vib_xy, beta, rafaga_w, t_r0, r_dur, t_max;
    int con_baro;
    float arbusto_m;   /* > 0: el LiDAR ve un arbusto/cultivo de esta altura (no lo sostiene) */
    float lidar_hasta_m;
} esc_t;
typedef struct { float t_des, h_des, v_toque, h_max, t_toque; char motivo[48]; } res_t;

static esc_t def(void)
{
    esc_t s;
    memset(&s, 0, sizeof s);
    s.entrada = VERTICAL; s.h0 = 30.0f; s.u_real = 0.844f; s.t_max = 300.0f;
    return s;
}

static res_t simular(const esc_t *s)
{
    const float flotar = 0.844f;
    armado_t a; armado_iniciar(&a);
    ajustes_armado_t c; armado_ajustes_defecto(&c); c.acelerador_flotar = flotar; armado_configurar(&a, &c);
    entradas_armado_t e; memset(&e, 0, sizeof e);
    e.imu_lista = true; e.enlace_autorizado = true; e.v_celda = -1.0f;
    e.acel_valida = true; e.acel_g = 1.0f; e.giro_dps = 1.0f;
    armado_pedir_armar(&a, &e);
    for (int i = 0; i < 1000; i++) { e.acel_g = 1.0f + ruido(0.02f); armado_paso(&a, &e, DT); }
    e.acelerador = s->u_real; armado_paso(&a, &e, DT);
    e.enlace_autorizado = false;
    res_t r = {-1, 0, 0, s->h0, -1, ""};
    float h = s->h0, v = 0, f = 1.0f, baro = s->h0, suma = 0, vt = 0, acel = s->u_real;
    int n = 0, golpe = 0, toco = 0;
    for (int ms = 1; ms <= (int)(s->t_max * 1000.0f); ms++) {
        float t = (float)ms * DT;
        float k = acel / flotar;
        float vx = s->vib_xy * k * sinf(2 * PI_F * 80.0f * t + 0.3f), vy = s->vib_xy * k * sinf(2 * PI_F * 93.0f * t + 1.7f);
        float esc = toco ? 1.0f : 1.0f + s->beta;
        float ax = vx * esc, ay = vy * esc, az = f * esc;
        e.acel_g = s->entrada == VERTICAL ? az : sqrtf(ax * ax + ay * ay + az * az);
        e.giro_dps = 3.0f + fabsf(ruido(4.0f));
        suma += h + ruido(0.10f); n++;
        if (ms % 100 == 0) { baro = suma / (float)n; suma = 0; n = 0; }
        e.baro_valido = s->con_baro; e.altura_m = baro;
        float suelo = (s->arbusto_m > 0.0f && h > s->arbusto_m) ? h - s->arbusto_m : h;
        e.lidar_valido = s->lidar_hasta_m > 0.0f && suelo < s->lidar_hasta_m;
        e.suelo_m = suelo;
        acel = armado_paso(&a, &e, DT);
        if (a.estado != VUELO_FAILSAFE) { r.t_des = t; r.h_des = h; snprintf(r.motivo, sizeof r.motivo, "%s", a.motivo); break; }
        e.acelerador = acel;
        float w = (t >= s->t_r0 && t < s->t_r0 + s->r_dur) ? s->rafaga_w : 0.0f;
        float vrel = v - w;
        float acc = 9.81f * (acel / s->u_real - 1.0f) - 0.05f * vrel * fabsf(vrel);
        if (!toco || acc > 0) { v += acc * DT; h += v * DT; }
        f = (acc + 9.81f) / 9.81f;
        if (h > r.h_max) r.h_max = h;
        if (h <= 0) {
            if (!toco) { vt = fabsf(v); golpe = 20; r.t_toque = t; r.v_toque = vt; }
            toco = 1; h = 0; if (v < 0) v = 0; f = 1.0f;
        } else if (toco && h > 0.02f) {
            toco = 0;
        }
        if (toco && acc <= 0.0f) { h = 0.0f; v = 0.0f; f = 1.0f; }   /* apoyado: el suelo lo sostiene */
        if (golpe > 0) { f = 1.0f + vt / (9.81f * 0.020f); golpe--; }
    }
    if (r.t_des < 0) snprintf(r.motivo, sizeof r.motivo, "sigue en FAILSAFE");
    return r;
}

static int en_el_aire(const res_t *r) { return r->t_des > 0 && r->h_des > 0.3f; }

int main(void)
{
    printf("== R4F-01: vibracion lateral (entrada VERTICAL, la del firmware) ==\n");
    const float vibs[] = {0.0f, 0.5f, 0.9f, 1.5f};
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < 4; i++) {
            esc_t s = def(); s.vib_xy = vibs[i]; s.con_baro = b;
            res_t r = simular(&s);
            REVISA(!en_el_aire(&r) && r.t_des > 0 && r.v_toque < (b ? 1.2f : SB_TOQUE_MAX) && r.t_des - r.t_toque < 20.0f,
                   "%s baro, vib XY +-%.1f g: toca a %.1f m/s (t=%.1f), desarma t=%.1f '%s'", b ? "con" : "sin", (double)vibs[i],
                   (double)r.v_toque, (double)r.t_toque, (double)r.t_des, r.motivo);
        }
    printf("== R4F-01/02: con |a| (la vibracion rectificada) tampoco desarma en el aire ni se queda girando ==\n");
    for (int b = 0; b < 2; b++)
        for (int i = 1; i < 4; i++) {
            esc_t s = def(); s.entrada = MODULO; s.vib_xy = vibs[i]; s.con_baro = b;
            res_t r = simular(&s);
            REVISA(!en_el_aire(&r) && r.t_des > 0, "%s baro, |a| con vib XY +-%.1f g: toca a %.1f m/s, desarma t=%.1f h=%.1f '%s'",
                   b ? "con" : "sin", (double)vibs[i], (double)r.v_toque, (double)r.t_des, (double)r.h_des, r.motivo);
        }
    printf("== R4F-02: dron que flota con mucho menos que el configurado (0.844) ==\n");
    const float ur[] = {0.59f, 0.46f, 0.42f};
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < 3; i++) {
            esc_t s = def(); s.u_real = ur[i]; s.con_baro = b;
            res_t r = simular(&s);
            REVISA(!en_el_aire(&r) && r.t_des > 0 && r.h_max < s.h0 + 1.0f, "%s baro, flota con %.2f: desarma t=%.1f h=%.1f, h_max %.1f '%s'",
                   b ? "con" : "sin", (double)ur[i], (double)r.t_des, (double)r.h_des, (double)r.h_max, r.motivo);
        }
    printf("== R4F-02: corriente ascendente durante la sonda ==\n");
    const float ws[] = {9.0f, 12.0f, 15.0f};
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < 3; i++) {
            esc_t s = def(); s.con_baro = b; s.rafaga_w = ws[i]; s.t_r0 = 10.0f; s.r_dur = 4.0f;
            res_t r = simular(&s);
            REVISA(!en_el_aire(&r) && r.t_des > 0, "%s baro, corriente de %.0f m/s 4 s: desarma t=%.1f h=%.1f '%s'",
                   b ? "con" : "sin", (double)ws[i], (double)r.t_des, (double)r.h_des, r.motivo);
        }
    printf("== R4F-03: error de escala del acelerometro en vuelo ==\n");
    const float betas[] = {-0.03f, -0.005f, 0.005f, 0.05f};
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < 4; i++) {
            esc_t s = def(); s.beta = betas[i]; s.h0 = 60.0f; s.t_max = 600.0f; s.con_baro = b;
            res_t r = simular(&s);
            REVISA(r.h_max < s.h0 + 1.0f && r.t_toque > 0 && r.v_toque < (b ? 1.2f : SB_TOQUE_MAX) && r.t_des > 0 && !en_el_aire(&r),
                   "%s baro, beta %+.3f desde 60 m: h_max %.1f, toca t=%.1f a %.1f m/s, desarma t=%.1f '%s'", b ? "con" : "sin",
                   (double)betas[i], (double)r.h_max, (double)r.t_toque, (double)r.v_toque, (double)r.t_des, r.motivo);
        }
    printf("== R4F-07: el LiDAR ve un arbusto de 2.5 m (no lo sostiene) ==\n");
    for (int b = 0; b < 2; b++) {
        esc_t s = def(); s.h0 = 12.0f; s.arbusto_m = 2.5f; s.lidar_hasta_m = 12.0f; s.con_baro = b;
        res_t r = simular(&s);
        REVISA(!en_el_aire(&r) && r.t_des > 0 && r.v_toque < (b ? 3.0f : SB_TOQUE_MAX), "%s baro, LiDAR < 0.2 m sobre el arbusto: desarma t=%.1f h=%.2f (toca %.1f m/s) '%s'",
               b ? "con" : "sin", (double)r.t_des, (double)r.h_des, (double)r.v_toque, r.motivo);
    }
    {
        esc_t s = def(); s.h0 = 6.0f; s.lidar_hasta_m = 12.0f; s.con_baro = 1;
        res_t r = simular(&s);
        REVISA(r.t_des > 0 && r.h_des < 0.05f && r.t_des - r.t_toque < 10.0f, "LiDAR normal: desarma en el suelo %.1f s tras tocar '%s'",
               (double)(r.t_des - r.t_toque), r.motivo);
    }
    printf("== R4F-02/03: flotar del piloto = media de los ultimos segundos (no el ultimo valor) ==\n");
    {
        armado_t a; armado_iniciar(&a);
        ajustes_armado_t c; armado_ajustes_defecto(&c); c.acelerador_flotar = 0.844f; armado_configurar(&a, &c);
        entradas_armado_t e; memset(&e, 0, sizeof e);
        e.imu_lista = true; e.enlace_autorizado = true; e.v_celda = -1.0f; e.acel_valida = true; e.acel_g = 1.0f; e.giro_dps = 1.0f;
        armado_pedir_armar(&a, &e);
        e.acelerador = 0.70f;
        for (int i = 0; i < 10000; i++) armado_paso(&a, &e, DT);   /* 10 s flotando con 0.70 */
        e.acelerador = 0.95f;
        for (int i = 0; i < 200; i++) armado_paso(&a, &e, DT);     /* 0.2 s empujando justo antes */
        e.enlace_autorizado = false;
        armado_paso(&a, &e, DT);
        /* R6: con más de 2 s de vuelo el "1 g" sale del vuelo (sin retención); sin barómetro el
         * acelerador es el monótono, que arranca en 0.90 x mín(configurado, piloto) (sin flotar
         * aprendido) y solo baja. */
        float fs_ref0 = a.fs_ref;
        float u = armado_paso(&a, &e, DT);
        REVISA(a.estado == VUELO_FAILSAFE && fabsf(fs_ref0 - 0.70f) < 0.04f && !a.fs_retencion,
               "failsafe tras 10 s a 0.70 y 0.2 s a 0.95: flotar de referencia %.3f (media del piloto), sin retencion", (double)fs_ref0);
        REVISA(a.fs_sb && fabsf(u - FS_SB_INICIO_PILOTO * fs_ref0) < 0.01f, "sin baro arranca en %.2f x ese flotar (%.3f)",
               (double)FS_SB_INICIO_PILOTO, (double)u);
        float previo = u; int sube = 0;
        for (int i = 0; i < 20000; i++) { float u2 = armado_paso(&a, &e, DT); if (!a.fs_sonda && u2 > previo + 1e-6f) sube = 1; if (!a.fs_sonda) previo = u2; }
        REVISA(!sube && previo < u, "sin baro el acelerador nunca sube (fuera de la sonda): %.3f -> %.3f en 20 s", (double)u, (double)previo);
    }
    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO OK", fallos);
    return fallos ? 1 : 0;
}
