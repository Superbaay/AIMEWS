/*
 * test_armado.c — pruebas en la PC (gcc) de la máquina de estados de main/armado.c.
 *
 * Por qué en la PC: un error en el armado o en el failsafe se descubre aquí en
 * milisegundos; en la placa se descubriría con un motor girando. Cada prueba
 * simula el lazo de 1 kHz llamando armado_paso() con dt = 1 ms.
 *
 *   cmake -S test_pc -B test_pc/build -G Ninja
 *   cmake --build test_pc/build
 *   ctest --test-dir test_pc/build --output-on-failure
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "armado.h"

static int fallos = 0;
static int comprobaciones = 0;

#define COMPROBAR(cond)                                                              \
    do {                                                                             \
        comprobaciones++;                                                            \
        if (!(cond)) {                                                               \
            fallos++;                                                                \
            printf("  FALLO %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
        }                                                                            \
    } while (0)

#define DT 0.001f

/* Entradas de un dron "perfecto": IMU lista, nivelado, palancas llegando, batería bien. */
static entradas_armado_t entradas_ok(void)
{
    entradas_armado_t e;
    memset(&e, 0, sizeof(e));
    e.imu_lista = true;
    e.enlace_autorizado = true;
    e.ms_sin_control = 50;
    e.v_celda = 4.0f;
    return e;
}

/* Arma en el modo dado y comprueba que se aceptó. */
static void armar(armado_t *a, const entradas_armado_t *e)
{
    bool ok = armado_pedir_armar(a, e);
    COMPROBAR(ok);
    COMPROBAR(a->estado == VUELO_ARMADO);
}

/* ------------------------------------------------------------------------- */

static void prueba_no_arma_inclinado(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    e.alabeo = 12.0f;
    COMPROBAR(!armado_pedir_armar(&a, &e));
    COMPROBAR(a.estado == VUELO_DESARMADO);
    COMPROBAR(strcmp(a.motivo, "no nivelado") == 0);

    e.alabeo = 0.0f;
    e.cabeceo = -10.0f;            /* justo en el límite: tampoco (|x| < 10) */
    COMPROBAR(!armado_pedir_armar(&a, &e));

    e.cabeceo = 9.5f;
    COMPROBAR(armado_pedir_armar(&a, &e));
}

static void prueba_no_arma_con_acelerador(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    e.acelerador = 0.1f;
    COMPROBAR(!armado_pedir_armar(&a, &e));
    COMPROBAR(strstr(a.motivo, "acelerador") != NULL);

    e.acelerador = 0.0f;
    e.palanca_potencia = 0.3f;     /* palanca empujada en el último paquete */
    COMPROBAR(!armado_pedir_armar(&a, &e));
    COMPROBAR(strstr(a.motivo, "palanca") != NULL);

    e.palanca_potencia = 0.02f;    /* dentro de la zona muerta: sí */
    COMPROBAR(armado_pedir_armar(&a, &e));
}

static void prueba_no_arma_sin_enlace(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    e.enlace_autorizado = false;
    COMPROBAR(!armado_pedir_armar(&a, &e));
    COMPROBAR(a.estado == VUELO_DESARMADO);

    /* Modo vuelo: con el WS vivo pero sin palancas recientes, tampoco. */
    e.enlace_autorizado = true;
    e.ms_sin_control = CONTROL_VIGENTE_MS;
    COMPROBAR(!armado_pedir_armar(&a, &e));
    COMPROBAR(strstr(a.motivo, "palancas") != NULL);

    /* Modo banco: no exige palancas, pero sí el enlace. */
    COMPROBAR(armado_pedir_modo(&a, MODO_BANCO));
    e.ms_sin_control = 60000;
    e.enlace_autorizado = false;
    COMPROBAR(!armado_pedir_armar(&a, &e));
    e.enlace_autorizado = true;
    COMPROBAR(armado_pedir_armar(&a, &e));
    /* ...y no se desarma al ms siguiente por el silencio de palancas (acelerador 0). */
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_ARMADO);
}

