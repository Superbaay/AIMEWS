/*
 * armado.c — máquina de estados del dron (plan 5.8): DESARMADO / ARMADO / FAILSAFE / ERROR.
 *
 * C PURO a propósito: no incluye nada de ESP-IDF ni lee relojes. El tiempo entra
 * como argumento (dt_s, ms_sin_control), así que la misma lógica se compila en la
 * PC (test_pc/) y se prueba en segundos, sin placa, sin hélices y sin riesgo.
 *
 *            armar + condiciones OK
 *  DESARMADO ─────────────────────────▶ ARMADO
 *      ▲  ▲                               │  │
 *      │  └──── desarmar / paro / ────────┘  │ pierde enlace (modo vuelo)
 *      │        inclinación > 60°            ▼
 *      └──────────── fin de descenso ──── FAILSAFE
 *  ERROR (IMU falla, lazo atrasado): motores a 1000 us, solo sale reiniciando.
 *
 * Quién llama: tarea_vuelo (núcleo 1), una vez por muestra del IMU (1 ms).
 * Constantes: contratos.h (ARMAR_*, DESARMAR_*, CONTROL_*, FAILSAFE_*).
 */
#include "armado.h"

#include <math.h>
#include <string.h>

/* Copia el motivo sin pasarse del buffer (48 B) y siempre con '\0' al final. */
static void fijar_motivo(armado_t *a, const char *texto)
{
    if (!texto) texto = "";
    size_t n = strlen(texto);
    if (n >= sizeof(a->motivo)) n = sizeof(a->motivo) - 1;
    memcpy(a->motivo, texto, n);
    a->motivo[n] = '\0';
}

/* Pasa a DESARMADO y deja todo lo del vuelo en cero. ERROR nunca se abandona:
 * si la IMU falló, armar otra vez sería volar a ciegas. */
static void pasar_a_desarmado(armado_t *a, const char *motivo)
{
    if (a->estado == VUELO_ERROR) return;
    a->estado = VUELO_DESARMADO;
    a->ms_ralenti = 0;
    a->t_failsafe_s = 0.0f;
    a->acelerador_failsafe = 0.0f;
    fijar_motivo(a, motivo);
}

static void pasar_a_error(armado_t *a, const char *motivo)
{
    a->estado = VUELO_ERROR;
    a->ms_ralenti = 0;
    a->t_failsafe_s = 0.0f;
    a->acelerador_failsafe = 0.0f;
    fijar_motivo(a, motivo);
}

static bool volteado(const entradas_armado_t *e)
{
    return fabsf(e->alabeo) > DESARMAR_INCLINACION || fabsf(e->cabeceo) > DESARMAR_INCLINACION;
}

void armado_iniciar(armado_t *a)
{
    memset(a, 0, sizeof(*a));
    a->estado = VUELO_DESARMADO;
    a->modo = MODO_VUELO;     /* el modo seguro por defecto: con failsafe de descenso */
    fijar_motivo(a, "");
}

