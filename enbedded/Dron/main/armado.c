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

/* Lazo de velocidad vertical del failsafe (con acelerómetro y/o barómetro). */
#define FS_G                    9.81f
#define FS_TAU_LAZO_S           1.5f    /* constante de tiempo deseada de la velocidad vertical */
#define FS_TAU_I_S              3.0f    /* integral lenta: corrige el error de "flotar" estimado */
#define FS_FRENO_MARGEN_MS      0.30f   /* sobre flotar solo si baja más rápido que lo pedido + esto */
#define FS_MAX_SOBRE_FLOTAR     1.20f   /* CON barómetro puede frenar hasta 1.2 x flotar (sin él, nunca pasa de la banda FS_SB_*) */

/* Copia el motivo sin pasarse del buffer (48 B) y siempre con '\0' al final. */
static void fijar_motivo(armado_t *a, const char *texto)
{
    if (!texto) texto = "";
    size_t n = strlen(texto);
    if (n >= sizeof(a->motivo)) n = sizeof(a->motivo) - 1;
    memcpy(a->motivo, texto, n);
    a->motivo[n] = '\0';
}

static float acotar(float x, float lo, float hi)
{
    if (!(x >= lo)) return lo;   /* NaN -> lo */
    if (x > hi) return hi;
    return x;
}

static void limpiar_vuelo(armado_t *a)
{
    a->ms_ralenti = 0;
    a->t_failsafe_s = 0.0f;
    a->acelerador_failsafe = 0.0f;
    a->en_vuelo = false;
    a->despego = false;
    a->bateria_baja = false;
    a->t_bateria_aviso_s = 0.0f;
    a->t_bateria_critica_s = 0.0f;
    a->fs_t_suelo_lidar_s = 0.0f;
    a->fs_t_suelo_baro_s = 0.0f;
    a->fs_contacto = false;
    a->fs_lidar_cerca = false;
    a->fs_sonda = false;
    a->h_ini = false;
    a->vz_f = 0.0f;
    a->vz_sesgo = 0.0f;
    a->baro_f_ini = false;
    a->vz_baro = 0.0f;
    a->acel_cero = 0.0f;
    a->fs_retencion = false;
    a->fs_acel_ref = 0.0f;
    a->u_piloto_f = 0.0f;
    a->t_vuelo_s = 0.0f;
    a->ref_aire = a->ref_aire_a = a->ref_aire_vz = 0.0f;
    a->t_ref_aire_s = 0.0f;
    a->fs_u_ret = 0.0f;
    a->fs_flotar_med = 0.0f;
    a->flotar_aprendido = a->t_flotar_s = 0.0f;
    a->h_despegue = NAN;
    baro_vigia_iniciar(&a->baro_vigia);
    a->baro_falso = false;
    a->fs_sin_baro_s = 0.0f;
    a->fs_baro_visto = false;
    a->flotar_proy = a->t_proy_s = 0.0f;
    a->lidar_prev = NAN;
    a->vz_lidar = 0.0f;
    a->u_proy_f = 0.0f;
    a->lidar_dt = 0.0f;
    a->lidar_coh = 0;
    a->baro_muerto_ema = 0.0f;
    a->toque_visto = false;
    a->fs_sb = false;
    a->fs_sb_u0 = a->fs_sb_u = 0.0f;
    a->baro_ok = false;
    a->baro_igual_s = 0.0f;
    a->tierra_s = 0.0f;
    a->tierra_caida = false;
}

/* Pasa a DESARMADO y deja todo lo del vuelo en cero. ERROR nunca se abandona:
 * si la IMU falló, armar otra vez sería volar a ciegas. */
static void pasar_a_desarmado(armado_t *a, const char *motivo)
{
    if (a->estado == VUELO_ERROR) return;
    a->estado = VUELO_DESARMADO;
    limpiar_vuelo(a);
    fijar_motivo(a, motivo);
}

static void pasar_a_error(armado_t *a, const char *motivo)
{
    a->estado = VUELO_ERROR;
    limpiar_vuelo(a);
    fijar_motivo(a, motivo);
}

static bool volteado(const entradas_armado_t *e)
{
    return fabsf(e->alabeo) > DESARMAR_INCLINACION || fabsf(e->cabeceo) > DESARMAR_INCLINACION;
}

void armado_ajustes_defecto(ajustes_armado_t *c)
{
    c->acelerador_flotar = -1.0f;
    c->failsafe_factor = ARMADO_FS_FACTOR_DEFECTO;
    c->failsafe_vel_bajada = ARMADO_FS_VEL_BAJADA_DEFECTO;
    c->failsafe_vel_bajada_alta = ARMADO_FS_VEL_BAJADA_ALTA_DEFECTO;
    c->suelo_lidar_m = ARMADO_SUELO_LIDAR_DEFECTO_M;
    c->banco_acelerador_max = ARMADO_BANCO_ACEL_MAX_DEFECTO;
    c->bateria_aterrizar = true;
}

void armado_configurar(armado_t *a, const ajustes_armado_t *c)
{
    ajustes_armado_t d;
    armado_ajustes_defecto(&d);
    /* Cada valor fuera de su rango razonable vuelve al defecto (conservador). */
    if (c->acelerador_flotar > 0.0f && c->acelerador_flotar <= 1.0f) d.acelerador_flotar = c->acelerador_flotar;
    if (c->failsafe_factor >= 0.5f && c->failsafe_factor <= 0.98f) d.failsafe_factor = c->failsafe_factor;
    if (c->failsafe_vel_bajada >= 0.2f && c->failsafe_vel_bajada <= 2.0f) d.failsafe_vel_bajada = c->failsafe_vel_bajada;
    if (c->failsafe_vel_bajada_alta >= d.failsafe_vel_bajada && c->failsafe_vel_bajada_alta <= 3.0f)
        d.failsafe_vel_bajada_alta = c->failsafe_vel_bajada_alta;
    else
        d.failsafe_vel_bajada_alta = d.failsafe_vel_bajada > ARMADO_FS_VEL_BAJADA_ALTA_DEFECTO ? d.failsafe_vel_bajada
                                                                                           : ARMADO_FS_VEL_BAJADA_ALTA_DEFECTO;
    if (c->suelo_lidar_m >= 0.05f && c->suelo_lidar_m <= 1.0f) d.suelo_lidar_m = c->suelo_lidar_m;
    if (c->banco_acelerador_max >= 0.0f && c->banco_acelerador_max <= 1.0f) d.banco_acelerador_max = c->banco_acelerador_max;
    d.bateria_aterrizar = c->bateria_aterrizar;
    a->ajustes = d;
}

void baro_vigia_iniciar(baro_vigia_t *b)
{
    b->t_s = 0.0f;
    b->vmin = b->vmax = 0.0f;
    b->quieto = false;
}

bool baro_vigia_paso(baro_vigia_t *b, bool valido, float altura_m, float dt_s)
{
    if (!valido || !isfinite(altura_m)) {
        b->t_s = 0.0f;   /* (sin dato lo juzgan otros: listo / trabado exacto) */
        return b->quieto;
    }
    if (b->t_s <= 0.0f) {
        b->vmin = b->vmax = altura_m;
    } else {
        if (altura_m < b->vmin) b->vmin = altura_m;
        if (altura_m > b->vmax) b->vmax = altura_m;
    }
    b->t_s += dt_s;
    if (b->t_s >= BARO_VENTANA_S) {
        b->quieto = (b->vmax - b->vmin) < BARO_RANGO_MIN_M;
        b->t_s = 0.0f;
    }
    return b->quieto;
}

float armado_flotar_estimado(float peso_g, float empuje_comun_g)
{
    if (!(peso_g > 0.0f) || !(empuje_comun_g > 0.0f)) return -1.0f;
    float f = peso_g / (4.0f * empuje_comun_g);
    return f > 1.0f ? 1.0f : f;
}

void armado_iniciar(armado_t *a)
{
    memset(a, 0, sizeof(*a));
    a->estado = VUELO_DESARMADO;
    a->modo = MODO_VUELO;     /* el modo seguro por defecto: con failsafe de descenso */
    armado_ajustes_defecto(&a->ajustes);
    a->h_despegue = NAN;
    fijar_motivo(a, "");
}