static void prueba_no_arma_imu_ni_bateria(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    e.imu_lista = false;
    COMPROBAR(!armado_pedir_armar(&a, &e));
    e.imu_lista = true;
    e.v_celda = 3.2f;
    COMPROBAR(!armado_pedir_armar(&a, &e));
    COMPROBAR(strstr(a.motivo, "bateria") != NULL);
    e.v_celda = -1.0f;             /* sin medida: no bloquea */
    COMPROBAR(armado_pedir_armar(&a, &e));
}

/* Hallazgo 3 de la revisión: con solo USB el divisor lee ~0 V y tarea_vuelo pasa
 * v_celda = -1 ("sin batería"); así se debe poder armar en banco para 7.1-c/d.
 * (Con 0 V/celda, en cambio, se rechaza: por eso la conversión a -1 es necesaria.) */
static void prueba_banco_solo_usb(void)
{
    armado_t a;
    armado_iniciar(&a);
    COMPROBAR(armado_pedir_modo(&a, MODO_BANCO));
    entradas_armado_t e = entradas_ok();
    e.ms_sin_control = 60000;      /* sin palancas: banco no las exige */
    e.v_celda = 0.0f;
    COMPROBAR(!armado_pedir_armar(&a, &e));
    e.v_celda = -1.0f;
    COMPROBAR(armado_pedir_armar(&a, &e));
}

static void prueba_nivelar_a_los_300_ms(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    e.ms_sin_control = 0;
    armar(&a, &e);
    e.acelerador = 0.5f;

    e.ms_sin_control = 300;
    COMPROBAR(!armado_nivelar(&a, &e));    /* 300 aún vale */
    e.ms_sin_control = 301;
    COMPROBAR(armado_nivelar(&a, &e));
    /* La potencia se mantiene: sigue ARMADO y devuelve el mismo acelerador. */
    float acel = armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_ARMADO);
    COMPROBAR(fabsf(acel - 0.5f) < 1e-6f);
}

static void prueba_failsafe_a_los_1000_ms(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    e.ms_sin_control = 0;
    armar(&a, &e);
    e.acelerador = 0.7f;

    /* Simula el reloj: el último paquete llegó en t = 0 y no llega ninguno más. */
    int paso_failsafe = -1;
    for (int ms = 1; ms <= 1500; ms++) {
        e.ms_sin_control = (uint32_t)ms;
        armado_paso(&a, &e, DT);
        if (a.estado == VUELO_FAILSAFE) {
            paso_failsafe = ms;
            break;
        }
    }
    COMPROBAR(paso_failsafe == (int)CONTROL_PERDIDO_MS + 1);  /* "> 1 s" */
    COMPROBAR(armado_nivelar(&a, &e));
    COMPROBAR(armado_motores_activos(&a));
}

static void prueba_failsafe_por_desconexion(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.6f;
    e.enlace_autorizado = false;   /* evento de desconexión del WS: sin esperar 1 s */
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_FAILSAFE);
    /* Que vuelva el enlace NO saca del failsafe (no hay sorpresas en el aire). */
    e.enlace_autorizado = true;
    e.ms_sin_control = 10;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_FAILSAFE);
}

/* L6-03: sin acelerómetro ni barómetro (lazo abierto), rampa hasta el descenso calculado
 * (factor x flotar) y NUNCA desarma por tiempo (R2F-01). Con acelerómetro, la sonda (R3F-01). */
