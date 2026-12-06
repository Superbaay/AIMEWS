/*
 * banco.c — pruebas de banco (probar_motor, calibrar_esc) con el dron DESARMADO. Ver banco.h.
 * C puro: se prueba en la PC (test/prueba_banco.c).
 */
#include "banco.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "mezclador.h"   /* mezclador_rampa */

static void motivo(banco_t *b, const char *texto)
{
    snprintf(b->motivo, sizeof(b->motivo), "%s", texto ? texto : "");
    b->cambios++;
}

static bool volteado(const banco_entradas_t *e)
{
    /* NaN cuenta como volteado: sin ángulo fiable no se gira nada. */
    return !(fabsf(e->alabeo) <= DESARMAR_INCLINACION) || !(fabsf(e->cabeceo) <= DESARMAR_INCLINACION);
}

static bool bateria_conectada(const banco_entradas_t *e)
{
    return e->v_bateria > BANCO_BATERIA_V_PRESENTE;
}

void banco_iniciar(banco_t *b, uint32_t cal_max_s)
{
    memset(b, 0, sizeof(*b));
    b->motor = -1;
    for (int i = 0; i < NUM_MOTORES; i++) b->salida_us[i] = ESC_US_PARADO;
    b->cal_max_s = cal_max_s > 0u ? cal_max_s : 10u;
}

bool banco_activo(const banco_t *b)
{
    return b->calibrando || b->motor >= 0;
}

static void detener(banco_t *b, const char *texto)
{
    bool habia = banco_activo(b);
    b->calibrando = false;
    /* min_hecho NO se borra: si "min" acabó por tiempo o por perder el enlace, la batería
     * sigue conectada y un "max" pondría los motores A FONDO. Solo "fin" lo borra. */
    b->motor = -1;
    for (int i = 0; i < NUM_MOTORES; i++) b->salida_us[i] = ESC_US_PARADO;   /* corte inmediato */
    if (habia && texto) motivo(b, texto);
}

void banco_parar(banco_t *b, const char *texto)
{
    detener(b, texto);
}

/* R4F-04: tarea_vuelo la llama con los motores ARMADOS (armado o vuelo): la batería está puesta,
 * así que un "max" sin ADC ya no se acepta en este arranque (los ESC armados lo tomarían como
 * acelerador a fondo, con hélices). */
void banco_cancelar(banco_t *b, const char *texto)
{
    detener(b, texto);
    b->bateria_vista = true;
}

/* Lo común a los dos comandos (salvo "fin"). */
static bool comprobar(banco_t *b, const banco_entradas_t *e, const char *accion)
{
    char m[48];
    if (!e->permitido) {
        snprintf(m, sizeof(m), "%s: solo banco, desarmado y con enlace", accion);
        motivo(b, m);
        return false;
    }
    if (!e->imu_lista) {
        /* L6-12: durante la calibración del giro un motor girando estropea el bias, y sin
         * IMU no hay corte por volteo. */
        snprintf(m, sizeof(m), "%s: IMU no lista", accion);
        motivo(b, m);
        return false;
    }
    if (volteado(e)) {
        snprintf(m, sizeof(m), "%s: dron volteado", accion);
        motivo(b, m);
        return false;
    }
    return true;
}

bool banco_probar_motor(banco_t *b, const banco_entradas_t *e, int indice, uint16_t us, int64_t ahora_us)
{
    if (!comprobar(b, e, "probar_motor")) return false;
    if (b->calibrando) {
        motivo(b, "probar_motor: calibrando ESC");
        return false;
    }
    if (indice < 0 || indice >= NUM_MOTORES) {
        motivo(b, "probar_motor: motor 1..4");
        return false;
    }
    if (us < ESC_US_PARADO) us = ESC_US_PARADO;
    if (us > BANCO_MOTOR_US_MAX) us = BANCO_MOTOR_US_MAX;   /* = ESC_US_MAXIMO (pedido del usuario) */
    if (b->motor >= 0 && b->motor != indice) {
        /* Cambiar de motor: el anterior se corta ya (no queda girando con su rampa). */
        b->salida_us[b->motor] = ESC_US_PARADO;
    }
    b->motor = indice;
    b->bateria_vista = true;   /* para que gire, la batería está puesta */
    b->motor_us = us;
    b->motor_hasta_us = ahora_us + (int64_t)BANCO_MOTOR_TIMEOUT_MS * 1000;
    char m[48];
    snprintf(m, sizeof(m), "probar_motor M%d a %u us", indice + 1, (unsigned)us);
    motivo(b, m);
    return true;
}