resultado_armar_t armado_pedir_armar(armado_t *a, const entradas_armado_t *e)
{
    /* Orden de las comprobaciones: de la más grave a la más común, para que el
     * motivo que ve el panel sea el que de verdad hay que arreglar primero. */
    if (a->estado == VUELO_ERROR) {
        /* No se cambia el motivo: el panel debe seguir viendo POR QUÉ hubo error. */
        return ARMAR_RECHAZADO;
    }
    if (a->estado == VUELO_ARMADO) {
        /* L6-01: un "armar" repetido (doble clic, otro panel, reenvío) NO es un armado
         * nuevo. Quien llama no debe tocar el acelerador ni el PID: el dron puede estar
         * en el aire. Se responde sin cambiar nada (el motivo solo informa). */
        fijar_motivo(a, "ya armado (ignorado)");
        return ARMAR_YA_ARMADO;
    }
    if (a->estado == VUELO_FAILSAFE) {
        /* Re-armar en pleno descenso de emergencia devolvería el acelerador de golpe. */
        fijar_motivo(a, "en failsafe: desarma primero");
        return ARMAR_RECHAZADO;
    }
    if (e->imu_falla || e->lazo_atrasado) {
        fijar_motivo(a, "IMU o lazo con falla");
        return ARMAR_RECHAZADO;
    }
    if (!e->imu_lista) {
        /* Sin el bias del giroscopio el ángulo deriva y el PID corrige algo que no pasa. */
        fijar_motivo(a, "IMU no lista (calibrando)");
        return ARMAR_RECHAZADO;
    }
    if (fabsf(e->alabeo) >= ARMAR_INCLINACION_MAX || fabsf(e->cabeceo) >= ARMAR_INCLINACION_MAX) {
        fijar_motivo(a, "no nivelado");
        return ARMAR_RECHAZADO;
    }
    if (e->acelerador > 0.0f) {
        fijar_motivo(a, "acelerador no esta en 0");
        return ARMAR_RECHAZADO;
    }
    if (fabsf(e->palanca_potencia) >= ACELERADOR_ZONA_MUERTA) {
        /* Si se arma con la palanca empujada, el acelerador empieza a subir en el
         * mismo instante y el dron salta (plan 5.8). */
        fijar_motivo(a, "palanca de potencia no esta en 0");
        return ARMAR_RECHAZADO;
    }
    if (!e->enlace_autorizado) {
        fijar_motivo(a, "sin enlace con la API");
        return ARMAR_RECHAZADO;
    }
    if (a->modo == MODO_VUELO && e->ms_sin_control >= CONTROL_VIGENTE_MS) {
        /* En vuelo hay que tener las palancas llegando: si no, el failsafe saltaría
         * justo después de despegar. En banco no se exige (se arma sin palancas). */
        fijar_motivo(a, "sin palancas (control > 300 ms)");
        return ARMAR_RECHAZADO;
    }
    if (e->v_celda >= 0.0f && e->v_celda < BATERIA_V_CELDA_MIN) {
        /* < 0 = sin medida: no bloquea (el divisor es opcional, Kconfig). */
        fijar_motivo(a, "bateria baja");
        return ARMAR_RECHAZADO;
    }

    a->estado = VUELO_ARMADO;
    limpiar_vuelo(a);
    /* L6-07: si la batería no se mide, el panel debe saberlo (no se comprobó nada). */
    fijar_motivo(a, e->v_celda < 0.0f ? "armado (bateria sin medir)" : "armado");
    return ARMAR_NUEVO;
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

float armado_limitar_acelerador(const armado_t *a, float acelerador)
{
    /* L6-05: en banco el acelerador no llega a despegar; si el enlace se cae en banco se
     * DESARMA (corte), y eso solo es aceptable si el dron no puede estar en el aire. */
    if (a->modo == MODO_BANCO && acelerador > a->ajustes.banco_acelerador_max) return a->ajustes.banco_acelerador_max;
    return acelerador;
}

/* Rampa de descenso del failsafe: va LINEALMENTE de donde estaba hasta el
 * objetivo en lo que queda de FAILSAFE_RAMPA_S. Así no hace falta guardar el
 * valor inicial: en cada paso se mueve (lo que falta) * dt / (tiempo que queda). */
static void avanzar_rampa(armado_t *a, float objetivo, float dt_s)
{
    float queda_s = FAILSAFE_RAMPA_S - a->t_failsafe_s;
    if (queda_s <= dt_s) {
        a->acelerador_failsafe = objetivo;
    } else {
        a->acelerador_failsafe += (objetivo - a->acelerador_failsafe) * (dt_s / queda_s);
    }
}

/* ARMADO -> FAILSAFE. Si nunca despegó (acelerador siempre bajo desde el armado) no
 * hay nada que aterrizar: se desarma. Devuelve false si desarmó.
 * R3F-08: "aterrizó" (en_vuelo = false tras despegar) NO es "nunca despegó": si la detección
 * de tierra se equivocara en el aire, desarmar sería tirarlo. Se entra al failsafe con
 * indicio de contacto: si de verdad está apoyado, la sonda lo desarma en ~1 s. */
static float cero_acel(const armado_t *a);

static bool entrar_failsafe(armado_t *a, const entradas_armado_t *e, const char *motivo)
{
    if (!a->despego) {
        pasar_a_desarmado(a, "failsafe: no habia despegado");
        return false;
    }
    a->estado = VUELO_FAILSAFE;
    a->t_failsafe_s = 0.0f;
    a->ms_ralenti = 0;
    float entrada = acotar(e->acelerador, 0.0f, 1.0f);
    a->fs_entrada = entrada;
    a->acelerador_failsafe = entrada;
    /* L6-03 + R4F-02/03: "flotar" de referencia = el acelerador con el que el PILOTO lo
     * mantenía (media de los últimos FS_TAU_PILOTO_S; el acelerador es integrado, así que al
     * flotar se queda quieto), acotado alrededor del flotar configurado (peso / curvas). Un dron
     * más liviano que DRON_PESO_G flota con menos: con el configurado, la sonda (a medio
     * empuje) no lo hacía caer y desarmaba en el aire. Con poco vuelo, el acelerador al entrar. */
    float u = (a->t_vuelo_s >= FS_PILOTO_MIN_S && a->u_piloto_f > 0.0f) ? a->u_piloto_f : entrada;
    float cfg = a->ajustes.acelerador_flotar;
    if (cfg > 0.0f) u = (u > 0.0f) ? acotar(u, FS_REF_MIN * cfg, FS_REF_MAX * cfg) : cfg;
    a->fs_ref = acotar(u, 0.05f, 1.0f);
    a->fs_base = a->ajustes.failsafe_factor * a->fs_ref;
    a->fs_integral = a->fs_ref;   /* el lazo cerrado parte de aquí */
    a->fs_t_suelo_lidar_s = 0.0f;
    a->fs_t_suelo_baro_s = 0.0f;
    a->fs_contacto = !a->en_vuelo;
    a->fs_lidar_cerca = false;
    a->fs_sonda = false;
    /* R4F-01/03: FS_RETENCION_S en flotar; la media del acelerómetro es el "1 g en vuelo". Si
     * ya estaba apoyado, no hace falta (y la referencia es la de tierra). */
    a->fs_retencion = !a->fs_contacto && a->acel_f_ini;
    a->fs_ret_suma = 0.0f;
    a->fs_ret_n = 0;
    a->fs_golpe_s = 0.0f;
    a->fs_acel_ref = a->acel_f_ini && a->fs_contacto ? a->acel_lento : 0.0f;
    a->fs_u_ret = a->fs_ref;
    a->fs_sb = false;
    a->fs_baja_s = 0.0f;
    a->fs_base_min = 0.0f;
    /* R6: flotar "medido" para el caso sin barómetro: el aprendido con el baro si hay; si no, la
     * media del piloto (ya en fs_ref). */
    if (a->t_flotar_s >= FS_FLOTAR_MIN_S) {
        a->fs_flotar_med = a->flotar_aprendido;
    } else {
        /* R7F-03: sin flotar aprendido, el MENOR entre la media del piloto y su acelerador
         * proyectado en la vertical con el baro quieto (en crucero o subiendo, el piloto lleva de
         * más: tomarlo tal cual podía dejar la bajada fija sobre el flotar real). */
        a->fs_flotar_med = a->fs_ref;
        if (a->t_proy_s >= 1.0f && a->flotar_proy > 0.0f && a->flotar_proy < a->fs_flotar_med) a->fs_flotar_med = a->flotar_proy;
        /* R8F-03: la media proyectada que se lleva siempre (sin depender del baro). */
        if (a->t_vuelo_s >= FS_PILOTO_MIN_S && a->u_proy_f > 0.05f && a->u_proy_f < a->fs_flotar_med) a->fs_flotar_med = a->u_proy_f;
    }
    a->fs_sin_baro_s = 0.0f;
    a->fs_baro_visto = a->baro_ok;
    a->lidar_prev = NAN;
    a->vz_lidar = 0.0f;
    a->lidar_dt = 0.0f;
    a->lidar_coh = 0;
    if (a->fs_retencion && a->t_ref_aire_s >= FS_PILOTO_MIN_S && a->ref_aire > 0.0f) {
        /* R5F-01/04: el "1 g en vuelo" ya se midió volando: no hace falta retención. */
        const float c = cero_acel(a);
        a->fs_acel_ref = a->ref_aire;
        a->fs_retencion = false;
        if (!a->baro_ok) {
            /* vz_f en ARMADO integró contra el cero de tierra: desde aquí, contra el 1 g del vuelo. */
            a->vz_sesgo = acotar(FS_G * (a->fs_acel_ref / c - 1.0f), -VZ_SESGO_MAX, VZ_SESGO_MAX);
            a->vz_f = 0.0f;
        }
    } else if (a->fs_retencion && a->baro_ok && fabsf(a->vz_baro) > 1.0f) {
        a->fs_retencion = false;   /* R5F-04: subía o bajaba: el cero de tierra y el baro bastan */
    }
    if (a->baro_ok) {
        /* R6F-06: con baro, el lazo arranca en el flotar aprendido (o el mayor entre el piloto
         * y el configurado): si el piloto bajaba o despegaba, su acelerador era bajo. */
        float u0 = a->t_flotar_s >= FS_FLOTAR_MIN_S ? a->flotar_aprendido : fmaxf(a->fs_ref, cfg);
        a->fs_integral = acotar(u0, 0.05f, 1.0f);
    }
    if (a->fs_retencion) a->acelerador_failsafe = a->fs_u_ret;
    a->fs_t_sin_sonda_s = FS_SONDA_ESPERA_S;   /* con indicio, la primera sonda ya */
    fijar_motivo(a, motivo);
    return true;
}

/* Cero de tierra del acelerómetro (lo que lee apoyado antes de despegar) y "1 g en vuelo". */
static float cero_acel(const armado_t *a)
{
    return (a->acel_cero > 0.9f && a->acel_cero < 1.1f) ? a->acel_cero : 1.0f;
}

static float ref_vuelo(const armado_t *a)
{
    return a->fs_acel_ref > 0.0f ? a->fs_acel_ref : cero_acel(a);
}

/* R5F-01/05: "1 g en vuelo" medido VOLANDO (ARMADO, palancas frescas). La media lenta de la
 * vertical incluye lo que el dron aceleró en la ventana: LP(a) = 1 g + LP(dv/dt)/g, y
 * LP(dv/dt) = (v - LP(v))/τ. Se le resta con la vz_f estimada, así subir, frenar o salir en
 * crucero (con el error transitorio del Kalman, que también integra vz_f) no se toma por sesgo;
 * un sesgo constante (escala en vuelo, vibración) sí queda. */
static void actualizar_ref_aire(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    if (!a->acel_f_ini || !isfinite(e->acel_g) || !isfinite(a->vz_f)) return;
    const float c = cero_acel(a);
    if (a->t_ref_aire_s <= 0.0f) {
        a->ref_aire_a = c;   /* parte del cero de tierra (al despegar la vertical aún no es 1 g) */
        a->ref_aire_vz = a->vz_f;
    }
    float k = dt_s / (FS_TAU_REF_AIRE_S + dt_s);
    a->ref_aire_a += (e->acel_g - a->ref_aire_a) * k;
    a->ref_aire_vz += (a->vz_f - a->ref_aire_vz) * k;
    a->t_ref_aire_s += dt_s;
    float ref = a->ref_aire_a - c * (a->vz_f - a->ref_aire_vz) / (FS_G * FS_TAU_REF_AIRE_S);
    a->ref_aire = acotar(ref, 0.8f * c, 1.2f * c);
}

/* R6: flotar aprendido en ARMADO con el barómetro sano (lo usa el failsafe si el baro falla
 * después, y con baro como base del lazo). Solo cuando el baro dice que no sube ni baja, casi
 * nivelado y sin maniobra: u · cos φ · cos θ, corregido por lo que acelere (vertical / 1 g). */
static void aprender_flotar(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    if (!a->baro_ok || !a->baro_f_ini || !a->acel_f_ini || !isfinite(e->alabeo) || !isfinite(e->cabeceo)) return;
    if (!isfinite(a->h_despegue)) a->h_despegue = a->h_baro_f;   /* primer dato tras despegar */
    if (a->h_baro_f - a->h_despegue < FS_FLOTAR_ALTURA_M) return;
    /* R7F-03: versión menos exigente (cualquier inclinación < 35°, con maniobra) pero también con el
     * baro diciendo que no sube ni baja: el acelerador del piloto PROYECTADO en la vertical. */
    if (fabsf(a->vz_baro) < 2.0f * FS_FLOTAR_VZ_MS && fabsf(e->alabeo) < 35.0f && fabsf(e->cabeceo) < 35.0f) {
        const float d2rp = 3.14159265f / 180.0f;
        float up = acotar(e->acelerador, 0.0f, 1.0f) * cosf(e->alabeo * d2rp) * cosf(e->cabeceo * d2rp);
        if (up > 0.05f) {
            if (a->t_proy_s <= 0.0f) a->flotar_proy = up;
            else a->flotar_proy += (up - a->flotar_proy) * (dt_s / (FS_FLOTAR_TAU_S + dt_s));
            a->t_proy_s += dt_s;
        }
    }
    if (fabsf(a->vz_baro) > FS_FLOTAR_VZ_MS || fabsf(a->vz_f) > FS_FLOTAR_VZ_MS) return;
    if (fabsf(e->alabeo) > FS_FLOTAR_INCL_GRADOS || fabsf(e->cabeceo) > FS_FLOTAR_INCL_GRADOS) return;
    if (a->giro_f > FS_FLOTAR_GIRO_DPS) return;
    const float d2r = 3.14159265f / 180.0f;
    float u = acotar(e->acelerador, 0.0f, 1.0f) * cosf(e->alabeo * d2r) * cosf(e->cabeceo * d2r);
    float ref = a->ref_aire > 0.0f ? a->ref_aire : cero_acel(a);
    float k_acel = acotar(a->acel_lento / ref, 0.9f, 1.1f);
    u /= k_acel;
    if (!(u > 0.05f) || !(u <= 1.0f)) return;
    if (a->t_flotar_s <= 0.0f) a->flotar_aprendido = u;
    else a->flotar_aprendido += (u - a->flotar_aprendido) * (dt_s / (FS_FLOTAR_TAU_S + dt_s));
    a->t_flotar_s += dt_s;
}

/* en_aire: hubo evidencia de estar en el aire (se olvida el indicio de contacto); si solo no
 * confirmó, el indicio queda y se vuelve a sondear tras FS_SONDA_ESPERA_S. */
static void abortar_sonda(armado_t *a, bool en_aire)
{
    a->fs_sonda = false;
    if (en_aire) a->fs_contacto = false;
    a->fs_t_sin_sonda_s = 0.0f;
    a->en_vuelo = true;   /* vuelve el airmode; el lazo sube el acelerador */
}

/* Sonda de suelo (R3F-01/03, R4F-02). Recorta el acelerador del lazo y decide. Devuelve el
 * acelerador a usar, o -1 si desarmó. */
static float sonda_suelo(armado_t *a, float acel, float dt_s)
{
    const float ref = a->fs_ref;
    if (!a->fs_sonda) {
        bool por_indicio = a->fs_contacto && a->fs_t_sin_sonda_s >= FS_SONDA_ESPERA_S;
        if (!a->acel_f_ini || !(por_indicio || a->fs_t_sin_sonda_s >= FS_SONDA_PERIODO_S)) return acel;
        a->fs_sonda = true;
        a->fs_sonda_u = a->acelerador_failsafe;   /* el que llevaba: desde ahí solo baja */
        /* Piso relativo a lo que lo sostenía (R4F-02): en el aire siempre es medio empuje. */
        a->fs_sonda_piso = FS_SONDA_PISO * (a->acelerador_failsafe < ref ? a->acelerador_failsafe : ref);
        /* R6: sin barómetro, más hondo. Quieto dentro de una corriente ascendente que lo sostiene a
         * medio empuje, el acelerómetro lee 1 g como apoyado; al seguir bajando el empuje, en el
         * aire se ve la falta (cae hasta que el arrastre lo equilibra de nuevo) y en tierra no. */
        if (a->fs_sb) a->fs_sonda_piso *= FS_SONDA_PISO_SB / FS_SONDA_PISO;
        a->fs_sonda_t_s = 0.0f;
        a->fs_sonda_apoyado_s = 0.0f;
        a->fs_sonda_sin_conf_s = 0.0f;
        a->fs_sonda_vz0 = a->vz_f;
        a->fs_sonda_vzb0 = a->vz_baro;
        a->fs_sonda_h0 = a->baro_ok ? a->baro_ultimo : NAN;   /* crudo: un golpe no lo mueve */
    }
    a->fs_sonda_t_s += dt_s;
    const float piso = a->fs_sonda_piso;
    a->fs_sonda_u -= FS_SONDA_RAMPA * ref * dt_s;
    if (a->fs_sonda_u < piso) a->fs_sonda_u = piso;
    if (acel > a->fs_sonda_u) acel = a->fs_sonda_u;

    /* En el aire, con menos empuje la vertical baja YA (antes de que el arrastre crezca):
     *  - respecto al cero de tierra: apoyado lee >= 1 g; en el aire, ~ acelerador / flotar;
     *  - respecto al "1 g en vuelo" (sin indicio de contacto): en el aire baja con el empuje;
     *    apoyado no (R4F-02: un acelerómetro con error de escala o vibración no lo engaña);
     *  - con barómetro (solo él, sin el acelerómetro): bajando o bajó más de 1.5 m. */
    const float x = a->acel_lento / cero_acel(a);
    const float r = a->acel_lento / ref_vuelo(a);
    /* (la velocidad del barómetro va con ~1 s de retraso: justo tras un impacto todavía "baja";
     * por eso se compara con la del inicio o se espera FS_SONDA_S) */
    bool baja = a->baro_ok && ((isfinite(a->fs_sonda_h0) && a->fs_sonda_h0 - a->baro_ultimo > FS_SONDA_BAJA_M) ||
                               a->vz_baro < a->fs_sonda_vzb0 - FS_SONDA_VZ_MS ||
                               (a->fs_sonda_t_s > 1.5f * FS_SONDA_S && a->vz_baro < -FS_SONDA_VZ_MS));
    /* R5F-02: la razón al "1 g en vuelo" solo si ese no quedó muy sobre el cero de tierra (tras
     * un vuelo inclinado o con el Kalman desviado, apoyado daría r < FS_SONDA_RAZON_MIN siempre).
     * Si quedó alto, con barómetro manda él (una caída se ve en "baja"); sin barómetro se
     * mantiene: puede ser vibración rectificada y en el aire es la única defensa. */
    bool usar_r = ref_vuelo(a) <= FS_SONDA_REF_MAX * cero_acel(a) || !a->baro_ok;
    bool en_aire = !a->acel_f_ini || x < FS_SONDA_CAIDA_G || (!a->fs_contacto && usar_r && r < FS_SONDA_RAZON_MIN) || baja;
    if (en_aire || a->fs_sonda_t_s > FS_SONDA_MAX_S) {
        abortar_sonda(a, true);
        return acel;
    }
    /* Apoyado: TODO a la vez. Subiendo (corriente ascendente con medio empuje: el acelerómetro
     * vuelve a 1 g) no vale: el barómetro o el acelerómetro integrado lo ven subir. Sin
     * barómetro, tras un impacto (la velocidad se puso en 0 ahí) se mira lo que SUBIÓ desde que
     * llegó al piso, porque el sesgo que quede hace derivar la integral en el suelo. */
    bool en_piso = acel <= piso + 0.02f * ref;
    if (!en_piso) a->fs_sonda_vz0 = a->vz_f;
    bool sube;
    if (a->baro_ok) sube = a->vz_baro > FS_SONDA_SUBE_MS || a->vz_f > FS_SONDA_SUBE_MS;
    else sube = a->vz_f - a->fs_sonda_vz0 > FS_SONDA_SUBE_REL_MS || (!a->fs_contacto && a->vz_f > FS_SONDA_SUBE_SB_MS);
    /* (R6: sin baro vz_f arrastra un error de ~0.5 m/s tras volar: se mira lo que SUBIÓ desde que
     * llegó al piso o, en absoluto, un margen mayor; una corriente que lo sostiene a medio empuje
     * lee 1 g como apoyado y solo la delata lo que subió) */
    /* (la cota de rebote vale respecto al cero de tierra o al "1 g en vuelo": con mucha
     * vibración rectificada, apoyado lee lo mismo que flotando) */
    bool quieto = x <= FS_SONDA_GOLPE_G || r <= 1.0f + (FS_SONDA_GOLPE_G - 1.0f) * 0.5f;
    bool apoyado = quieto && a->giro_f < FS_SONDA_GIRO_DPS && !sube;
    if (apoyado && en_piso) a->fs_sonda_apoyado_s += dt_s;
    else a->fs_sonda_apoyado_s = 0.0f;
    /* En el piso sin confirmar: se aborta y el lazo sube el acelerador (no se queda cayendo). */
    if (en_piso && !apoyado) {
        a->fs_sonda_sin_conf_s += dt_s;
        if (a->fs_sonda_sin_conf_s >= FS_SONDA_CONFIRMA_S) {
            abortar_sonda(a, false);
            return acel;
        }
    }
    /* R3F-10: apoyado, sin airmode (el mezclador deja de "enderezarlo" contra el suelo). */
    if (a->fs_sonda_apoyado_s > 0.2f) a->en_vuelo = false;
    if (a->fs_sonda_apoyado_s >= FS_SONDA_S) {
        pasar_a_desarmado(a, "failsafe: en tierra (sonda)");
        return -1.0f;
    }
    return acel;
}

/* Un paso del FAILSAFE. Devuelve el acelerador, o -1 si desarmó.
 *
 * Criterio (R2F-01 + R3 + R4, coordinador): ante la duda el dron termina DESARMADO EN EL SUELO,
 * sin desarmar nunca en el aire y sin quedarse girando en tierra.
 *   - Entrada (R4F-01/03): FS_RETENCION_S en el flotar del piloto; la media del acelerómetro
 *     vertical ahí es el "1 g en vuelo" (sesgo inicial del lazo de velocidad).
 *   - Descenso: lazo de velocidad vertical (estimar_vertical). CON barómetro: complementario de
 *     3.er orden (estima el sesgo), 1.5 m/s alto y 0.5 m/s cerca del suelo, y puede frenar hasta
 *     1.2 x flotar. SIN barómetro: el acelerómetro solo no da una velocidad absoluta, así que el
 *     lazo se mueve en la banda [0.90, 0.97] x flotar retenido: no puede subir (R4F-03) ni
 *     soltarlo; tras 45 s el techo baja hasta 0.92 (siempre termina abajo). Sin acelerómetro
 *     ni barómetro: lazo abierto a factor x flotar (como antes).
 *   - Desarme: SOLO la SONDA (R4F-07: el LiDAR bajo ya no desarma solo, es indicio): con el
 *     acelerador a la mitad de lo que llevaba, la vertical sigue en 1 g (respecto al cero de tierra
 *     y al de vuelo), sin giro, sin subir ni bajar, 1 s seguido. En el aire eso es imposible (a
 *     medio empuje la vertical es 0.5 g). Se sondea al primer indicio (golpe, LiDAR cerca o que se
 *     queda ciego tras leer cerca, failsafe tras aterrizar) y, sin indicio, cada 10 s; en el aire
 *     se aborta en < 1 s y el lazo vuelve a subir el acelerador. Sin acelerómetro (no pasa en el
 *     firmware): LiDAR bajo o barómetro quieto con el acelerador bajo.
 *   - Con indicio de contacto el acelerador nunca pasa de flotar (no "brinca", R3F-02). */
static float paso_failsafe(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    const ajustes_armado_t *c = &a->ajustes;
    a->t_failsafe_s += dt_s;
    const bool acel_ok = a->acel_f_ini;
    const bool lidar = e->lidar_valido && isfinite(e->suelo_m);

    /* ---- retención inicial (vuelo corto): mide el "1 g en vuelo" ---- */
    if (a->fs_retencion) {
        if (acel_ok && isfinite(e->acel_g)) {
            a->fs_ret_suma += e->acel_g;
            a->fs_ret_n++;
        }
        /* R5F-03: un LiDAR bajo (o una lectura espuria) no la corta antes de FS_RET_MIN_S. */
        bool indicio = lidar && e->suelo_m < 2.0f * c->suelo_lidar_m && a->t_failsafe_s >= FS_RET_MIN_S;
        if (a->t_failsafe_s < FS_RETENCION_S && acel_ok && !indicio) {
            a->acelerador_failsafe = a->fs_u_ret;
            return a->fs_u_ret;
        }
        a->fs_retencion = false;
        const float cero = cero_acel(a);
        const bool suficiente = (float)a->fs_ret_n * LAZO_DT_S >= FS_RET_MIN_S * 0.999f;
        const float media = a->fs_ret_n > 0 ? a->fs_ret_suma / (float)a->fs_ret_n : 0.0f;
        /* La media es el "1 g en vuelo" (flotaba con el acelerador del piloto). R5F-03: con menos
         * de FS_RET_MIN_S de muestras, el cero de tierra. */
        if (acel_ok && suficiente && media > 0.5f * cero && media < 2.5f * cero) a->fs_acel_ref = media;
        else a->fs_acel_ref = 0.0f;
        a->vz_sesgo = acotar(FS_G * (ref_vuelo(a) / cero - 1.0f), -VZ_SESGO_MAX, VZ_SESGO_MAX);
        if (!a->baro_ok) a->vz_f = 0.0f;   /* flotaba: sin barómetro no hay otra referencia */
        a->fs_integral = a->fs_ref;
    }
    if (!a->fs_sonda) a->fs_t_sin_sonda_s += dt_s;

    /* R7F-04: velocidad vertical del LiDAR (frena sin baro cerca del suelo). */
    /* R8F-02: solo con lecturas NUEVAS (el LiDAR da 100 Hz) y descartando saltos imposibles (follaje,
     * un techo que aparece): un salto reinicia la referencia y pide FS_SB_LIDAR_COH lecturas
     * coherentes antes de volver a frenar. */
    if (!lidar) {
        a->vz_lidar = 0.0f;
        a->lidar_prev = NAN;
        a->lidar_coh = 0;
    } else if (!isfinite(a->lidar_prev)) {
        a->lidar_prev = e->suelo_m;
        a->lidar_dt = 0.0f;
        a->lidar_coh = 0;
    } else {
        a->lidar_dt += dt_s;
        if (e->suelo_m != a->lidar_prev) {
            float d = e->suelo_m - a->lidar_prev;
            float vl = d / a->lidar_dt;
            if (fabsf(d) > FS_SB_LIDAR_SALTO_M || !isfinite(vl) || fabsf(vl) > FS_SB_LIDAR_VMAX_MS) {
                a->lidar_coh = 0;   /* salto imposible: nueva referencia, sin tocar vz_lidar */
            } else {
                a->vz_lidar += (vl - a->vz_lidar) * (a->lidar_dt / (FS_TAU_VZ_LIDAR_S + a->lidar_dt));
                if (a->lidar_coh < 1000u) a->lidar_coh++;
            }
            a->lidar_prev = e->suelo_m;
            a->lidar_dt = 0.0f;
        }
    }
    /* R7F-05: tiempo sin baro dentro de un failsafe que lo tenía (gracia antes de la bajada fija). */
    if (a->baro_ok) {
        a->fs_sin_baro_s = 0.0f;
        a->fs_baro_visto = true;
    } else {
        a->fs_sin_baro_s += dt_s;
    }
    const bool gracia = !a->baro_ok && !a->fs_sb && !a->baro_falso && a->fs_baro_visto && a->fs_sin_baro_s < FS_BARO_GRACIA_S;

    /* ---- indicios de contacto ---- */
    /* (y sobre lo que da el propio acelerador: un escalón del lazo en el aire no es un golpe) */
    const float esperado = a->fs_ref > 0.0f ? ref_vuelo(a) * a->acelerador_failsafe / a->fs_ref : 0.0f;
    bool golpe = acel_ok && a->acel_f > ref_vuelo(a) + (FS_TOQUE_G - 1.0f) * cero_acel(a) &&
                 a->acel_f > esperado + (FS_TOQUE_G - 1.0f) * cero_acel(a);
    if (golpe) {
        a->fs_golpe_s += dt_s;
    } else {
        /* Fin de un golpe CORTO = impacto (se detuvo): indicio de contacto y, sin barómetro, la
         * velocidad integrada (que arrastra el error del descenso) vuelve a 0. Uno largo es una
         * corriente vertical o una maniobra, no el suelo (R4F-02). */
        if (a->fs_golpe_s > 0.0f && a->fs_golpe_s <= FS_GOLPE_MAX_S) {
            a->fs_contacto = true;
            if (!a->baro_ok) a->vz_f = 0.0f;
        }
        a->fs_golpe_s = 0.0f;
    }
    if (lidar) {
        if (e->suelo_m < 2.0f * c->suelo_lidar_m) a->fs_contacto = true;
        a->fs_lidar_cerca = e->suelo_m < FS_LIDAR_CERCA_M;
    } else if (a->fs_lidar_cerca) {
        a->fs_contacto = true;   /* dejó de medir justo tras leer < 0.5 m: zona ciega (< 10 cm) */
        a->fs_lidar_cerca = false;
    }

    /* ---- descenso ---- */
    float acel;
    if (!a->baro_ok && !acel_ok) {
        /* Sin nada que mida la velocidad: rampa (2 s) hasta el descenso abierto y se queda. */
        avanzar_rampa(a, a->fs_base, dt_s);
        acel = a->acelerador_failsafe;
        a->fs_integral = acel;
    } else if (gracia) {
        /* R7F-05: el baro faltó hace menos de FS_BARO_GRACIA_S: se mantiene el acelerador (no sube)
         * esperando que vuelva; si no vuelve, bajada fija. */
        acel = a->acelerador_failsafe < a->fs_integral ? a->acelerador_failsafe : a->fs_integral;
    } else if (!a->baro_ok || a->fs_sb) {
        /* R6: barómetro caído (en el aire; sin él no se arma en modo vuelo). Acelerador MONÓTONO
         * NO CRECIENTE (ver armado.h, FS_SB_*). Se queda así aunque el baro vuelva: subir de
         * nuevo por una lectura que ya falló una vez no vale el riesgo. */
        if (!a->fs_sb) {
            float cfg = c->acelerador_flotar;
            float base = a->fs_flotar_med > 0.0f ? a->fs_flotar_med : a->fs_ref;
            if (cfg > 0.0f && cfg < base) base = cfg;
            /* Ni el configurado ni el acelerador medio del piloto son un flotar MEDIDO (subiendo o en
             * crucero el piloto lleva de más; el dron puede pesar menos que lo configurado): sin
             * flotar aprendido con el baro, arranca más abajo. */
            float k0 = a->t_flotar_s >= FS_FLOTAR_MIN_S ? FS_SB_INICIO : FS_SB_INICIO_PILOTO;
            a->fs_sb_u0 = k0 * acotar(base, 0.05f, 1.0f);
            /* a mitad de un failsafe con baro: nunca por encima de lo que ya daba */
            a->fs_sb_u = a->t_failsafe_s > 2.0f * LAZO_DT_S ? fminf(a->fs_sb_u0, a->acelerador_failsafe) : a->fs_sb_u0;
            a->fs_ref = acotar(base, 0.05f, 1.0f);   /* referencia de la sonda y del golpe */
            a->fs_sb = true;
            fijar_motivo(a, "failsafe: sin barometro, bajada fija");
        }
        /* Subiendo con claridad (corriente ascendente; lo ve el acelerómetro) baja más rápido hasta
         * el piso: sigue siendo monótono, y el piso acota la bajada si vz_f se equivoca. */
        float ritmo = FS_SB_DECAE_POR_S * ((acel_ok && a->vz_f > FS_SUBE_MS) ? FS_SB_SUBE_X : 1.0f);
        a->fs_sb_u -= ritmo * a->fs_sb_u0 * dt_s;
        if (a->fs_sb_u < FS_SB_PISO_FRAC * a->fs_sb_u0) a->fs_sb_u = FS_SB_PISO_FRAC * a->fs_sb_u0;
        acel = a->fs_sb_u;
        a->fs_integral = acel;
        /* R7F-04: el LiDAR ve el suelo acercarse rápido: se frena con SU velocidad (no con una
         * estimación): solo mientras baja más rápido que FS_SB_LIDAR_VEL_MS, así no puede subir. */
        if (lidar && e->suelo_m < FS_SB_LIDAR_M && a->lidar_coh >= FS_SB_LIDAR_COH && a->vz_lidar < -FS_SB_LIDAR_VEL_MS &&
            !a->fs_sonda && !a->fs_contacto) {
            float kpl = FS_SB_LIDAR_KP * a->fs_ref / (FS_G * FS_TAU_LAZO_S);
            float u_fr = a->fs_sb_u + kpl * (-FS_SB_LIDAR_OBJ_MS - a->vz_lidar);
            float tope_l = a->fs_sb_u0;   /* R8F-02: nunca sobre el acelerador inicial de la bajada */
            if (u_fr > tope_l) u_fr = tope_l;
            if (u_fr > acel) acel = u_fr;
        }
    } else {
        /* PI de velocidad vertical con barómetro, ganancia escalada al acelerador de flotar:
         * dv/dt ≈ g * dacel / flotar. */
        float kp = a->fs_ref / (FS_G * FS_TAU_LAZO_S);
        float ki = kp / FS_TAU_I_S;
        /* R2F-01: por encima de 15 m se baja a 1.5 m/s; cerca del suelo, 0.5 m/s. */
        bool alto;
        if (lidar && e->suelo_m < ARMADO_FS_ALTURA_RAPIDA_M) alto = false;
        else if (a->h_ini) alto = a->h_f > ARMADO_FS_ALTURA_RAPIDA_M;
        else alto = true;
        float vel = alto ? c->failsafe_vel_bajada_alta : c->failsafe_vel_bajada;
        float error = -vel - a->vz_f;   /* > 0: baja demasiado rápido */
        /* R3F-02: por encima de flotar SOLO para frenar un descenso claramente más rápido que el
         * pedido, nunca con indicio de contacto (apoyado no "brinca"). R5F-04/R6F-06: la base es
         * el mayor entre el acelerador del piloto, el configurado y el flotar aprendido. */
        bool frenar = a->vz_f < -(vel + FS_FRENO_MARGEN_MS) && !a->fs_contacto && !a->fs_sonda;
        float base = a->fs_ref;
        if (c->acelerador_flotar > base) base = c->acelerador_flotar;
        if (a->t_flotar_s >= FS_FLOTAR_MIN_S && a->flotar_aprendido > base) base = a->flotar_aprendido;
        /* R6F-06: si el baro ve bajar más rápido que lo pedido de forma SOSTENIDA (no una ráfaga)
         * en el aire, el dron es más pesado de lo creído (o la batería cae): lo que el integrador
         * ya aprendió pasa a ser la base de este failsafe (hasta FS_MAX_SOBRE_FLOTAR x la inicial)
         * y no se recorta cada vez que deja de frenar. */
        if (a->vz_f < -vel && a->vz_baro < -(vel + FS_FRENO_MARGEN_MS) && !a->fs_contacto && !a->fs_sonda)
            a->fs_baja_s += dt_s;
        else
            a->fs_baja_s = 0.0f;
        if (a->fs_baja_s >= FS_BAJA_SOSTENIDA_S && a->fs_integral > a->fs_base_min)
            a->fs_base_min = fminf(a->fs_integral, FS_MAX_SOBRE_FLOTAR * base);
        if (a->fs_base_min > base) base = a->fs_base_min;
        float tope = (frenar ? FS_MAX_SOBRE_FLOTAR : 1.0f) * base;
        tope = acotar(tope, 0.0f, 1.0f);
        /* Subiendo con claridad (corriente ascendente: lo dicen el acelerómetro y el baro) el
         * integrador baja FS_SUBE_KI veces más rápido: el empuje de flotar lo sube con el aire. */
        float ki_x = (a->vz_f > FS_SUBE_MS && a->vz_baro > FS_SUBE_BARO_MS) ? FS_SUBE_KI : 1.0f;
        if (!a->fs_sonda && !(a->fs_contacto && error > 0.0f)) a->fs_integral += ki_x * ki * error * dt_s;
        /* R7F-01: piso (mitad del menor flotar conocido): un baro que se equivoca hacia arriba ya no
         * lleva el integrador a 0. Sin piso si el baro lo ve subir (corriente), en la sonda o apoyado. */
        float menor = a->fs_ref;
        if (c->acelerador_flotar > 0.0f && c->acelerador_flotar < menor) menor = c->acelerador_flotar;
        if (a->t_flotar_s >= FS_FLOTAR_MIN_S && a->flotar_aprendido < menor) menor = a->flotar_aprendido;
        float piso = (a->fs_sonda || a->fs_contacto || a->vz_baro > FS_SUBE_BARO_MS) ? 0.0f : FS_PISO_BARO_FRAC * menor;
        if (piso > tope) piso = tope;
        a->fs_integral = acotar(a->fs_integral, piso, tope);
        acel = acotar(a->fs_integral + kp * error, piso, tope);
    }

    /* ---- ¿en tierra? ---- */
    if (acel_ok) {
        /* R4F-07: con IMU el LiDAR bajo es indicio (arriba) y la sonda confirma: un arbusto, un
         * cultivo o una caja bajo el dron ya no lo desarman a su altura. */
        a->fs_t_suelo_lidar_s = 0.0f;
        acel = sonda_suelo(a, acel, dt_s);
        if (acel < 0.0f) return -1.0f;
    } else {
        /* Respaldo sin acelerómetro (en el firmware no pasa: sin IMU no se arma). */
        bool quieto = !a->baro_ok || fabsf(a->vz_f) < FS_BARO_QUIETO_MS;
        if (lidar && e->suelo_m < c->suelo_lidar_m && quieto) {
            a->fs_t_suelo_lidar_s += dt_s;
            if (a->fs_t_suelo_lidar_s >= FS_SUELO_LIDAR_S) {
                pasar_a_desarmado(a, "failsafe: en tierra (LiDAR)");
                return -1.0f;
            }
        } else {
            a->fs_t_suelo_lidar_s = 0.0f;
        }
        if (a->baro_ok && a->t_failsafe_s >= FAILSAFE_RAMPA_S && acel <= FS_SUELO_ACEL_FRAC * a->fs_ref &&
            fabsf(a->vz_f) < FS_BARO_QUIETO_MS) {
            /* Barómetro quieto con el acelerador muy bajo. */
            a->fs_t_suelo_baro_s += dt_s;
            if (a->fs_t_suelo_baro_s >= FS_SUELO_BARO_S) {
                pasar_a_desarmado(a, "failsafe: en tierra (barometro)");
                return -1.0f;
            }
        } else {
            a->fs_t_suelo_baro_s = 0.0f;
        }
    }
    a->acelerador_failsafe = acel;
    return acel;
}

/* Batería en vuelo (L6-07): aviso sostenido y, si es crítica, aterrizar. Devuelve false si
 * cambió el estado a DESARMADO (banco). */
static bool vigilar_bateria(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    if (!(e->v_celda >= 0.0f)) {   /* sin medida */
        a->t_bateria_aviso_s = a->t_bateria_critica_s = 0.0f;
        return true;
    }
    if (e->v_celda < BATERIA_V_CELDA_AVISO) {
        a->t_bateria_aviso_s += dt_s;
        if (a->t_bateria_aviso_s >= BATERIA_AVISO_S && !a->bateria_baja) {
            a->bateria_baja = true;   /* se queda hasta desarmar (el voltaje "se recupera" al bajar la carga) */
            if (a->estado == VUELO_ARMADO) fijar_motivo(a, "bateria baja: aterriza");
        }
    } else {
        a->t_bateria_aviso_s = 0.0f;
    }
    if (e->v_celda < BATERIA_V_CELDA_MIN) {
        a->t_bateria_critica_s += dt_s;
        if (a->t_bateria_critica_s >= BATERIA_CRITICA_S && a->ajustes.bateria_aterrizar &&
            a->estado == VUELO_ARMADO) {
            if (a->modo == MODO_BANCO) {
                pasar_a_desarmado(a, "banco: bateria critica");
                return false;
            }
            entrar_failsafe(a, e, "failsafe: bateria critica");
            return a->estado != VUELO_DESARMADO;
        }
    } else {
        a->t_bateria_critica_s = 0.0f;
    }
    return true;
}

/* |a| filtrada (vibración fuera; un golpe de verdad dura decenas de ms y pasa igual), |a|
 * lenta y giro filtrado. */
static void filtrar_acel(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    if (!e->acel_valida || !isfinite(e->acel_g)) {
        a->acel_f_ini = false;
        return;
    }
    float giro = isfinite(e->giro_dps) ? e->giro_dps : 1000.0f;
    if (!a->acel_f_ini) {
        a->acel_f = a->acel_lento = e->acel_g;
        a->giro_f = giro;
        a->acel_f_ini = true;
    } else {
        a->acel_f += (e->acel_g - a->acel_f) * (dt_s / (FS_TAU_ACEL_S + dt_s));
        a->acel_lento += (e->acel_g - a->acel_lento) * (dt_s / (FS_TAU_LENTO_S + dt_s));
        a->giro_f += (giro - a->giro_f) * (dt_s / (FS_TAU_LENTO_S + dt_s));
    }
}

/* Velocidad vertical (+ = sube) y altura del barómetro filtradas. Ver VZ_* en armado.h. */
static void estimar_vertical(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    /* Barómetro trabado (R3F-03): la media de ~9 lecturas de 24 bits nunca repite el mismo
     * float; si lo hace FS_BARO_CONGELADO_S seguidos, el dato no se usa. */
    bool baro = e->baro_valido && isfinite(e->altura_m);
    if (baro && e->altura_m == a->baro_ultimo) {
        a->baro_igual_s += dt_s;
    } else {
        a->baro_igual_s = 0.0f;
        a->baro_ultimo = baro ? e->altura_m : NAN;
    }
    /* R7F-01: congelado CON ruido (rango de 2 s < 4 mm): armado, queda caído hasta desarmar. */
    if (baro_vigia_paso(&a->baro_vigia, baro, e->altura_m, dt_s) && a->estado != VUELO_DESARMADO) a->baro_falso = true;
    /* R8F-05: baro intermitente: fracción del tiempo sin dato (media de FS_BARO_INTERMITENTE_TAU_S) en el
     * aire; si pasa de FS_BARO_INTERMITENTE_FRAC, caído hasta desarmar (la gracia de R7F-05 nunca
     * vencía y el lazo se reiniciaba en cada vuelta). */
    if (a->estado != VUELO_DESARMADO && a->despego) {
        float muerto = (baro && a->baro_igual_s < FS_BARO_CONGELADO_S) ? 0.0f : 1.0f;
        a->baro_muerto_ema += (muerto - a->baro_muerto_ema) * (dt_s / (FS_BARO_INTERMITENTE_TAU_S + dt_s));
        if (a->baro_muerto_ema > FS_BARO_INTERMITENTE_FRAC) a->baro_falso = true;
    }
    a->baro_ok = baro && a->baro_igual_s < FS_BARO_CONGELADO_S && !a->baro_falso;

    /* Velocidad SOLO del barómetro (la usa la sonda: no depende del acelerómetro). */
    if (a->baro_ok) {
        if (!a->baro_f_ini) {
            a->h_baro_f = e->altura_m;
            a->vz_baro = 0.0f;
            a->baro_f_ini = true;
        } else {
            float k = dt_s / (VZ_TAU_BARO_S + dt_s);
            float previo = a->h_baro_f;
            a->h_baro_f += (e->altura_m - a->h_baro_f) * k;
            a->vz_baro += ((a->h_baro_f - previo) / dt_s - a->vz_baro) * k;
        }
    } else {
        a->baro_f_ini = false;
        a->vz_baro = 0.0f;
    }

    if (a->estado == VUELO_ARMADO && !a->en_vuelo && !a->despego) {
        /* En el suelo antes de despegar: v = 0 y la vertical debe ser 1 g (calibra la escala). */
        a->vz_f = 0.0f;
        a->vz_sesgo = 0.0f;
        a->h_ini = false;
        if (a->acel_f_ini) {
            if (!(a->acel_cero > 0.0f)) a->acel_cero = a->acel_lento;
            a->acel_cero += (a->acel_lento - a->acel_cero) * (dt_s / (0.5f + dt_s));
        }
    }
    /* R4F-01: la entrada ya es la componente vertical (lineal en la vibración); aquí solo se
     * le resta el cero y el sesgo estimado. Durante la retención del failsafe se supone que
     * flota (aceleración 0): es justo lo que se está midiendo. */
    float av = 0.0f;
    if (a->acel_f_ini && !(a->estado == VUELO_FAILSAFE && a->fs_retencion))
        av = FS_G * (a->acel_f / cero_acel(a) - 1.0f) - a->vz_sesgo;
    if (a->baro_ok) {
        if (!a->h_ini) {
            a->h_f = e->altura_m;
            a->h_ini = true;
        }
        float err = e->altura_m - a->h_f;
        a->h_f += (a->vz_f + VZ_K1 * err) * dt_s;
        a->vz_f += (av + VZ_K2 * err) * dt_s;
        if (a->acel_f_ini) a->vz_sesgo = acotar(a->vz_sesgo - VZ_K3 * err * dt_s, -VZ_SESGO_MAX, VZ_SESGO_MAX);
    } else {
        a->h_ini = false;
        if (a->acel_f_ini) a->vz_f += (av - a->vz_f / VZ_FUGA_S) * dt_s;
        else a->vz_f = 0.0f;
    }
    if (!isfinite(a->vz_f)) a->vz_f = 0.0f;
    if (!isfinite(a->vz_sesgo)) a->vz_sesgo = 0.0f;
}

/* R2F-06: ARMADO, ya despegó, acelerador en 0 y evidencia de suelo durante 1 s -> se
 * considera aterrizado (en_vuelo = false): sin airmode el mezclador deja los 4 motores al
 * ralentí en vez de "enderezar" el dron contra una pendiente. Evidencia (sin veto):
 * LiDAR bajo el umbral, acelerómetro quieto en 1 g sin giro, o barómetro que no se
 * mueve. Veto: cayendo (|a| < 0.6 g), barómetro que se mueve > 0.3 m o LiDAR > 1 m.
 * R3F-08: a velocidad terminal el acelerómetro vuelve a 1 g; si con el acelerador en 0 se vio
 * caer (|a| < 0.85 g), la IMU sola ya no vale hasta un golpe (toque > 1.3 g). Y aunque se
 * equivocara, solo quita el airmode: un failsafe después NO desarma (ver entrar_failsafe). */
static void detectar_tierra(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    if (e->acelerador > 0.0f) {
        a->tierra_s = 0.0f;
        a->tierra_caida = false;
        return;
    }
    if (a->acel_f_ini && a->acel_f < TIERRA_CAIDA_G) a->tierra_caida = true;
    if (a->acel_f_ini && a->acel_f > FS_TOQUE_G) a->tierra_caida = false;
    bool baro = e->baro_valido && isfinite(e->altura_m);
    bool lidar = e->lidar_valido && isfinite(e->suelo_m);
    if (a->tierra_s == 0.0f && baro) a->tierra_alt_ref = e->altura_m;
    bool veto = (a->acel_f_ini && a->acel_f < FS_CAIDA_G) || (lidar && e->suelo_m > 1.0f) ||
                (baro && fabsf(e->altura_m - a->tierra_alt_ref) > TIERRA_BARO_M);
    bool acel_tierra = a->acel_f_ini && !a->tierra_caida && fabsf(a->acel_f / cero_acel(a) - 1.0f) < FS_QUIETO_ACEL_G &&
                       isfinite(e->giro_dps) && e->giro_dps < FS_QUIETO_GIRO_DPS;
    bool evidencia = (lidar && e->suelo_m < a->ajustes.suelo_lidar_m) || acel_tierra || baro;
    if (!veto && evidencia) {
        a->tierra_s += dt_s;
        if (a->tierra_s >= TIERRA_ARMADO_S) {
            a->en_vuelo = false;
            a->tierra_s = 0.0f;
            /* R8F-04: aterrizó armado con evidencia física (un toque visto en el acelerómetro y apoyo
             * quieto después, o LiDAR en el suelo): se borra la marca de despegue, así R7F-02 vuelve a
             * pedir el baro sano antes de otro despegue. Sin toque (podría ser la terminal en el aire,
             * R3F-08) o con solo el baro como evidencia, no. */
            if ((acel_tierra && a->toque_visto) || (lidar && e->suelo_m < a->ajustes.suelo_lidar_m)) a->despego = false;
        }
    } else {
        a->tierra_s = 0.0f;
    }
}

float armado_paso(armado_t *a, const entradas_armado_t *e, float dt_s)
{
    /* L6-11: un dt inválido (0, negativo, NaN o enorme) congelaba el failsafe o desarmaba
     * al instante: se usa el paso nominal del lazo. */
    if (!(dt_s > 0.0f) || dt_s > 0.1f) dt_s = LAZO_DT_S;
    filtrar_acel(a, e, dt_s);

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

    /* ¿Despegó? Con menos de CONTROL_ACELERADOR_MIN_INTEGRAL (0.15) ningún dron sensato
     * sale del suelo: por debajo, un failsafe no tiene nada que aterrizar. */
    if (a->estado == VUELO_ARMADO && e->acelerador >= 0.15f) {
        if (!a->despego) a->toque_visto = false;
        a->en_vuelo = a->despego = true;
    }
    /* R8F-04: un toque (pico de la vertical) en el aire tras despegar: evidencia de aterrizaje. */
    if (a->estado == VUELO_ARMADO && a->despego && a->acel_f_ini && a->acel_f > FS_TOQUE_G * cero_acel(a)) a->toque_visto = true;
    /* R5F-01: solo con palancas frescas (con el enlace atrasado el dron ya se nivela y acelera). */
    const bool fresco = e->enlace_autorizado && e->ms_sin_control < FS_REF_FRESCO_MS;
    if (a->estado == VUELO_ARMADO && a->en_vuelo && fresco) {
        /* Media del acelerador del piloto en el aire: su "flotar" para el failsafe (R4F-02/03). */
        float u = acotar(e->acelerador, 0.0f, 1.0f);
        if (a->t_vuelo_s <= 0.0f) a->u_piloto_f = u;
        else a->u_piloto_f += (u - a->u_piloto_f) * (dt_s / (FS_TAU_PILOTO_S + dt_s));
        /* R8F-03: y SIEMPRE (con o sin baro) la misma media proyectada en la vertical (cos φ cos θ del
         * Kalman): en crucero el piloto lleva de más; la proyección no. */
        if (isfinite(e->alabeo) && isfinite(e->cabeceo) && fabsf(e->alabeo) < 60.0f && fabsf(e->cabeceo) < 60.0f) {
            const float d2r = 3.14159265f / 180.0f;
            float up = u * cosf(e->alabeo * d2r) * cosf(e->cabeceo * d2r);
            if (a->t_vuelo_s <= 0.0f) a->u_proy_f = up;
            else a->u_proy_f += (up - a->u_proy_f) * (dt_s / (FS_TAU_PILOTO_S + dt_s));
        }
        a->t_vuelo_s += dt_s;
    }
    estimar_vertical(a, e, dt_s);
    if (a->estado == VUELO_ARMADO && a->en_vuelo && fresco) {
        actualizar_ref_aire(a, e, dt_s);
        aprender_flotar(a, e, dt_s);
    }
    if (a->estado == VUELO_ARMADO && a->en_vuelo) detectar_tierra(a, e, dt_s);

    /* 3) Batería. */
    if (!vigilar_bateria(a, e, dt_s)) return 0.0f;

    /* 4) Enlace perdido. */
    bool enlace_caido = !e->enlace_autorizado;
    bool control_perdido = e->ms_sin_control > CONTROL_PERDIDO_MS;
    if (a->modo == MODO_BANCO) {
        /* En la mesa no hay nada que "aterrizar": se desarma de inmediato (el acelerador
         * está limitado por debajo de flotar, L6-05). En banco se puede armar sin
         * palancas, así que el silencio de palancas solo cuenta si el acelerador ya se
         * subió con ellas. Con acelerador 0 queda el ralentí (se apaga solo a los 10 s). */
        if (enlace_caido) {
            pasar_a_desarmado(a, "banco: enlace caido");
            return 0.0f;
        }
        if (control_perdido && e->acelerador > 0.0f) {
            pasar_a_desarmado(a, "banco: sin control 1 s");
            return 0.0f;
        }
    } else if (a->estado == VUELO_ARMADO && (enlace_caido || control_perdido)) {
        if (!entrar_failsafe(a, e, enlace_caido ? "failsafe: enlace caido" : "failsafe: sin control 1 s")) {
            return 0.0f;
        }
        /* sigue abajo, en el caso FAILSAFE, en este mismo paso */
    } else if (a->estado == VUELO_ARMADO && e->geocerca_motivo) {
        /* Fuera de la geocerca, sobre la altura máxima o sin fix en misión: el mismo
         * descenso vertical controlado que con el enlace caído (contratos_mapa.md §7). */
        if (!entrar_failsafe(a, e, e->geocerca_motivo)) return 0.0f;
    }

    if (a->estado == VUELO_FAILSAFE) {
        float acel = paso_failsafe(a, e, dt_s);
        return acel < 0.0f ? 0.0f : acel;
    }

    /* 5) ARMADO normal: 10 s con el acelerador en 0 = se olvidó armado en el suelo. */
    if (e->acelerador <= 0.0f) {
        a->ms_ralenti += (uint32_t)(dt_s * 1000.0f + 0.5f);
        if (a->ms_ralenti >= DESARMAR_RALENTI_MS) {
            pasar_a_desarmado(a, "10 s en ralenti");
            return 0.0f;
        }
    } else {
        a->ms_ralenti = 0;
    }
    return armado_limitar_acelerador(a, e->acelerador);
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

bool armado_en_vuelo(const armado_t *a)
{
    return armado_motores_activos(a) && a->en_vuelo;
}

bool armado_reiniciar_pid(estado_vuelo_t previo, estado_vuelo_t nuevo)
{
    if (previo == nuevo) return false;
    if (previo == VUELO_ARMADO && nuevo == VUELO_FAILSAFE) return false;   /* L6-10 */
    return true;
}