static void prueba_rampa_y_tope_sin_sensores(void)
{
    armado_t a;
    armado_iniciar(&a);
    ajustes_armado_t c;
    armado_ajustes_defecto(&c);
    c.acelerador_flotar = 0.8f;
    armado_configurar(&a, &c);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.8f;
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    float acel = 0.0f, a_mitad = -1.0f, a_fin_rampa = -1.0f;
    int paso_fin = -1;
    for (int ms = 1; ms <= 200000; ms++) {
        acel = armado_paso(&a, &e, DT);
        e.acelerador = acel;   /* como tarea_vuelo: el acelerador sigue al del failsafe */
        if (ms == 1000) a_mitad = acel;
        if (ms == 2005) a_fin_rampa = acel;
        if (a.estado != VUELO_FAILSAFE) {
            paso_fin = ms;
            break;
        }
    }
    const float descenso = ARMADO_FS_FACTOR_DEFECTO * 0.8f;
    COMPROBAR(fabsf(a_mitad - (0.8f + descenso) / 2.0f) < 2e-3f);
    COMPROBAR(fabsf(a_fin_rampa - descenso) < 1e-4f);
    /* R2F-01: sin barómetro, sin LiDAR y sin señal de contacto NUNCA desarma por tiempo
     * (antes: a los 30 s, aunque siguiera en el aire). */
    COMPROBAR(paso_fin == -1 && a.estado == VUELO_FAILSAFE && fabsf(acel - descenso) < 1e-4f);

    /* Con acelerómetro (R3F-01): un golpe es un indicio -> sonda de suelo: con el acelerador
     * bajando a 0.5 x flotar el acelerómetro sigue en 1 g -> "en tierra (sonda)" en segundos. */
    armado_iniciar(&a);
    armado_configurar(&a, &c);
    e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.8f;
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    e.acel_valida = true;
    e.acel_g = 0.9f;
    e.giro_dps = 2.0f;
    paso_fin = -1;
    for (int ms = 1; ms <= 200000; ms++) {
        if (ms >= 5000 && ms < 5030) e.acel_g = 12.0f;        /* toca el suelo a los 5 s */
        else if (ms >= 5030) e.acel_g = 1.0f;                  /* apoyado */
        e.acelerador = armado_paso(&a, &e, DT);
        if (a.estado != VUELO_FAILSAFE) {
            paso_fin = ms;
            break;
        }
    }
    printf("    sin baro: golpe a los 5 s, desarme a los %d ms\n", paso_fin);
    COMPROBAR(paso_fin > 5000 && paso_fin <= 10000);
    COMPROBAR(strstr(a.motivo, "sonda") != NULL);

    /* Con barómetro que dice que sigue bajando, un golpe (rama) no desarma: la sonda se aborta. */
    armado_iniciar(&a);
    armado_configurar(&a, &c);
    e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.8f;
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    e.acel_valida = true;
    e.giro_dps = 2.0f;
    e.baro_valido = true;
    float h = 80.0f;
    for (int ms = 1; ms <= 20000; ms++) {
        h -= 1.5f * DT;
        e.altura_m = h;
        e.acel_g = (ms >= 3000 && ms < 3030) ? 12.0f : 1.0f;   /* golpe con una rama a 75 m */
        e.acelerador = armado_paso(&a, &e, DT);
    }
    COMPROBAR(a.estado == VUELO_FAILSAFE);
}

/* ---- Simulación física del failsafe (L6-03, R2F-01): dron de masa m, empuje = W * acel / flotar_real ---- */
typedef struct {
    float t_desarme;       /* s desde el failsafe; -1 si no desarmó */
    float h_desarme;       /* altura al desarmar */
    float v_toque;         /* |v| al tocar el suelo (m/s); -1 si no tocó */
    float h_max;
    char motivo[48];
} resultado_fs_t;

static uint32_t semilla = 12345u;
static float ruido(float amp)   /* uniforme en [-amp, amp], determinista */
{
    semilla = semilla * 1103515245u + 12345u;
    return amp * (2.0f * (float)((semilla >> 8) & 0xFFFF) / 65535.0f - 1.0f);
}

