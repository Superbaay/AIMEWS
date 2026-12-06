/* test_failsafe_r7.c — auditoría R7 del firmware (R7F-01, 03, 04, 05). armado.c REAL; misma física
 * vertical 1D que test_failsafe_r6.c, con barómetro que muere, se CONGELA con 1 mm de ruido o falla un
 * rato y vuelve, y LiDAR opcional.
 *   - R7F-01: un baro congelado con ruido mínimo se detecta (rango de 2 s < 4 mm) -> bajada fija.
 *   - R7F-03: sin flotar aprendido, liviano y subiendo: no sube más de 10 m.
 *   - R7F-04: sin baro, con LiDAR, se frena con la velocidad del LiDAR cerca del suelo.
 *   - R7F-05: una falla corta del baro (< 1.5 s) en un failsafe con baro no lo deja en bajada fija. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "armado.h"
#define DT 0.001f
#define G 9.81f
static int fallos;
#define REVISA(c, ...) do { if (c) printf("ok    "); else { printf("FALLA "); fallos++; } printf(__VA_ARGS__); printf("\n"); } while (0)
static uint32_t semilla = 777u;
static float ruido(float a) { semilla = semilla * 1103515245u + 12345u; return a * (2.0f * (float)((semilla >> 8) & 0xFFFF) / 65535.0f - 1.0f); }

typedef struct {
    float u_h;          /* flotar real (configurado 0.844) */
    float h0, t_flota;  /* altura de vuelo y segundos flotando ahí (aprende el flotar) */
    float vz_man, t_man;/* el piloto sube/baja a vz_man los últimos t_man s */
    float baro_falla_s; /* s respecto de la pérdida del enlace en que el baro deja de dar dato (-1e9: nunca) */
    int baro_modo;      /* 0 muere (sin dato), 1 se congela con +-1 mm de ruido */
    float baro_vuelve_s;/* > baro_falla_s: vuelve (0 = no) */
    int lidar;
    float t_max;
} esc_t;
typedef struct {
    float h_fs, h_max, v_toque, t_toque, h_des, u0, aprendido, u_sube_max, v_toque1;
    int desarmo, sb; char motivo[48];
} res_t;

static esc_t def(void) { esc_t s; memset(&s, 0, sizeof s); s.u_h = 0.844f; s.h0 = 30.0f; s.t_flota = 10.0f; s.baro_falla_s = 0.0f; s.t_max = 300.0f; return s; }

/* baro de este escenario en el instante t_rel (respecto de la pérdida del enlace) */
static float baro_cong;
static void poner_baro(const esc_t *s, entradas_armado_t *e, float t_rel, float baro)
{
    bool falla = t_rel >= s->baro_falla_s && !(s->baro_vuelve_s > s->baro_falla_s && t_rel >= s->baro_vuelve_s);
    if (!falla) { e->baro_valido = true; e->altura_m = baro + ruido(0.05f); baro_cong = baro; return; }
    if (s->baro_modo == 1) { e->baro_valido = true; e->altura_m = baro_cong + ruido(0.001f); return; }
    e->baro_valido = false;
}