bool armado_pedir_armar(armado_t *a, const entradas_armado_t *e)
{
    /* Orden de las comprobaciones: de la más grave a la más común, para que el
     * motivo que ve el panel sea el que de verdad hay que arreglar primero. */
    if (a->estado == VUELO_ERROR) {
        /* No se cambia el motivo: el panel debe seguir viendo POR QUÉ hubo error. */
        return false;
    }
    if (a->estado == VUELO_ARMADO) return true;   /* ya estaba: no es un fallo */
    if (a->estado == VUELO_FAILSAFE) {
        /* Re-armar en pleno descenso de emergencia devolvería el acelerador de golpe. */
        fijar_motivo(a, "en failsafe: desarma primero");
        return false;
    }
    if (e->imu_falla || e->lazo_atrasado) {
        fijar_motivo(a, "IMU o lazo con falla");
        return false;
    }
    if (!e->imu_lista) {
        /* Sin el bias del giroscopio el ángulo deriva y el PID corrige algo que no pasa. */
        fijar_motivo(a, "IMU no lista (calibrando)");
        return false;
    }
    if (fabsf(e->alabeo) >= ARMAR_INCLINACION_MAX || fabsf(e->cabeceo) >= ARMAR_INCLINACION_MAX) {
        fijar_motivo(a, "no nivelado");
        return false;
    }
    if (e->acelerador > 0.0f) {
        fijar_motivo(a, "acelerador no esta en 0");
        return false;
    }
    if (fabsf(e->palanca_potencia) >= ACELERADOR_ZONA_MUERTA) {
        /* Si se arma con la palanca empujada, el acelerador empieza a subir en el
         * mismo instante y el dron salta (plan 5.8). */
        fijar_motivo(a, "palanca de potencia no esta en 0");
        return false;
    }
    if (!e->enlace_autorizado) {
        fijar_motivo(a, "sin enlace con la API");
        return false;
    }
    if (a->modo == MODO_VUELO && e->ms_sin_control >= CONTROL_VIGENTE_MS) {
        /* En vuelo hay que tener las palancas llegando: si no, el failsafe saltaría
         * justo después de despegar. En banco no se exige (se arma sin palancas). */
        fijar_motivo(a, "sin palancas (control > 300 ms)");
        return false;
    }
    if (e->v_celda >= 0.0f && e->v_celda < BATERIA_V_CELDA_MIN) {
        /* < 0 = sin medida: no bloquea (el divisor es opcional, Kconfig). */
        fijar_motivo(a, "bateria baja");
        return false;
    }

    a->estado = VUELO_ARMADO;
    a->ms_ralenti = 0;
    a->t_failsafe_s = 0.0f;
    a->acelerador_failsafe = 0.0f;
    fijar_motivo(a, "armado");
    return true;
}

void armado_desarmar(armado_t *a, const char *motivo)
{
    pasar_a_desarmado(a, motivo ? motivo : "desarmado");
}

void armado_paro(armado_t *a)
{
    /* Igual que desarmar, pero con su propio motivo: en la bitácora se distingue un
     * PARO de emergencia de un desarme normal. El corte a 1000 us sin rampa lo hace
     * tarea_vuelo en el mismo ms (ya no hay motores activos). */
    pasar_a_desarmado(a, "paro");
}

bool armado_pedir_modo(armado_t *a, modo_t modo)
{
    if (a->estado != VUELO_DESARMADO) {
        /* Cambiar las reglas del failsafe con los motores girando es una sorpresa
         * peligrosa: el modo solo cambia en tierra. */
        if (a->estado != VUELO_ERROR) fijar_motivo(a, "modo: solo desarmado");
        return false;
    }
    if (modo != MODO_VUELO && modo != MODO_BANCO) {
        fijar_motivo(a, "modo desconocido");
        return false;
    }
    a->modo = modo;
    fijar_motivo(a, modo == MODO_BANCO ? "modo banco" : "modo vuelo");
    return true;
}

/* Rampa de descenso del failsafe: baja LINEALMENTE de donde estaba hasta el
 * objetivo en lo que queda de FAILSAFE_RAMPA_S. Así no hace falta guardar el
 * valor inicial: en cada paso se baja (lo que falta) * dt / (tiempo que queda). */
static void avanzar_rampa(armado_t *a, float objetivo, float dt_s)
{
    float queda_s = FAILSAFE_RAMPA_S - a->t_failsafe_s;
    if (queda_s <= dt_s) {
        a->acelerador_failsafe = objetivo;
    } else {
        a->acelerador_failsafe += (objetivo - a->acelerador_failsafe) * (dt_s / queda_s);
    }
}