static resultado_fs_t simular_failsafe(float flotar_est, float flotar_real, float h0, bool con_baro, bool con_lidar,
                                       bool con_acel)
{
    armado_t a;
    armado_iniciar(&a);
    ajustes_armado_t c;
    armado_ajustes_defecto(&c);
    c.acelerador_flotar = flotar_est;
    armado_configurar(&a, &c);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = flotar_real;          /* el piloto lo tenía flotando */
    armado_paso(&a, &e, DT);
    e.enlace_autorizado = false;         /* se cae el WS */
    resultado_fs_t r = { -1.0f, 0.0f, -1.0f, h0, "" };
    float h = h0, v = 0.0f, baro_publicado = h0, suma = 0.0f, fuerza_g = 1.0f;
    int n_suma = 0, ms_golpe = 0;
    bool toco = false;
    for (int ms = 1; ms <= 400000; ms++) {
        /* barómetro: media de cada 100 ms + ruido de ±5 cm (como tarea_barometro) */
        suma += h;
        n_suma++;
        if (ms % 100 == 0) {
            baro_publicado = suma / (float)n_suma + ruido(0.05f);
            suma = 0.0f;
            n_suma = 0;
        }
        e.baro_valido = con_baro;
        e.altura_m = baro_publicado;
        e.lidar_valido = con_lidar && h < 12.0f;
        e.suelo_m = h + ruido(0.02f);
        if (e.suelo_m < 0.0f) e.suelo_m = 0.0f;
        /* acelerómetro: fuerza específica (1 g apoyado o flotando) + vibración de ±0.3 g */
        e.acel_valida = con_acel;
        e.acel_g = fuerza_g + ruido(0.3f);
        e.giro_dps = 3.0f + ruido(2.0f);
        float acel = armado_paso(&a, &e, DT);
        if (a.estado != VUELO_FAILSAFE) {
            r.t_desarme = (float)ms * DT;
            r.h_desarme = h;
            snprintf(r.motivo, sizeof(r.motivo), "%s", a.motivo);
            break;
        }
        e.acelerador = acel;
        /* física: a = g (T/W - 1) - arrastre */
        float empuje_g = acel / flotar_real;
        float acc = 9.81f * (empuje_g - 1.0f) - 0.05f * v * fabsf(v);
        v += acc * DT;
        h += v * DT;
        fuerza_g = (acc + 9.81f) / 9.81f;
        if (h <= 0.0f) {
            if (!toco) {
                r.v_toque = fabsf(v);
                ms_golpe = 20;   /* el golpe: se frena en ~20 ms */
            }
            toco = true;
            h = 0.0f;
            if (v < 0.0f) v = 0.0f;
            fuerza_g = 1.0f;
        }
        if (ms_golpe > 0) {
            fuerza_g = 1.0f + r.v_toque / (9.81f * 0.02f);
            ms_golpe--;
        }
        if (h > r.h_max) r.h_max = h;
    }
    return r;
}

static void prueba_failsafe_simulado(void)
{
    /* Con las curvas medidas del v1m (común 339 g/motor) y 1144 g: flotar = 0.844. */
    float flotar = armado_flotar_estimado(1144.0f, 339.0f);
    COMPROBAR(fabsf(flotar - 0.8437f) < 1e-3f);
    COMPROBAR(armado_flotar_estimado(1144.0f, 0.0f) < 0.0f);   /* sin curvas ni tabla: desconocido */
    /* Descenso abierto: T/W >= 0.85 (antes 0.40 -> T/W = 0.47, casi caída libre). */
    COMPROBAR(ARMADO_FS_FACTOR_DEFECTO * flotar * 4.0f * 339.0f >= 0.85f * 1144.0f);

    struct { const char *nombre; float est, real, h0; bool baro, lidar, acel; float v_max; bool desarma; } casos[] = {
        {"baro+lidar, peso exacto, 10 m", 0.844f, 0.844f, 10.0f, true, true, true, 1.0f, true},
        {"solo baro, peso exacto, 10 m", 0.844f, 0.844f, 10.0f, true, false, true, 1.0f, true},
        {"solo baro, dron 15% mas liviano", 0.844f, 0.72f, 10.0f, true, false, true, 1.0f, true},
        {"solo baro, dron 10% mas pesado", 0.844f, 0.93f, 10.0f, true, false, true, 1.5f, true},
        {"solo baro, sin estimar flotar", -1.0f, 0.844f, 10.0f, true, false, true, 1.0f, true},
        /* R6: sin barómetro, acelerador monótono que solo baja (FS_SB_*): toque más duro, acotado
         * por la velocidad terminal en el piso de la bajada (0.80 x 0.90 del flotar: ~7.4 m/s con
         * este arrastre de 0.05). */
        {"solo lidar, peso exacto, 10 m", 0.844f, 0.844f, 10.0f, false, true, true, 7.5f, true},
        {"sin sensores, 10 m", 0.844f, 0.844f, 10.0f, false, false, true, 7.5f, true},
        /* R2F-01: desde alto (antes desarmaba en el aire a los 120 s / 30 s). */
        {"solo baro, 60 m", 0.844f, 0.844f, 60.0f, true, false, true, 1.0f, true},
        {"solo baro, 100 m", 0.844f, 0.844f, 100.0f, true, false, true, 1.0f, true},
        {"baro+lidar, 122 m", 0.844f, 0.844f, 122.0f, true, true, true, 1.0f, true},
        {"solo baro, 122 m, 10% mas pesado", 0.844f, 0.93f, 122.0f, true, false, true, 1.5f, true},
        {"sin sensores, 122 m", 0.844f, 0.844f, 122.0f, false, false, true, 7.5f, true},
        /* Sin nada que diga "suelo" (no pasa en el firmware: sin IMU no se arma): nunca desarma. */
        {"sin sensores ni acelerometro, 30 m", 0.844f, 0.844f, 30.0f, false, false, false, 6.0f, false},
    };
    for (unsigned i = 0; i < sizeof(casos) / sizeof(casos[0]); i++) {
        resultado_fs_t r = simular_failsafe(casos[i].est, casos[i].real, casos[i].h0, casos[i].baro, casos[i].lidar,
                                            casos[i].acel);
        printf("    %-36s desarme %6.1f s a h=%.2f m, toque %.2f m/s, h_max %.2f, \"%s\"\n", casos[i].nombre,
               (double)r.t_desarme, (double)r.h_desarme, (double)r.v_toque, (double)r.h_max, r.motivo);
        if (casos[i].desarma) COMPROBAR(r.t_desarme > 0.0f);   /* termina */
        else COMPROBAR(r.t_desarme < 0.0f);
        COMPROBAR(r.h_desarme < 0.05f);             /* NUNCA desarma en el aire */
        COMPROBAR(r.v_toque >= 0.0f && r.v_toque <= casos[i].v_max);
        COMPROBAR(r.h_max <= casos[i].h0 + 1.0f);   /* no se escapa hacia arriba */
    }
}