bool banco_calibrar(banco_t *b, const banco_entradas_t *e, banco_cal_t paso, int64_t ahora_us)
{
    if (paso == BANCO_CAL_FIN) {
        /* "fin" siempre se acepta: terminar nunca es peligroso. */
        b->calibrando = false;
        b->min_hecho = false;
        motivo(b, "calibrar_esc: fin");
        return true;
    }
    if (paso != BANCO_CAL_MAX && paso != BANCO_CAL_MAX_CONFIRMADO && paso != BANCO_CAL_MIN) {
        motivo(b, "calibrar_esc: paso desconocido");
        return false;
    }
    if (!comprobar(b, e, "calibrar_esc")) return false;

    if (paso == BANCO_CAL_MAX || paso == BANCO_CAL_MAX_CONFIRMADO) {
        if (b->calibrando && b->calibrar_us == ESC_US_MAXIMO) {
            /* Repetido (doble clic, reenvío): sigue igual y NO renueva el tiempo. */
            motivo(b, "calibrar_esc: ya en max");
            return true;
        }
        if (b->min_hecho) {
            /* L6-02: tras "min" los ESC ya tienen batería y armaron; un "max" ahora los
             * pondría A FONDO. Hay que cerrar con "fin" y empezar de nuevo. */
            motivo(b, "calibrar_esc: tras min manda fin");
            return false;
        }
        if (bateria_conectada(e)) {
            /* El orden correcto es "max" con la batería DESconectada y luego conectarla. */
            motivo(b, "desconecta la bateria antes de calibrar");
            return false;
        }
        /* R2F-04 / R3F-04: sin medida de batería (ADC apagado) no hay forma de saber si ya
         * está conectada, y con ella puesta "max" deja los 4 motores a fondo. Sin medida:
         *   - si en este arranque ya hubo "min", probar_motor o motores ARMADOS (armado o vuelo,
         *     R4F-04) la batería estuvo puesta ("fin" NO borra esto): rechazado, hay que
         *     desconectarla y reiniciar el dron;
         *   - exige la confirmación explícita del panel ("bateria_desconectada": true);
         *   - UNA vez por arranque y con tope corto (BANCO_CAL_MAX_SIN_MEDIDA_S). */
        bool sin_medida = !(e->v_bateria >= 0.0f);
        if (sin_medida && b->bateria_vista) {
            motivo(b, "calibrar_esc: bateria vista: reinicia sin ella");
            return false;
        }
        if (sin_medida && paso != BANCO_CAL_MAX_CONFIRMADO) {
            motivo(b, "calibrar_esc: falta bateria_desconectada");
            return false;
        }
        if (sin_medida && b->max_sin_medida_usado) {
            motivo(b, "calibrar_esc: sin ADC, reinicia para repetir");
            return false;
        }
        uint32_t tope_s = b->cal_max_s;
        if (sin_medida) {
            b->max_sin_medida_usado = true;
            if (tope_s > BANCO_CAL_MAX_SIN_MEDIDA_S) tope_s = BANCO_CAL_MAX_SIN_MEDIDA_S;
        }
        b->motor = -1;
        b->calibrando = true;
        b->calibrar_us = ESC_US_MAXIMO;
        b->calibrar_hasta_us = ahora_us + (int64_t)tope_s * 1000000;
        motivo(b, sin_medida ? "calibrar_esc: max 5 s (bateria sin medir!)" : "calibrar_esc: max (2000 us)");
        return true;
    }

    /* MIN */
    b->motor = -1;
    b->calibrando = true;
    b->min_hecho = true;
    b->bateria_vista = true;   /* "min" = los ESC tienen batería (no lo borra "fin") */
    b->calibrar_us = ESC_US_PARADO;
    b->calibrar_hasta_us = ahora_us + (int64_t)BANCO_CAL_MIN_S * 1000000;
    motivo(b, "calibrar_esc: min (1000 us)");
    return true;
}

bool banco_paso(banco_t *b, const banco_entradas_t *e, int64_t ahora_us, uint16_t paso_rampa_us,
                uint16_t us[NUM_MOTORES])
{
    if (banco_activo(b)) {
        if (!e->permitido) {
            detener(b, "banco: cancelado");
        } else if (!e->imu_lista) {
            detener(b, "banco: IMU no lista");
        } else if (volteado(e)) {
            /* L6-06: el dron se soltó o se volcó con un motor girando: se corta ya. */
            detener(b, "banco: volteo > 60 grados");
        } else if (b->calibrando && ahora_us > b->calibrar_hasta_us) {
            detener(b, "calibrar_esc: tiempo agotado");
        } else if (b->motor >= 0 && ahora_us > b->motor_hasta_us) {
            /* Se apaga solo: si el panel deja de repetir el comando, el motor para. */
            detener(b, "probar_motor: fin (3 s)");
        }
    }

    uint16_t objetivo[NUM_MOTORES];
    for (int i = 0; i < NUM_MOTORES; i++) objetivo[i] = ESC_US_PARADO;
    if (b->calibrando) {
        for (int i = 0; i < NUM_MOTORES; i++) objetivo[i] = b->calibrar_us;
    } else if (b->motor >= 0) {
        objetivo[b->motor] = b->motor_us;
    }

    const uint16_t paso = paso_rampa_us ? paso_rampa_us : (uint16_t)BANCO_PASO_RAMPA_DEFECTO;
    bool alguno = false;
    for (int i = 0; i < NUM_MOTORES; i++) {
        b->salida_us[i] = mezclador_rampa(b->salida_us[i], objetivo[i], paso);
        us[i] = b->salida_us[i];
        if (us[i] != ESC_US_PARADO) alguno = true;
    }
    return alguno;
}
