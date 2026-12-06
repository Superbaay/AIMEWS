/* test_failsafe_r6.c — auditoría R6 del firmware (R6F-01..04, R6F-06). armado.c REAL; física
 * vertical 1D. En ARMADO el dron despega con el barómetro sano, sube a h0, flota t_flota s (aprende
 * el flotar) y, si se pide, el piloto baja/sube los últimos t_man s. Luego se pierde el enlace.
 *   - El barómetro puede fallar ANTES de perder el enlace, justo al perderlo o a mitad del failsafe
 *     (el único caso sin baro desde R6: sin él no se arma en modo vuelo, tarea_vuelo.c).
 *   - Sin baro: acelerador MONÓTONO no creciente (fuera de la sonda), nunca sube sin fin, desarma
 *     en tierra; toque acotado por la terminal en el piso de la bajada.
 *   - Con baro (R6F-06): dron más pesado que el configurado que bajaba: toca a < 1.2 m/s. */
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
    float t_max;
} esc_t;
typedef struct {
    float h_fs, h_max, v_toque, t_toque, h_des, u0, aprendido, u_sube_max;
    int desarmo, sb; char motivo[48];
} res_t;

static esc_t def(void) { esc_t s; memset(&s, 0, sizeof s); s.u_h = 0.844f; s.h0 = 30.0f; s.t_flota = 10.0f; s.baro_falla_s = 0.0f; s.t_max = 300.0f; return s; }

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
        e.baro_valido = t_rel < s->baro_falla_s; e.altura_m = baro + ruido(0.05f);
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
        if (h <= 0) { if (!toco) { toco = 1; r.v_toque = -v; r.t_toque = t; vt = -v; golpe = 20; } h = 0; v = 0; f = 1.0f; }
        else if (toco && h > 0.02f) toco = 0;
        if (toco && acc <= 0.0f) { h = 0.0f; v = 0.0f; f = 1.0f; }   /* apoyado: el suelo lo sostiene */
        if (golpe > 0) { f = 1.0f + vt / (G * 0.02f); golpe--; }
        if (h > r.h_max) r.h_max = h;
        e.acel_g = f + ruido(0.01f);
        suma += h; nb++; if (nb == 100) { baro = suma / 100; suma = 0; nb = 0; }
        e.baro_valido = t < s->baro_falla_s; e.altura_m = baro + ruido(0.05f);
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
    printf("== R6: flotar aprendido con el baro (no en el suelo) ==\n");
    {
        esc_t s = def(); s.baro_falla_s = 1e9f; s.t_max = 1.0f; res_t r = correr(&s);
        REVISA(fabsf(r.aprendido / s.u_h - 1.0f) < 0.03f, "flotar aprendido %.3f (real %.3f; en el suelo tenia 0.5)", (double)r.aprendido, (double)s.u_h);
    }
    printf("== R6F-01..04: el baro falla en el aire: acelerador monotono, nunca sube, desarma en tierra ==\n");
    const float urs[] = {0.844f, 0.70f, 0.97f};
    const float tf[] = {0.0f, -5.0f, 5.0f};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            esc_t s = def(); s.u_h = urs[i]; s.baro_falla_s = tf[j];
            res_t r = correr(&s);
            float u0_esp = FS_SB_INICIO * fminf(0.844f, r.aprendido);
            /* Toque acotado por la terminal en el piso de la bajada (0.80 x 0.95 del flotar: ~6.9 m/s
             * con el arrastre de 0.05); más pesado que el configurado arranca en 0.95 x el configurado. */
            float vmax = urs[i] > 0.9f ? 9.0f : 7.0f;
            REVISA(r.sb && r.u0 <= u0_esp + 0.01f && r.u_sube_max < 1e-4f && r.h_max < r.h_fs + 1.0f && en_tierra(&r) && r.v_toque < vmax,
                   "flota %.2f, baro falla a %+.0f s: u0 %.3f (0.95 x min(cfg, aprendido %.3f)), nunca sube (%.4f), h_max %.1f/%.1f, toca %.2f m/s '%s'",
                   (double)urs[i], (double)tf[j], (double)r.u0, (double)r.aprendido, (double)r.u_sube_max, (double)r.h_max, (double)r.h_fs,
                   (double)r.v_toque, r.motivo);
        }
    printf("== R6: subia a 3 m/s cuando fallo el baro (dron liviano): no sube sin fin ==\n");
    {
        esc_t s = def(); s.u_h = 0.76f; s.vz_man = 3.0f; s.t_man = 5.0f; s.baro_falla_s = 0.0f; res_t r = correr(&s);
        REVISA(r.h_max < r.h_fs + 10.0f && en_tierra(&r), "flota 0.76, subia 3 m/s: h_max %.1f (entra a %.1f), toca %.2f m/s '%s'",
               (double)r.h_max, (double)r.h_fs, (double)r.v_toque, r.motivo);
    }
    printf("== R6F-06: con baro, dron mas pesado que el configurado que bajaba a 3 m/s ==\n");
    const float h0s[] = {10.0f, 40.0f};
    for (int k = 0; k < 2; k++)
        for (int fl = 0; fl < 2; fl++) {
            esc_t s = def(); s.u_h = 0.95f; s.h0 = h0s[k] + 15.0f; s.vz_man = -3.0f; s.t_man = 5.0f; s.t_flota = fl ? 10.0f : 0.0f;
            s.baro_falla_s = 1e9f; s.t_max = 200.0f;
            res_t r = correr(&s);
            REVISA(en_tierra(&r) && r.v_toque < 1.2f && !r.sb, "pesado 0.95, bajaba 3 m/s, failsafe a %.0f m, %s flotar aprendido: toca %.2f m/s '%s'",
                   (double)r.h_fs, fl ? "con" : "sin", (double)r.v_toque, r.motivo);
        }
    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO OK", fallos);
    return fallos ? 1 : 0;
}