/* R2F-06: tras aterrizar con el acelerador en 0, en_vuelo vuelve a false (sin airmode en
 * tierra); con el acelerador en 0 en el AIRE (cayendo) no. */
static void prueba_tierra_quita_airmode(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.5f;
    for (int ms = 0; ms < 200; ms++) armado_paso(&a, &e, DT);
    COMPROBAR(armado_en_vuelo(&a));
    /* Corta el acelerador en el aire: cae (|a| ~ 0.1 g, baro bajando). */
    e.acelerador = 0.0f;
    e.acel_valida = true;
    e.acel_g = 0.1f;
    e.giro_dps = 5.0f;
    e.baro_valido = true;
    float h = 30.0f, v = 0.0f;
    for (int ms = 0; ms < 1500; ms++) {
        v -= 9.0f * DT;
        h += v * DT;
        e.altura_m = h;
        armado_paso(&a, &e, DT);
    }
    COMPROBAR(armado_en_vuelo(&a));
    /* Apoyado: 1 g, sin giro, baro quieto: a 1 s deja de estar "en vuelo". */
    e.acel_g = 1.0f;
    e.altura_m = 0.0f;
    int ms = 0;
    while (armado_en_vuelo(&a) && ms < 3000) {
        armado_paso(&a, &e, DT);
        ms++;
    }
    COMPROBAR(!armado_en_vuelo(&a) && ms >= 990 && ms <= 1100);
    COMPROBAR(a.estado == VUELO_ARMADO);
    /* Vuelve a subir el acelerador: otra vez en vuelo. */
    e.acelerador = 0.3f;
    armado_paso(&a, &e, DT);
    COMPROBAR(armado_en_vuelo(&a));
    /* Sin acelerómetro ni barómetro ni LiDAR: no hay evidencia, se queda en vuelo (y a los
     * 10 s de ralentí desarma, como siempre). */
    armado_iniciar(&a);
    e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.5f;
    armado_paso(&a, &e, DT);
    e.acelerador = 0.0f;
    for (int i = 0; i < 3000; i++) armado_paso(&a, &e, DT);
    COMPROBAR(armado_en_vuelo(&a));
}

/* L6-01: "armar" con el dron YA armado no es un armado nuevo (antes devolvía true y
 * tarea_vuelo ponía el acelerador a 0 en pleno vuelo). */
static void prueba_armar_repetido(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    COMPROBAR(armado_pedir_armar(&a, &e) == ARMAR_NUEVO);
    e.acelerador = 0.6f;
    armado_paso(&a, &e, DT);
    COMPROBAR(armado_pedir_armar(&a, &e) == ARMAR_YA_ARMADO);
    COMPROBAR(a.estado == VUELO_ARMADO);
    COMPROBAR(fabsf(armado_paso(&a, &e, DT) - 0.6f) < 1e-6f);
    COMPROBAR(armado_en_vuelo(&a));
}

