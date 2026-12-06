/* test_failsafe_r5.c — auditoría R5 del firmware (R5F-01..05), portado del arnés del auditor
 * (scratchpad r5fw/prueba_fs_r5.c) + casos de la corrección. armado.c REAL; física vertical 1D: en
 * ARMADO el piloto vuela inclinado/subiendo/bajando (la vertical vale 1 g salvo maniobras), al
 * perder el enlace el dron se nivela (empuje lineal), arrastre cuadrático relativo al aire, suelo
 * duro o blando, baro a 10 Hz y LiDAR opcional. La entrada acel_g es la VERTICAL (R4F-01). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "armado.h"
#define DT 0.001f
#define PI_F 3.14159265f
static int fallos;
/* R6: sin barómetro el acelerador es monótono no creciente (armado.h, FS_SB_*): toque más duro,
 * acotado por la velocidad terminal en el piso de la bajada (0.80 x 0.90 del flotar; ~7.4 m/s con el
 * arrastre de 0.05 de este arnés). Un dron 15 % más pesado que el configurado, sin flotar aprendido,
 * cae más rápido (el piso queda en 0.62 de su flotar real: ~8.7 m/s de terminal). */
#define SB_TOQUE_MAX 7.5f
#define SB_TOQUE_PESADO 9.0f
#define REVISA(c, ...) do { if (c) printf("ok    "); else { printf("FALLA "); fallos++; } printf(__VA_ARGS__); printf("\n"); } while (0)
static uint32_t semilla = 4242u;
static float ruido(float a) { semilla = semilla * 1103515245u + 12345u; return a * (2.0f * (float)((semilla >> 8) & 0xFFFF) / 65535.0f - 1.0f); }

typedef struct {
    float u_h;          /* acelerador real de flotar (configurado 0.844) */
    float cab;          /* inclinación del crucero (el piloto lleva u_h / cos) */
    float vz0;          /* velocidad vertical en el crucero */
    float u_piloto;     /* > 0: acelerador del piloto (si no, u_h / cos(cab)) */
    float h0;           /* altura al perder el enlace */
    int baro, lidar;
    float vib_z;        /* g de vibración vertical (86 Hz) */
    float suelo_suave;  /* s: el apoyo sube la vertical a 1 g en este tiempo (sin golpe) */
    float t_max;
    float t_crucero;    /* s de vuelo antes de perder el enlace (0.001 = vuelo corto) */
    float pulso_g;      /* aceleración vertical extra (g) 1 s, terminando pulso_antes_s antes de perder el enlace */
    float pulso_antes_s;
    float rancio_s;     /* s con las palancas viejas (ms_sin_control crece) antes del FAILSAFE */
    float rancio_g;     /* aceleración vertical extra en ese tramo (se nivela y acelera de verdad) */
    float beta;         /* error de escala del acelerómetro EN VUELO (apoyado lee bien) */
    float w_sube, t_w0, w_dur;   /* corriente vertical (m/s) durante el failsafe */
} esc_t;
typedef struct { float h_max, h_fs, v_toque, t_toque, t_des, h_des, ref_aire, acel_ref, fs_ref; int desarmo; char motivo[48]; } res_t;

static esc_t def(void)
{
    esc_t s;
    memset(&s, 0, sizeof s);
    s.u_h = 0.844f; s.h0 = 30.0f; s.t_max = 300.0f; s.t_crucero = 6.0f;
    return s;
}