static res_t correr(const esc_t *s)
{
    armado_t a; armado_iniciar(&a);
    ajustes_armado_t c; armado_ajustes_defecto(&c); c.acelerador_flotar = 0.844f; armado_configurar(&a, &c);
    entradas_armado_t e; memset(&e, 0, sizeof(e));
    e.imu_lista = true; e.enlace_autorizado = true; e.v_celda = -1.0f; e.acel_valida = true; e.acel_g = 1.0f; e.giro_dps = 1.0f;
    e.baro_valido = true; e.altura_m = 0.0f;
    armado_pedir_armar(&a, &e);
    for (int i = 0; i < 1000; i++) { e.acel_g = 1.0f + ruido(0.01f); e.altura_m = ruido(0.05f); armado_paso(&a, &e, DT); }
    float h = 0, v = 0, baro = 0, suma = 0; int nb = 0;
    /* ARMADO: perfil de velocidad impuesto (sube a 2 m/s, flota, maniobra), el acelerador lo sostiene */
    const float t_sube = s->h0 / 2.0f, t_total = 1.0f + t_sube + s->t_flota + s->t_man;
    const int n = (int)(t_total * 1000.0f);
    for (int i = 0; i < n; i++) {
        float t = (float)i * DT;
        float v_obj = t < 1.0f ? 0.0f : (t < 1.0f + t_sube ? 2.0f : (t < 1.0f + t_sube + s->t_flota ? 0.0f : s->vz_man));
        float dv = (v_obj - v) * 0.01f;             /* llega en ~0.1 s */
        v += dv; h += v * DT; if (h < 0) h = 0;
        float f = 1.0f + dv / (G * DT);
        float u = s->u_h * (f + 0.05f * v * fabsf(v) / G);
        e.acelerador = t < 1.0f ? 0.5f : u;          /* (en el suelo el primer segundo, acelerador 0.5) */
        e.acel_g = (t < 1.0f ? 1.0f : f) + ruido(0.01f);
        suma += h; nb++; if (nb == 100) { baro = suma / 100; suma = 0; nb = 0; }
        float t_rel = t - t_total;                  /* < 0: antes de perder el enlace */
        poner_baro(s, &e, t_rel, baro);
        e.lidar_valido = s->lidar && h >= 0.10f && h < 12.0f; e.suelo_m = h;
        armado_paso(&a, &e, DT);
    }
    res_t r; memset(&r, 0, sizeof(r)); r.t_toque = -1; r.u0 = -1;
    r.aprendido = a.t_flotar_s >= FS_FLOTAR_MIN_S ? a.flotar_aprendido : 0.0f;
    e.enlace_autorizado = false;
    r.h_max = r.h_fs = h;
    float acel = e.acelerador, u_prev = -1;
    int toco = 0, golpe = 0; float vt = 0;
    for (int ms = 1; ms <= (int)(s->t_max * 1000); ms++) {
        float t = (float)ms * DT;
        float acc = G * (acel / s->u_h - 1.0f) - 0.05f * v * fabsf(v);
        if (!toco || acc > 0.0f) { v += acc * DT; h += v * DT; }
        float f = (acc + G) / G;
        if (h <= 0) { if (!toco) { toco = 1; r.v_toque = -v; r.t_toque = t; vt = -v; golpe = 20; if (r.v_toque1 <= 0.0f) r.v_toque1 = -v; } h = 0; v = 0; f = 1.0f; }
        else if (toco && h > 0.02f) toco = 0;
        if (toco && acc <= 0.0f) { h = 0.0f; v = 0.0f; f = 1.0f; }   /* apoyado: el suelo lo sostiene */
        if (golpe > 0) { f = 1.0f + vt / (G * 0.02f); golpe--; }
        if (h > r.h_max) r.h_max = h;
        e.acel_g = f + ruido(0.01f);
        suma += h; nb++; if (nb == 100) { baro = suma / 100; suma = 0; nb = 0; }
        poner_baro(s, &e, t, baro);
        e.lidar_valido = s->lidar && h >= 0.10f && h < 12.0f; e.suelo_m = h;
        acel = armado_paso(&a, &e, DT);
        if (a.estado != VUELO_FAILSAFE) { r.desarmo = 1; r.h_des = h; snprintf(r.motivo, sizeof r.motivo, "%s", a.motivo); break; }
        if (a.fs_sb) {
            if (!r.sb) { r.sb = 1; r.u0 = a.fs_sb_u0; }
            /* monótono: el plan (fs_sb_u) nunca sube y el acelerador nunca pasa del plan (la sonda
             * baja y vuelve, como mucho, a él) */
            if (u_prev >= 0 && a.fs_sb_u - u_prev > r.u_sube_max) r.u_sube_max = a.fs_sb_u - u_prev;
            u_prev = a.fs_sb_u;
            if (acel > a.fs_sb_u + 1e-6f && acel - a.fs_sb_u > r.u_sube_max) r.u_sube_max = acel - a.fs_sb_u;
        }
        e.acelerador = acel;
    }
    if (!r.desarmo) snprintf(r.motivo, sizeof r.motivo, "SIGUE EN FAILSAFE");
    return r;
}