/* L6-05: en banco el acelerador queda por debajo de flotar. */
static void prueba_banco_limita_acelerador(void)
{
    armado_t a;
    armado_iniciar(&a);
    COMPROBAR(armado_pedir_modo(&a, MODO_BANCO));
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.9f;
    COMPROBAR(fabsf(armado_paso(&a, &e, DT) - ARMADO_BANCO_ACEL_MAX_DEFECTO) < 1e-6f);
    COMPROBAR(fabsf(armado_limitar_acelerador(&a, 0.9f) - ARMADO_BANCO_ACEL_MAX_DEFECTO) < 1e-6f);
    armado_desarmar(&a, "x");
    COMPROBAR(armado_pedir_modo(&a, MODO_VUELO));
    COMPROBAR(fabsf(armado_limitar_acelerador(&a, 0.9f) - 0.9f) < 1e-6f);
}

/* L6-07: batería en vuelo: aviso sostenido y aterrizaje si es crítica; armar sin medida lo dice. */
static void prueba_bateria_en_vuelo(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    e.v_celda = -1.0f;
    armar(&a, &e);
    COMPROBAR(strstr(a.motivo, "sin medir") != NULL);
    armado_desarmar(&a, "x");
    e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.7f;
    e.v_celda = 3.45f;
    for (int ms = 0; ms < 2900; ms++) armado_paso(&a, &e, DT);
    COMPROBAR(!a.bateria_baja);                 /* un bajón corto (carga) no avisa */
    for (int ms = 0; ms < 200; ms++) armado_paso(&a, &e, DT);
    COMPROBAR(a.bateria_baja);
    COMPROBAR(strstr(a.motivo, "bateria baja") != NULL);
    COMPROBAR(a.estado == VUELO_ARMADO);
    e.v_celda = 3.2f;
    for (int ms = 0; ms < 5100; ms++) armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_FAILSAFE);
    COMPROBAR(strstr(a.motivo, "bateria critica") != NULL);
}

/* L6-10: el PID no se reinicia de ARMADO a FAILSAFE (sí al armar, desarmar y en ERROR). */
static void prueba_reinicio_pid(void)
{
    COMPROBAR(!armado_reiniciar_pid(VUELO_ARMADO, VUELO_FAILSAFE));
    COMPROBAR(armado_reiniciar_pid(VUELO_DESARMADO, VUELO_ARMADO));
    COMPROBAR(armado_reiniciar_pid(VUELO_ARMADO, VUELO_DESARMADO));
    COMPROBAR(armado_reiniciar_pid(VUELO_FAILSAFE, VUELO_DESARMADO));
    COMPROBAR(armado_reiniciar_pid(VUELO_ARMADO, VUELO_ERROR));
    COMPROBAR(!armado_reiniciar_pid(VUELO_ARMADO, VUELO_ARMADO));
}

/* L6-11: dt inválido no congela el failsafe ni desarma al instante. */
static void prueba_dt_invalido(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.8f;
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    float acel = 0.0f;
    for (int i = 0; i < 20000; i++) acel = armado_paso(&a, &e, 0.0f);
    COMPROBAR(a.estado == VUELO_FAILSAFE);
    COMPROBAR(fabsf(acel - ARMADO_FS_FACTOR_DEFECTO * 0.8f) < 1e-3f);   /* la rampa avanzó */
    armado_iniciar(&a);
    e = entradas_ok();
    armar(&a, &e);
    armado_paso(&a, &e, -1.0f);
    armado_paso(&a, &e, NAN);
    COMPROBAR(a.estado == VUELO_ARMADO);   /* antes: "10 s en ralenti" al instante */
}

/* Failsafe sin haber despegado (acelerador siempre < 0.15): no hay nada que aterrizar. */
static void prueba_failsafe_sin_despegar(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.1f;
    e.enlace_autorizado = false;
    COMPROBAR(armado_paso(&a, &e, DT) == 0.0f);
    COMPROBAR(a.estado == VUELO_DESARMADO);
    COMPROBAR(strstr(a.motivo, "no habia despegado") != NULL);
}

