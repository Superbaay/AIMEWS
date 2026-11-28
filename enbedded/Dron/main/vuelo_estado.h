/*
 * vuelo_estado — lo que comparten el núcleo 0 (enlace: WiFi, JSON) y el núcleo 1
 * (tarea_vuelo a 1 kHz). Como estado_dron.h del ejemplo: secciones críticas
 * cortas (spinlock) que solo copian números.
 *
 * DUEÑO DE LA INTERFAZ: coordinador (Fase 0). Implementa C-HW en vuelo_estado.c.
 * Lo usa D-ENLACE (enlace_api.c, ota_dron.c).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "contratos.h"

/* ---- Comandos núcleo 0 -> núcleo 1 (cola; los atiende tarea_vuelo al inicio de cada ms) ---- */
typedef enum {
    CMD_ARMAR = 0,
    CMD_DESARMAR,
    CMD_PARO,               /* corte inmediato a 1000 us, sin rampa */
    CMD_MODO,               /* dato.modo; solo DESARMADO */
    CMD_PID,                /* dato.pid (las 5 ganancias ya validadas por enlace) */
    CMD_EMPUJE,             /* dato.tabla */
    CMD_PROBAR_MOTOR,       /* dato.motor: banco + DESARMADO; se apaga solo a los BANCO_MOTOR_TIMEOUT_MS */
    CMD_CALIBRAR_ESC,       /* dato.calibrar: banco + DESARMADO */
} tipo_comando_t;

typedef enum { CAL_MAX = 0, CAL_MIN, CAL_FIN } paso_calibracion_t;

typedef struct {
    tipo_comando_t tipo;
    union {
        modo_t modo;
        ganancias_pid_t pid[NUM_EJES_PID];
        tabla_empuje_t tabla;
        struct { uint8_t indice; uint16_t us; } motor;   /* indice 0..3 = M1..M4 */
        paso_calibracion_t calibrar;
    } dato;
} comando_vuelo_t;

/* No bloquea. false si la cola está llena (el enlace responde error). */
bool vuelo_enviar_comando(const comando_vuelo_t *cmd);

/* ---- Palancas y enlace (núcleo 0 escribe, núcleo 1 lee) ---- */
void vuelo_publicar_palancas(const palancas_t *p);  /* cada paquete "movimiento"; t_ms lo pone quien llama */
void vuelo_publicar_enlace(bool autorizado);         /* false en desconexión del WS -> failsafe inmediato */
void vuelo_publicar_bateria(float v);                /* main.c a ~10 Hz desde el núcleo 0; < 0 = sin medida */

/* ---- Telemetría del vuelo (núcleo 1 escribe ~cada ms, núcleo 0 lee a 10 Hz) ---- */
typedef struct {
    estado_vuelo_t estado;
    modo_t modo;
    bool imu_lista;             /* IMU iniciada y giro calibrado */
    actitud_t kalman;           /* lo que usa el PID */
    actitud_t complementario;   /* comparación */
    float acelerador;           /* 0..1 integrado */
    uint16_t motores_us[NUM_MOTORES];
    bool saturado;
    bool failsafe;              /* estado == FAILSAFE, o motores activos y > CONTROL_VIGENTE_MS sin palancas */
    bool esc_ok;                /* esc_iniciar() devolvió ESP_OK (lo usa la autoprueba) */
    uint32_t ms_sin_control;
    float lazo_hz;              /* pasos del último segundo */
    uint32_t lazo_atraso_max_us;
    uint32_t imu_errores_i2c;
    float v_bateria;            /* V; < 0 = sin medida */
    bool tabla_empuje_valida;
    uint32_t cambios;           /* sube en cada cambio de estado/modo: el enlace manda estado_dron */
    char motivo[48];            /* por qué se rechazó/cambió lo último ("no nivelado", "paro"...) */
} telemetria_vuelo_t;

void vuelo_leer_telemetria(telemetria_vuelo_t *copia);

/* Lo que usa ota_dron.c para rechazar una OTA en vuelo. */
bool vuelo_esta_armado(void);   /* ARMADO o FAILSAFE */

/* Inicialización (main.c, antes de crear tareas). */
void vuelo_estado_iniciar(void);
