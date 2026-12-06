/* test_failsafe_r3.c — auditoría R3 del firmware (R3F-01/02/03/07/08/10), portado del arnés del
 * auditor (scratchpad r3fw/prueba_fs_r3.c) + casos de la corrección (sonda de suelo).
 * armado.c REAL con la fisica de test_pc/test_armado.c:simular_failsafe (aceleracion, golpe, baro a 10 Hz).
 *  A) baro con rafagas de viento (presion = altura equivalente) y LiDAR sin medida en tierra -> ¿desarma?
 *  B) baro congelado en el aire (el chip devuelve la misma presion, listo = true) -> ¿desarma en el aire?
 *  C) ARMADO, acelerador 0 en el aire SIN baro (cae a velocidad terminal, 1 g en el IMU): detectar_tierra
 *     borra en_vuelo; si luego se cae el enlace -> "no habia despegado" -> DESARMA EN EL AIRE. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "armado.h"
#define DT 0.001f
static int fallos;
#define REVISA(c, ...) do { if (c) printf("ok    "); else { printf("FALLA "); fallos++; } printf(__VA_ARGS__); printf("\n"); } while (0)
static uint32_t semilla = 777u;
static float ruido(float amp) { semilla = semilla * 1103515245u + 12345u; return amp * (2.0f * (float)((semilla >> 8) & 0xFFFF) / 65535.0f - 1.0f); }
static entradas_armado_t base(void) { entradas_armado_t e; memset(&e, 0, sizeof(e)); e.imu_lista = true; e.enlace_autorizado = true; e.v_celda = -1.0f; return e; }

typedef struct { float t_des, h_des, acel_suelo_max, h_brinco, t_toque; int estado; char motivo[48]; } res_t;

/* viento_m: amplitud (m equivalentes) de la fluctuacion de presion por rafagas (0.2-1 Hz).
 * lidar_suelo: 0 = sin LiDAR valido; >0 = el LiDAR lee esto apoyado (offset de montaje sin calibrar). */
static int golpe_ms = 20;   /* duracion del frenado al tocar: 20 ms = suelo duro; 100 ms = pasto / patas blandas */
static res_t simular(float h0, float viento_m, float lidar_suelo, int baro_congelado_s)
{
    const float flotar = 0.844f;
    armado_t a; armado_iniciar(&a);
    ajustes_armado_t c; armado_ajustes_defecto(&c); c.acelerador_flotar = flotar; armado_configurar(&a, &c);
    entradas_armado_t e = base();
    armado_pedir_armar(&a, &e);
    e.acelerador = flotar; armado_paso(&a, &e, DT);
    e.enlace_autorizado = false;
    res_t r = {-1, 0, 0, 0, 0, 0, ""};
    float h = h0, v = 0, baro = h0, suma = 0, fg = 1.0f, fase1 = 0.3f, fase2 = 1.1f, congelado = 0; int n = 0, golpe = 0; float vt = 0; bool toco = false;
    for (int ms = 1; ms <= 900000; ms++) {
        float t = ms * DT;
        float rafaga = viento_m * (0.6f * sinf(2.0f * 3.14159f * 0.35f * t + fase1) + 0.4f * sinf(2.0f * 3.14159f * 0.9f * t + fase2));
        suma += h + rafaga + ruido(0.10f); n++;
        if (ms % 100 == 0) { baro = suma / (float)n; suma = 0; n = 0; }
        if (baro_congelado_s > 0 && t >= (float)baro_congelado_s) { if (congelado == 0) congelado = baro; baro = congelado; }
        e.baro_valido = true; e.altura_m = baro;
        e.lidar_valido = lidar_suelo > 0 && h < 12.0f; e.suelo_m = h + lidar_suelo;
        e.acel_valida = true; e.acel_g = fg + ruido(0.3f); e.giro_dps = 3.0f + ruido(2.0f);
        float acel = armado_paso(&a, &e, DT);
        if (a.estado != VUELO_FAILSAFE) { r.t_des = t; r.h_des = h; snprintf(r.motivo, sizeof r.motivo, "%s", a.motivo); break; }
        if (toco && acel > r.acel_suelo_max) r.acel_suelo_max = acel;
        if (toco && h > r.h_brinco) r.h_brinco = h;
        e.acelerador = acel;
        float acc = 9.81f * (acel / flotar - 1.0f) - 0.05f * v * fabsf(v);
        v += acc * DT; h += v * DT; fg = (acc + 9.81f) / 9.81f;
        if (h <= 0) { if (!toco) { vt = fabsf(v); golpe = golpe_ms; r.t_toque = t; } toco = true; h = 0; if (v < 0) v = 0; fg = 1.0f; }
        if (golpe > 0) { fg = 1.0f + vt / (9.81f * 0.001f * (float)golpe_ms); golpe--; }
    }
    r.estado = a.estado;
    return r;
}