static void prueba_geocerca_failsafe(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.6f;
    for (int ms = 0; ms < 100; ms++) armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_ARMADO);
    e.geocerca_motivo = "failsafe: fuera de geocerca";
    float acel = armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_FAILSAFE);
    COMPROBAR(strcmp(a.motivo, "failsafe: fuera de geocerca") == 0);
    COMPROBAR(acel > 0.0f && acel <= 0.6f + 1e-6f);   /* desciende, no corta */
    /* En banco la geocerca no aplica. */
    armado_iniciar(&a);
    COMPROBAR(armado_pedir_modo(&a, MODO_BANCO));
    e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.2f;
    e.geocerca_motivo = "failsafe: fuera de geocerca";
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_ARMADO);
}

static void prueba_failsafe_no_sube_acelerador(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.1f;           /* por debajo del descenso (p. ej. en el suelo) */
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    float max = 0.0f;
    for (int ms = 1; ms <= 3000; ms++) {
        float acel = armado_paso(&a, &e, DT);
        if (acel > max) max = acel;
    }
    COMPROBAR(max <= 0.1f + 1e-6f);
}

static void prueba_banco_desarma_de_inmediato(void)
{
    armado_t a;
    armado_iniciar(&a);
    COMPROBAR(armado_pedir_modo(&a, MODO_BANCO));
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.3f;
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_DESARMADO);   /* nunca FAILSAFE en banco */

    armar(&a, (e.acelerador = 0.0f, e.ms_sin_control = 0, &e));
    e.enlace_autorizado = false;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_DESARMADO);
}

static void prueba_volteo_desarma(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.5f;
    e.alabeo = 59.0f;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_ARMADO);
    e.alabeo = 61.0f;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_DESARMADO);
    COMPROBAR(strstr(a.motivo, "volteo") != NULL);

    /* También dentro del failsafe. */
    e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.5f;
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_FAILSAFE);
    e.cabeceo = -75.0f;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_DESARMADO);
}

static void prueba_10_s_en_ralenti(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.0f;
    int paso_fin = -1;
    for (int ms = 1; ms <= 11000; ms++) {
        armado_paso(&a, &e, DT);
        if (a.estado != VUELO_ARMADO) {
            paso_fin = ms;
            break;
        }
    }
    COMPROBAR(paso_fin == (int)DESARMAR_RALENTI_MS);
    COMPROBAR(strstr(a.motivo, "ralenti") != NULL);

    /* Subir el acelerador reinicia la cuenta. */
    e = entradas_ok();
    armar(&a, &e);
    for (int ms = 0; ms < 9000; ms++) armado_paso(&a, &e, DT);
    e.acelerador = 0.2f;
    armado_paso(&a, &e, DT);
    e.acelerador = 0.0f;
    for (int ms = 0; ms < 9000; ms++) armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_ARMADO);
}

static void prueba_paro(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    armado_paro(&a);
    COMPROBAR(a.estado == VUELO_DESARMADO);
    COMPROBAR(strcmp(a.motivo, "paro") == 0);
    COMPROBAR(!armado_motores_activos(&a));

    /* Desde FAILSAFE. */
    armar(&a, &e);
    e.acelerador = 0.5f;
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_FAILSAFE);
    armado_paro(&a);
    COMPROBAR(a.estado == VUELO_DESARMADO);
    COMPROBAR(armado_paso(&a, &e, DT) == 0.0f);

    /* desarmar normal desde ARMADO. */
    e = entradas_ok();
    armar(&a, &e);
    armado_desarmar(&a, "desarmar");
    COMPROBAR(a.estado == VUELO_DESARMADO);
}