static int en_tierra(const res_t *r) { return r->desarmo && r->h_des < 0.1f; }

int main(void)
{
    printf("== R7F-01: vigia del baro (rango de 2 s) ==\n");
    {
        baro_vigia_t b; baro_vigia_iniciar(&b);
        int q1 = 0, q2 = 0;
        for (int i = 0; i < 3000; i++) q1 = baro_vigia_paso(&b, true, 12.0f + ruido(0.001f), DT);
        baro_vigia_iniciar(&b);
        for (int i = 0; i < 3000; i++) q2 = baro_vigia_paso(&b, true, 12.0f + ruido(0.02f), DT);
        REVISA(q1 && !q2, "+-1 mm en 3 s: congelado (%d); +-2 cm: sano (%d)", q1, q2);
    }
    printf("== R7F-01: el baro se congela con 1 mm de ruido en vuelo -> bajada fija ==\n");
    {
        esc_t s = def(); s.baro_falla_s = -8.0f; s.baro_modo = 1; res_t r = correr(&s);
        REVISA(r.sb && r.h_max < r.h_fs + 1.0f && en_tierra(&r) && r.u_sube_max < 1e-4f,
               "congelado 8 s antes de perder el enlace: bajada fija (%d), h_max %.1f/%.1f, toca %.2f m/s '%s'", r.sb, (double)r.h_max,
               (double)r.h_fs, (double)r.v_toque1, r.motivo);
    }
    printf("== R7F-05: falla corta del baro en un failsafe con baro ==\n");
    {
        esc_t s = def(); s.h0 = 60.0f; s.baro_falla_s = 3.0f; s.baro_vuelve_s = 3.4f; res_t r = correr(&s);
        REVISA(!r.sb && en_tierra(&r) && r.v_toque1 < 1.2f, "0.4 s sin baro a los 3 s: sigue con baro (bajada fija %d), toca %.2f m/s '%s'",
               r.sb, (double)r.v_toque1, r.motivo);
        s.baro_vuelve_s = 6.0f; r = correr(&s);
        REVISA(r.sb && en_tierra(&r), "3 s sin baro: bajada fija (%d), toca %.2f m/s '%s'", r.sb, (double)r.v_toque1, r.motivo);
    }
    printf("== R7F-04: baro muerto, LiDAR: frena con la velocidad del LiDAR ==\n");
    {
        esc_t s = def(); s.h0 = 40.0f; res_t sin = correr(&s);
        s.lidar = 1; res_t con = correr(&s);
        REVISA(con.sb && con.v_toque1 < 2.0f && con.v_toque1 < sin.v_toque1 && con.h_max < con.h_fs + 1.0f && en_tierra(&con),
               "primer toque %.2f m/s con LiDAR (sin LiDAR %.2f), h_max %.1f/%.1f '%s'", (double)con.v_toque1, (double)sin.v_toque1,
               (double)con.h_max, (double)con.h_fs, con.motivo);
    }
    printf("== R7F-03: sin flotar aprendido, liviano y subiendo al perder el baro ==\n");
    {
        esc_t s = def(); s.u_h = 0.76f; s.t_flota = 0.0f; s.vz_man = 3.0f; s.t_man = 6.0f; s.baro_falla_s = 0.0f; res_t r = correr(&s);
        REVISA(r.sb && r.h_max < r.h_fs + 10.0f && en_tierra(&r), "flota 0.76, subia 3 m/s: u0 %.3f, h_max %.1f (entra a %.1f), toca %.2f m/s '%s'",
               (double)r.u0, (double)r.h_max, (double)r.h_fs, (double)r.v_toque1, r.motivo);
    }
    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO OK", fallos);
    return fallos ? 1 : 0;
}