static res_t correr(const esc_t *s)
{
    armado_t a; armado_iniciar(&a);
    ajustes_armado_t c; armado_ajustes_defecto(&c); c.acelerador_flotar = 0.844f; armado_configurar(&a, &c);
    entradas_armado_t e; memset(&e, 0, sizeof(e));
    e.imu_lista = true; e.enlace_autorizado = true; e.v_celda = -1.0f; e.acel_valida = true; e.acel_g = 1.0f; e.giro_dps = 1.0f;
    armado_pedir_armar(&a, &e);
    for (int i = 0; i < 1000; i++) { e.acel_g = 1.0f + ruido(0.01f); armado_paso(&a, &e, DT); }
    const float u_p = s->u_piloto > 0 ? s->u_piloto : s->u_h / cosf(s->cab * PI_F / 180.0f);
    const int n_cru = (int)(s->t_crucero * 1000.0f), n_ran = (int)(s->rancio_s * 1000.0f);
    float h = s->h0 - s->vz0 * s->t_crucero, v = s->vz0, baro = h, suma = 0;
    int nb = 0;
    res_t r; memset(&r, 0, sizeof(r)); r.t_toque = -1;
    /* ARMADO: crucero (vertical 1 g, salvo el pulso) y el tramo con palancas viejas */
    for (int i = 0; i < n_cru + n_ran; i++) {
        float extra = 0.0f;
        float t_fin = (float)(n_cru - i) * DT;   /* s que faltan para perder el enlace */
        if (i < n_cru && s->pulso_g != 0.0f && t_fin > s->pulso_antes_s && t_fin <= s->pulso_antes_s + 1.0f) extra = s->pulso_g;
        if (i >= n_cru) { extra = s->rancio_g; e.ms_sin_control = (uint32_t)(i - n_cru + 1); }
        v += 9.81f * extra * DT;
        e.acelerador = u_p;
        e.acel_g = (1.0f + extra) * (1.0f + s->beta) + ruido(0.01f) + s->vib_z * sinf(2 * PI_F * 86.0f * (float)i * DT);
        h += v * DT; suma += h; nb++; if (nb == 100) { baro = suma / 100; suma = 0; nb = 0; }
        e.baro_valido = s->baro; e.altura_m = baro + ruido(0.05f);
        e.lidar_valido = s->lidar && h >= 0.10f && h < 12.0f; e.suelo_m = h;
        armado_paso(&a, &e, DT);
    }
    r.ref_aire = a.ref_aire;
    e.enlace_autorizado = false;
    r.h_max = r.h_fs = h;
    float acel = u_p, t_contacto = 0;
    int toco = 0;
    for (int ms = 1; ms <= (int)(s->t_max * 1000); ms++) {
        float t = (float)ms * DT;
        float w = (t >= s->t_w0 && t < s->t_w0 + s->w_dur) ? s->w_sube : 0.0f;
        float vrel = v - w;
        float acc = 9.81f * (acel / s->u_h - 1.0f) - 0.05f * vrel * fabsf(vrel);
        if (!toco) { v += acc * DT; h += v * DT; }
        float f = (acc + 9.81f) / 9.81f;
        if (h <= 0 && !toco) { toco = 1; r.v_toque = -v; r.t_toque = t; h = 0; v = 0; t_contacto = 0; }
        if (toco) {
            if (acc > 0.05f) { toco = 0; v = 0.01f; }
            else { t_contacto += DT; float k = s->suelo_suave > 0 ? fminf(1.0f, t_contacto / s->suelo_suave) : 1.0f; f = f + (1.0f - f) * k; }
        }
        if (h > r.h_max) r.h_max = h;
        float esc = toco ? 1.0f : 1.0f + s->beta;
        e.acel_g = f * esc + ruido(0.01f) + s->vib_z * (acel / s->u_h) * sinf(2 * PI_F * 86.0f * t);
        suma += h; nb++; if (nb == 100) { baro = suma / 100; suma = 0; nb = 0; }
        e.baro_valido = s->baro; e.altura_m = baro + ruido(0.05f);
        e.lidar_valido = s->lidar && h >= 0.10f && h < 12.0f; e.suelo_m = h;
        acel = armado_paso(&a, &e, DT);
        if (a.fs_acel_ref > 0) r.acel_ref = a.fs_acel_ref;
        r.fs_ref = a.fs_ref;
        if (a.estado != VUELO_FAILSAFE) { r.desarmo = 1; r.t_des = t; r.h_des = h; snprintf(r.motivo, sizeof(r.motivo), "%s", a.motivo); break; }
        e.acelerador = acel;
    }
    if (!r.desarmo) snprintf(r.motivo, sizeof(r.motivo), "SIGUE EN FAILSAFE");
    return r;
}