static void prueba_error_no_sale(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.5f;
    e.imu_falla = true;
    COMPROBAR(armado_paso(&a, &e, DT) == 0.0f);
    COMPROBAR(a.estado == VUELO_ERROR);
    COMPROBAR(!armado_motores_activos(&a));

    /* Aunque la IMU "vuelva", nada lo saca de ERROR. */
    e = entradas_ok();
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_ERROR);
    COMPROBAR(!armado_pedir_armar(&a, &e));
    armado_paro(&a);
    COMPROBAR(a.estado == VUELO_ERROR);
    armado_desarmar(&a, "desarmar");
    COMPROBAR(a.estado == VUELO_ERROR);
    COMPROBAR(!armado_pedir_modo(&a, MODO_BANCO));
    COMPROBAR(a.estado == VUELO_ERROR);

    /* Lazo atrasado también lleva a ERROR, incluso desarmado. */
    armado_iniciar(&a);
    e = entradas_ok();
    e.lazo_atrasado = true;
    armado_paso(&a, &e, DT);
    COMPROBAR(a.estado == VUELO_ERROR);
}

static void prueba_modo_solo_desarmado(void)
{
    armado_t a;
    armado_iniciar(&a);
    COMPROBAR(a.modo == MODO_VUELO);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    COMPROBAR(!armado_pedir_modo(&a, MODO_BANCO));
    COMPROBAR(a.modo == MODO_VUELO);
    armado_desarmar(&a, "desarmar");
    COMPROBAR(armado_pedir_modo(&a, MODO_BANCO));
    COMPROBAR(a.modo == MODO_BANCO);
}

static void prueba_motivo_no_desborda(void)
{
    armado_t a;
    armado_iniciar(&a);
    armado_desarmar(&a, "un motivo larguisimo que no cabe en los cuarenta y ocho bytes del buffer");
    COMPROBAR(strlen(a.motivo) == sizeof(a.motivo) - 1);
}

int main(void)
{
    struct { const char *nombre; void (*fn)(void); } pruebas[] = {
        {"no arma inclinado", prueba_no_arma_inclinado},
        {"no arma con acelerador", prueba_no_arma_con_acelerador},
        {"no arma sin enlace / sin palancas", prueba_no_arma_sin_enlace},
        {"no arma sin IMU o con bateria baja", prueba_no_arma_imu_ni_bateria},
        {"banco con solo USB (v_celda -1) arma", prueba_banco_solo_usb},
        {"nivelar a los 300 ms", prueba_nivelar_a_los_300_ms},
        {"armado -> FAILSAFE a los 1000 ms", prueba_failsafe_a_los_1000_ms},
        {"FAILSAFE por desconexion del WS", prueba_failsafe_por_desconexion},
        {"failsafe: rampa y NUNCA desarma por tiempo sin suelo (L6-03, R2F-01)", prueba_rampa_y_tope_sin_sensores},
        {"failsafe simulado: aterriza y no desarma en el aire (L6-03)", prueba_failsafe_simulado},
        {"armar repetido no reinicia (L6-01)", prueba_armar_repetido},
        {"banco limita el acelerador (L6-05)", prueba_banco_limita_acelerador},
        {"bateria en vuelo (L6-07)", prueba_bateria_en_vuelo},
        {"PID no se reinicia al entrar a failsafe (L6-10)", prueba_reinicio_pid},
        {"dt invalido (L6-11)", prueba_dt_invalido},
        {"failsafe sin despegar desarma", prueba_failsafe_sin_despegar},
        {"geocerca violada -> FAILSAFE (P1)", prueba_geocerca_failsafe},
        {"tierra tras aterrizar quita el airmode (R2F-06)", prueba_tierra_quita_airmode},
        {"failsafe nunca sube el acelerador", prueba_failsafe_no_sube_acelerador},
        {"banco: perdida de enlace desarma ya", prueba_banco_desarma_de_inmediato},
        {"volteo > 60 grados desarma", prueba_volteo_desarma},
        {"10 s en ralenti desarma", prueba_10_s_en_ralenti},
        {"paro desde ARMADO y FAILSAFE", prueba_paro},
        {"ERROR no sale", prueba_error_no_sale},
        {"modo solo desarmado", prueba_modo_solo_desarmado},
        {"motivo no desborda", prueba_motivo_no_desborda},
    };
    const int n = (int)(sizeof(pruebas) / sizeof(pruebas[0]));
    for (int i = 0; i < n; i++) {
        int antes = fallos;
        pruebas[i].fn();
        printf("[%s] %s\n", fallos == antes ? " OK " : "FALLA", pruebas[i].nombre);
    }
    printf("%d comprobaciones, %d fallos\n", comprobaciones, fallos);
    return fallos == 0 ? 0 : 1;
}
