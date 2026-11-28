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

static void prueba_rampa_y_desarme_al_final(void)
{
    armado_t a;
    armado_iniciar(&a);
    entradas_armado_t e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.8f;           /* por encima del descenso: debe bajar */
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;

    float previo = 1.0f, acel = 0.0f;
    bool siempre_baja = true;
    int paso_fin = -1;
    float acel_fin_rampa = -1.0f;
    const int pasos_rampa = (int)(FAILSAFE_RAMPA_S * 1000.0f + 0.5f);
    for (int ms = 1; ms <= 10000; ms++) {
        acel = armado_paso(&a, &e, DT);
        if (a.estado != VUELO_FAILSAFE) {
            paso_fin = ms;
            break;
        }
        if (acel > previo + 1e-6f) siempre_baja = false;
        previo = acel;
        if (ms == pasos_rampa + 5) acel_fin_rampa = acel;
    }
    COMPROBAR(siempre_baja);
    /* Al terminar la rampa (2 s) el acelerador vale el de descenso. */
    COMPROBAR(fabsf(acel_fin_rampa - FAILSAFE_DESCENSO) < 1e-4f);
    /* A los 8 s de failsafe: DESARMADO (±2 ms por la suma de floats). */
    int esperado = (int)(FAILSAFE_DURACION_S * 1000.0f + 0.5f);
    COMPROBAR(paso_fin >= esperado - 2 && paso_fin <= esperado + 2);
    COMPROBAR(a.estado == VUELO_DESARMADO);
    COMPROBAR(acel == 0.0f);
    COMPROBAR(strcmp(a.motivo, "fin de failsafe") == 0);

    /* A mitad de la rampa (1 s) la bajada es lineal: va a la mitad del camino. */
    armado_iniciar(&a);
    e = entradas_ok();
    armar(&a, &e);
    e.acelerador = 0.8f;
    e.ms_sin_control = CONTROL_PERDIDO_MS + 1;
    for (int ms = 1; ms <= 1000; ms++) acel = armado_paso(&a, &e, DT);
    float mitad = 0.8f + (FAILSAFE_DESCENSO - 0.8f) * (1000.0f / (FAILSAFE_RAMPA_S * 1000.0f));
    COMPROBAR(fabsf(acel - mitad) < 2e-3f);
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
        {"rampa y desarme al final del failsafe", prueba_rampa_y_desarme_al_final},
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