static int en_tierra(const res_t *r, float seg) { return r->desarmo && r->h_des < 0.1f && r->t_toque >= 0 && r->t_des - r->t_toque < seg; }

int main(void)
{
    const float cabs[] = {10, 20, 30};
    printf("== R5F-01: sin baro, crucero inclinado: el flotar sale de la retencion ya nivelado ==\n");
    for (int i = 0; i < 3; i++) {
        esc_t s = def(); s.cab = cabs[i];
        res_t r = correr(&s);
        REVISA(r.h_max < s.h0 + 10 && en_tierra(&r, 20) && r.v_toque < SB_TOQUE_MAX && fabsf(r.fs_ref / s.u_h - 1.0f) < 0.03f,
               "crucero %.0f grados: h_max %.1f, fs_ref/flotar %.3f, toca %.2f m/s, '%s'", (double)cabs[i], (double)r.h_max,
               (double)(r.fs_ref / s.u_h), (double)r.v_toque, r.motivo);
    }
    printf("== R5F-01: sin baro, subia a 3 m/s (6 %% sobre flotar): el arrastre no pasa por peso ==\n");
    { esc_t s = def(); s.vz0 = 3.0f; s.u_piloto = 0.844f * 1.06f; res_t r = correr(&s);
      REVISA(r.h_max < s.h0 + 10 && en_tierra(&r, 20), "subiendo: h_max %.1f (entra a %.1f), '%s'", (double)r.h_max, (double)s.h0, r.motivo); }
    printf("== R5F-01: sin baro, dron mas pesado / liviano que el configurado ==\n");
    const float urs[] = {0.97f, 0.60f};
    for (int i = 0; i < 2; i++) {
        esc_t s = def(); s.u_h = urs[i];
        res_t r = correr(&s);
        REVISA(r.h_max < s.h0 + 1 && en_tierra(&r, 20) && r.v_toque < (urs[i] > 0.9f ? SB_TOQUE_PESADO : SB_TOQUE_MAX), "flota real %.2f: fs_ref %.3f, h_max %.1f, toca %.2f m/s, '%s'",
               (double)urs[i], (double)r.fs_ref, (double)r.h_max, (double)r.v_toque, r.motivo);
    }
    printf("== R5F-01: sin baro, error de escala de +-3 %% que aparece en vuelo ==\n");
    /* El 1 g del vuelo lo absorbe a medida que vz_f (fuga de 30 s) deja de rampar: con 60 s de
     * vuelo casi todo; con 20 s, la mitad (baja más rápido, pero baja y desarma en tierra). */
    const float betas[] = {0.03f, -0.03f};
    for (int i = 0; i < 2; i++) {
        esc_t s = def(); s.beta = betas[i]; s.t_crucero = 60.0f; s.h0 = 40.0f; res_t r = correr(&s);
        REVISA(r.h_max < s.h0 + 5 && en_tierra(&r, 20) && r.v_toque < SB_TOQUE_MAX, "beta %+.0f %%, 60 s de vuelo: ref_aire %.3f, h_max %.1f, toca %.2f m/s, '%s'",
               (double)(betas[i] * 100), (double)r.ref_aire, (double)r.h_max, (double)r.v_toque, r.motivo);
        s.t_crucero = 20.0f; r = correr(&s);
        REVISA(r.h_max < s.h0 + 5 && en_tierra(&r, 20) && r.v_toque < SB_TOQUE_MAX, "beta %+.0f %%, 20 s de vuelo: ref_aire %.3f, h_max %.1f, toca %.2f m/s, '%s'",
               (double)(betas[i] * 100), (double)r.ref_aire, (double)r.h_max, (double)r.v_toque, r.motivo);
    }
    printf("== R5F-01/05: el 1 g del vuelo no absorbe una maniobra ni el tramo con palancas viejas ==\n");
    { esc_t s = def(); s.pulso_g = 0.30f; s.pulso_antes_s = 1.0f; res_t r = correr(&s);
      REVISA(fabsf(r.ref_aire - 1.0f) < 0.015f, "aceleraba 0.3 g 1 s (2 s antes): ref_aire %.3f", (double)r.ref_aire); }
    { esc_t s = def(); s.rancio_s = 0.8f; s.rancio_g = 0.15f; res_t r = correr(&s);
      REVISA(fabsf(r.ref_aire - 1.0f) < 0.01f && r.h_max < s.h0 + 10 && en_tierra(&r, 20),
             "0.8 s nivelandose a +0.15 g con palancas viejas: ref_aire %.3f, h_max %.1f (entra a %.1f), '%s'", (double)r.ref_aire,
             (double)r.h_max, (double)r.h_fs, r.motivo); }
    printf("== R5F-01: sin baro, corriente ascendente de 14 m/s 6 s: casi sin empuje mientras sube ==\n");
    { esc_t s = def(); s.h0 = 40.0f; s.w_sube = 14.0f; s.t_w0 = 8.0f; s.w_dur = 6.0f; res_t r = correr(&s);
      REVISA(r.h_max < s.h0 + 10 && !(r.desarmo && r.h_des > 0.1f), "corriente 14 m/s: h_max %.1f (entra a %.1f), '%s' h=%.1f",
             (double)r.h_max, (double)s.h0, r.motivo, (double)r.h_des); }
    printf("== R5F-02: con baro, sin LiDAR, apoyo blando tras crucero inclinado ==\n");
    for (int i = 0; i < 3; i++) {
        esc_t s = def(); s.cab = cabs[i]; s.baro = 1; s.suelo_suave = 0.4f; s.h0 = 20.0f;
        res_t r = correr(&s);
        REVISA(en_tierra(&r, 20) && r.v_toque < 1.2f, "crucero %.0f grados: toca %.2f m/s, desarma %.1f s despues '%s'", (double)cabs[i],
               (double)r.v_toque, (double)(r.t_des - r.t_toque), r.motivo);
    }
    printf("== R5F-03: entra flotando a 0.3 m con LiDAR y vibracion: el 1 g no es una muestra ==\n");
    for (int b = 0; b < 2; b++)
        for (int corto = 0; corto < 2; corto++) {
            esc_t s = def(); s.h0 = 0.3f; s.lidar = 1; s.baro = b; s.vib_z = 0.5f; s.t_max = 60.0f;
            if (corto) s.t_crucero = 0.001f;
            res_t r = correr(&s);
            REVISA((r.acel_ref == 0.0f || fabsf(r.acel_ref - 1.0f) < 0.05f) && en_tierra(&r, 10),
                   "%s baro, vuelo %s: acel_ref %.3f, desarma %.1f s tras tocar '%s'", b ? "con" : "sin", corto ? "de 1 ms" : "de 6 s",
                   (double)r.acel_ref, (double)(r.t_des - r.t_toque), r.motivo);
        }
    printf("== R5F-04: con baro, el piloto bajaba a 3 m/s (7 %% bajo flotar): frena sobre el flotar ==\n");
    const float h0s[] = {4, 6, 10};
    for (int i = 0; i < 3; i++) {
        esc_t s = def(); s.baro = 1; s.vz0 = -3.0f; s.u_piloto = 0.844f * 0.93f; s.h0 = h0s[i]; s.t_max = 120.0f;
        res_t r = correr(&s);
        REVISA(r.v_toque < 1.2f && en_tierra(&r, 20), "desde %.0f m: toca a %.2f m/s, '%s'", (double)h0s[i], (double)r.v_toque, r.motivo);
    }
    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO OK", fallos);
    return fallos ? 1 : 0;
}