float armado_paso(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    if (a->estado == VUELO_ERROR) return 0.0f;

    /* 1) Fallas de la IMU o del lazo: ERROR desde CUALQUIER estado. Sin IMU el PID
     *    vuela a ciegas; con el lazo atrasado corrige tarde y oscila. */
    if (e->imu_falla) {
        pasar_a_error(a, "IMU dejo de responder");
        return 0.0f;
    }
    if (e->lazo_atrasado) {
        pasar_a_error(a, "lazo de 1 kHz atrasado");
        return 0.0f;
    }

    if (a->estado == VUELO_DESARMADO) return 0.0f;

    /* 2) Volteo: con más de 60° el dron ya no puede recuperarse y los motores solo
     *    lo arrastrarían por el suelo. Vale en ARMADO y en FAILSAFE. */
    if (volteado(e)) {
        pasar_a_desarmado(a, "volteo > 60 grados");
        return 0.0f;
    }

    /* 3) Enlace perdido. */
    bool enlace_caido = !e->enlace_autorizado;
    bool control_perdido = e->ms_sin_control > CONTROL_PERDIDO_MS;
    if (a->modo == MODO_BANCO) {
        /* En la mesa no hay nada que "aterrizar": se desarma de inmediato.
         * En banco se puede armar sin palancas (contrato), así que el silencio de
         * palancas solo cuenta si el acelerador ya se subió con ellas (> 0 solo
         * puede pasar si llegaron palancas estando armado): eso evita desarmar en
         * el mismo ms de armar y, a la vez, corta los motores si el panel se calla
         * con potencia puesta. Con acelerador 0 queda el ralentí (que se apaga solo
         * a los 10 s) y el PARO. */
        if (enlace_caido) {
            pasar_a_desarmado(a, "banco: enlace caido");
            return 0.0f;
        }
        if (control_perdido && e->acelerador > 0.0f) {
            pasar_a_desarmado(a, "banco: sin control 1 s");
            return 0.0f;
        }
    } else if (a->estado == VUELO_ARMADO && (enlace_caido || control_perdido)) {
        /* Sin barómetro el dron no sabe su altura: lo único seguro es bajar despacio
         * y nivelado. Se arranca la rampa desde el acelerador actual. */
        a->estado = VUELO_FAILSAFE;
        a->t_failsafe_s = 0.0f;
        a->acelerador_failsafe = e->acelerador;
        a->ms_ralenti = 0;
        fijar_motivo(a, enlace_caido ? "failsafe: enlace caido" : "failsafe: sin control 1 s");
        /* sigue abajo, en el caso FAILSAFE, en este mismo paso */
    }

    if (a->estado == VUELO_FAILSAFE) {
        /* Nunca se SUBE el acelerador en failsafe: si iba por debajo del descenso
         * (p. ej. en el suelo en ralentí), subirlo lo haría despegar. */
        float objetivo = a->acelerador_failsafe < FAILSAFE_DESCENSO ? a->acelerador_failsafe
                                                                    : FAILSAFE_DESCENSO;
        avanzar_rampa(a, objetivo, dt_s);
        a->t_failsafe_s += dt_s;
        if (a->t_failsafe_s >= FAILSAFE_DURACION_S) {
            /* No hay sensor de "ya aterricé": se usa el tiempo (plan 5.8). */
            pasar_a_desarmado(a, "fin de failsafe");
            return 0.0f;
        }
        return a->acelerador_failsafe;
    }

    /* 4) ARMADO normal: 10 s con el acelerador en 0 = se olvidó armado en el suelo. */
    if (e->acelerador <= 0.0f) {
        a->ms_ralenti += (uint32_t)(dt_s * 1000.0f + 0.5f);
        if (a->ms_ralenti >= DESARMAR_RALENTI_MS) {
            pasar_a_desarmado(a, "10 s en ralenti");
            return 0.0f;
        }
    } else {
        a->ms_ralenti = 0;
    }
    return e->acelerador;
}

bool armado_nivelar(const armado_t *a, const entradas_armado_t *e)
{
    /* Un hueco corto de WiFi (> 300 ms) no tira el dron: se nivela y se mantiene la
     * potencia. En FAILSAFE siempre se nivela (descenso recto). */
    return a->estado == VUELO_FAILSAFE || e->ms_sin_control > CONTROL_VIGENTE_MS;
}

bool armado_motores_activos(const armado_t *a)
{
    return a->estado == VUELO_ARMADO || a->estado == VUELO_FAILSAFE;
}