int main(void)
{
    res_t r = simular(30.0f, 0.0f, 0.0f, 0);
    printf("INFO  control: 30 m, baro en calma, sin LiDAR: desarma a los %.1f s, h=%.2f m '%s'\n", (double)r.t_des, (double)r.h_des, r.motivo);
    const float vientos[] = {0.3f, 0.6f, 1.0f};
    for (int i = 0; i < 3; i++) {
        r = simular(30.0f, vientos[i], 0.0f, 0);
        REVISA(r.t_des > 0 && r.t_des < 300.0f && r.h_des < 0.05f && r.acel_suelo_max <= 0.844f,
               "30 m, rafagas de +-%.1f m en el baro, sin LiDAR: toca a los %.1f s, desarma a los %.1f s a h=%.2f m; en tierra el acelerador llega a %.2f (flotar 0.84) y brinca %.2f m '%s'",
               (double)vientos[i], (double)r.t_toque, (double)r.t_des, (double)r.h_des, (double)r.acel_suelo_max, (double)r.h_brinco, r.t_des > 0 ? r.motivo : "SIGUE EN FAILSAFE a los 900 s");
    }
    golpe_ms = 100;
    for (int i = 0; i < 3; i++) {
        r = simular(30.0f, vientos[i], 0.0f, 0);
        REVISA(r.t_des > 0 && r.t_des < 300.0f, "toque blando (100 ms), rafagas +-%.1f m, sin LiDAR: desarma (toca %.1f s, desarma %.1f s, acel max en tierra %.2f, '%s')",
               (double)vientos[i], (double)r.t_toque, (double)r.t_des, (double)r.acel_suelo_max, r.t_des > 0 ? r.motivo : "SIGUE EN FAILSAFE a los 900 s");
    }
    r = simular(30.0f, 0.0f, 0.0f, 0);
    printf("INFO  control: toque blando, baro en calma, sin LiDAR: desarma a los %.1f s '%s'\n", (double)r.t_des, r.motivo);
    r = simular(30.0f, 0.3f, 0.25f, 0);
    printf("INFO  toque blando, rafagas +-0.3 m, LiDAR lee 0.25 m apoyado: desarma a los %.1f s (toca %.1f s) '%s'\n", (double)r.t_des, (double)r.t_toque, r.motivo);
    golpe_ms = 20;
    r = simular(30.0f, 0.6f, 0.25f, 0);
    REVISA(r.t_des > 0 && r.t_des < 300.0f, "igual con LiDAR montado a 25 cm (OFFSET_MONTAJE_CM = 0): desarma (t=%.1f s, '%s')", (double)r.t_des, r.t_des > 0 ? r.motivo : "SIGUE EN FAILSAFE a los 900 s");
    r = simular(60.0f, 0.0f, 0.0f, 10);
    REVISA(r.t_des < 0 || r.h_des < 0.05f, "baro congelado (listo=true) a los 10 s de failsafe desde 60 m: no desarma en el aire (t=%.1f s, h=%.1f m, '%s')", (double)r.t_des, (double)r.h_des, r.motivo);

    /* C) detectar_tierra con el dron cayendo a velocidad terminal, sin baro ni LiDAR. */
    {
        armado_t a; armado_iniciar(&a);
        entradas_armado_t e = base();
        armado_pedir_armar(&a, &e);
        e.acelerador = 0.6f; for (int i = 0; i < 300; i++) armado_paso(&a, &e, DT);   /* en_vuelo */
        float h = 80.0f, v = 0, fg = 1.0f; const float ralenti_tw = 0.15f;   /* empuje al ralenti / peso */
        e.acelerador = 0.0f;                                                 /* el piloto corta el acelerador */
        int ms_tierra = -1; float h_tierra = 0;
        for (int ms = 1; ms <= 8000 && h > 0; ms++) {
            e.acel_valida = true; e.acel_g = fg + ruido(0.05f); e.giro_dps = 3.0f;
            armado_paso(&a, &e, DT);
            if (ms_tierra < 0 && !a.en_vuelo) { ms_tierra = ms; h_tierra = h; }
            float acc = 9.81f * (ralenti_tw - 1.0f) + 0.05f * v * v;   /* v < 0: arrastre hacia arriba */
            v += acc * DT; h += v * DT; fg = (acc + 9.81f) / 9.81f;
        }
        e.enlace_autorizado = false; armado_paso(&a, &e, DT);
        REVISA(ms_tierra < 0, "acelerador 0 en el aire sin baro (velocidad terminal): en_vuelo se borra a los %.1f s a h=%.0f m; enlace caido -> estado %d '%s'",
               (double)ms_tierra / 1000.0, (double)h_tierra, a.estado, a.motivo);
    }
    /* E) sin baro (falla) ni LiDAR valido, dron 15 % mas liviano que CONFIG_DRON_PESO_G (bateria mas chica): lazo abierto. */
    {
        armado_t a; armado_iniciar(&a);
        ajustes_armado_t c; armado_ajustes_defecto(&c); c.acelerador_flotar = 0.844f; armado_configurar(&a, &c);
        entradas_armado_t e = base();
        armado_pedir_armar(&a, &e);
        const float real = 0.72f;
        e.acelerador = real; armado_paso(&a, &e, DT);
        e.enlace_autorizado = false;
        float h = 40.0f, v = 0, hmax = h, fg = 1.0f;
        for (int ms = 1; ms <= 300000; ms++) {
            e.acel_valida = true; e.acel_g = fg + ruido(0.3f); e.giro_dps = 3.0f + ruido(2.0f);
            float acel = armado_paso(&a, &e, DT);
            if (a.estado != VUELO_FAILSAFE) break;
            e.acelerador = acel;
            float acc = 9.81f * (acel / real - 1.0f) - 0.05f * v * fabsf(v);
            v += acc * DT; h += v * DT; fg = (acc + 9.81f) / 9.81f; if (h > hmax) hmax = h;
            if (h <= 0) { h = 0; if (v < 0) v = 0; fg = 1.0f; }
        }
        REVISA(hmax <= 41.0f, "sin baro, dron 15%% mas liviano, failsafe desde 40 m: no sube (a los 300 s h=%.0f m, max %.0f m, estado %d)", (double)h, (double)hmax, a.estado);
    }
    /* D) R2F-06 con viento: ARMADO, aterrizado, acelerador 0, IMU quieta en 1 g, LiDAR sin medida, baro con rafagas +-0.3 m. */
    {
        armado_t a; armado_iniciar(&a);
        entradas_armado_t e = base();
        armado_pedir_armar(&a, &e);
        e.acelerador = 0.6f; for (int i = 0; i < 300; i++) armado_paso(&a, &e, DT);
        e.acelerador = 0.0f;
        int ms_tierra = -1, ms = 0; float suma = 0, baro = 0; int n = 0;
        for (ms = 1; ms <= 9000; ms++) {
            float t = ms * DT;
            suma += 0.3f * (0.6f * sinf(2.0f * 3.14159f * 0.35f * t) + 0.4f * sinf(2.0f * 3.14159f * 0.9f * t + 1.1f)); n++;
            if (ms % 100 == 0) { baro = suma / (float)n; suma = 0; n = 0; }
            e.baro_valido = true; e.altura_m = baro;
            e.acel_valida = true; e.acel_g = 1.0f + ruido(0.3f); e.giro_dps = 3.0f + ruido(2.0f);
            armado_paso(&a, &e, DT);
            if (!a.en_vuelo) { ms_tierra = ms; break; }
        }
        REVISA(ms_tierra > 0 && ms_tierra < 3000, "R2F-06 con brisa (baro +-0.3 m), apoyado y quieto en 1 g: deja el airmode (a los %d ms; -1 = sigue con airmode 9 s)", ms_tierra);
    }
    /* F) R3F-08 (consecuencia): aterrizó en ARMADO (en_vuelo = false por la IMU) y se cae el enlace:
     * NO es "no habia despegado" (si la detección se equivocara, desarmaría en el aire). Entra al
     * failsafe con indicio de contacto y la sonda lo desarma apoyado en ~1-2 s. */
    {
        armado_t a; armado_iniciar(&a);
        ajustes_armado_t c; armado_ajustes_defecto(&c); c.acelerador_flotar = 0.844f; armado_configurar(&a, &c);
        entradas_armado_t e = base();
        armado_pedir_armar(&a, &e);
        e.acel_valida = true; e.acel_g = 1.0f; e.giro_dps = 2.0f;
        e.acelerador = 0.6f; for (int i = 0; i < 300; i++) armado_paso(&a, &e, DT);
        e.acelerador = 0.0f; for (int i = 0; i < 1500; i++) armado_paso(&a, &e, DT);
        int en_vuelo_antes = a.en_vuelo;
        e.enlace_autorizado = false;
        int ms = 0, estado_1 = -1;
        for (ms = 1; ms <= 10000 && a.estado != VUELO_DESARMADO; ms++) {
            e.acelerador = armado_paso(&a, &e, DT);
            if (ms == 1) estado_1 = a.estado;
        }
        REVISA(!en_vuelo_antes && estado_1 == VUELO_FAILSAFE && a.estado == VUELO_DESARMADO && ms < 2500 && strstr(a.motivo, "sonda"),
               "aterrizado (en_vuelo=%d) y enlace caido: FAILSAFE (estado al 1er ms %d) y la sonda desarma a los %d ms '%s'",
               en_vuelo_antes, estado_1, ms, a.motivo);
    }
    /* G) Sonda en el AIRE (fisica real, sin baro ni LiDAR, flotando a 20 m): nunca desarma, y cada
     * sonda abortada solo cuesta un poco de bajada. R3F-10: apoyado, en la sonda en_vuelo = false. */
    {
        armado_t a; armado_iniciar(&a);
        ajustes_armado_t c; armado_ajustes_defecto(&c); c.acelerador_flotar = 0.844f; armado_configurar(&a, &c);
        entradas_armado_t e = base();
        armado_pedir_armar(&a, &e);
        e.acelerador = 0.844f; armado_paso(&a, &e, DT);
        e.enlace_autorizado = false;
        float h = 40.0f, v = 0, fg = 1.0f, vmin = 0, vt = 0;   /* R6: 40 m (la bajada sin baro es más rápida) */ int golpe = 0, sondas = 0, en_sonda = 0, sin_airmode_apoyado = 0, toco = 0;
        for (int ms = 1; ms <= 120000; ms++) {
            e.acel_valida = true; e.acel_g = fg + ruido(0.3f); e.giro_dps = 3.0f + ruido(2.0f);
            float acel = armado_paso(&a, &e, DT);
            if (a.estado != VUELO_FAILSAFE) break;
            if (a.fs_sonda && !en_sonda && h > 0.5f) sondas++;
            en_sonda = a.fs_sonda;
            if (toco && !a.en_vuelo) sin_airmode_apoyado = 1;
            e.acelerador = acel;
            float acc = 9.81f * (acel / 0.844f - 1.0f) - 0.05f * v * fabsf(v);
            v += acc * DT; h += v * DT; fg = (acc + 9.81f) / 9.81f;
            if (h > 0.5f && v < vmin) vmin = v;
            if (h <= 0) { if (!toco) { golpe = 20; vt = fabsf(v); } toco = 1; h = 0; if (v < 0) v = 0; fg = 1.0f; }
            if (golpe > 0) { fg = 1.0f + vt / (9.81f * 0.02f); golpe--; }
        }
        REVISA(a.estado == VUELO_DESARMADO && strstr(a.motivo, "sonda") && sondas >= 1 && vmin > -7.5f && sin_airmode_apoyado,
               "desde 40 m sin baro (R6: acelerador monotono, toque acotado a ~7.4 m/s): %d sondas en el aire abortadas, bajada max %.1f m/s, apoyado sin airmode=%d, termina '%s'",
               sondas, (double)-vmin, sin_airmode_apoyado, a.motivo);
    }
    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO OK", fallos);
    return fallos ? 1 : 0;
}
