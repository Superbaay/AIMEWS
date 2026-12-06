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
#include "geocerca.h"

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
    CMD_GEOCERCA,           /* dato.geocerca: misión aceptada (activa) o terminada/abortada (activa = false) */
} tipo_comando_t;

/* CAL_MAX_CONFIRMADO: "max" con "bateria_desconectada": true (sin ADC es el único válido, R3F-04). */
typedef enum { CAL_MAX = 0, CAL_MIN, CAL_FIN, CAL_MAX_CONFIRMADO } paso_calibracion_t;

typedef struct {
    tipo_comando_t tipo;
    union {
        modo_t modo;
        ganancias_pid_t pid[NUM_EJES_PID];
        tabla_empuje_t tabla;
        struct { uint8_t indice; uint16_t us; } motor;   /* indice 0..3 = M1..M4 */
        paso_calibracion_t calibrar;
        geocerca_t geocerca;   /* components/control/include/geocerca.h */
    } dato;
} comando_vuelo_t;

/* No bloquea. false si la cola está llena (el enlace responde error). */
bool vuelo_enviar_comando(const comando_vuelo_t *cmd);

/* Geocerca de misión para el núcleo 1 (enlace_api.c, tras validar el plan con
 * geocerca_valida_plan): CMD_GEOCERCA por la cola. activa = false al terminar/abortar.
 * El vuelo la vigila solo con motores activos en MODO_VUELO; el home a bordo es la posición
 * con fix al armar (o al llegar la geocerca ya armado). Se olvida sola al desarmar. */
bool vuelo_fijar_geocerca(const geocerca_t *g);

/* ---- Palancas y enlace (núcleo 0 escribe, núcleo 1 lee) ---- */
void vuelo_publicar_palancas(const palancas_t *p);  /* cada paquete "movimiento"; t_ms lo pone quien llama */
void vuelo_publicar_enlace(bool autorizado);         /* false en desconexión del WS -> failsafe inmediato */
void vuelo_publicar_bateria(float v);                /* main.c a ~10 Hz desde el núcleo 0; < 0 = sin medida */

/* ---- Telemetría del vuelo (núcleo 1 escribe ~cada ms, núcleo 0 lee a 10 Hz) ---- */
/* Linealización de empuje que el mezclador usa DE VERDAD (las curvas de Kconfig mandan sobre la tabla). */
typedef enum { FUENTE_EMPUJE_LINEAL = 0, FUENTE_EMPUJE_TABLA, FUENTE_EMPUJE_CURVAS } fuente_empuje_t;
#define NOMBRES_FUENTE_EMPUJE   { "lineal", "tabla", "curvas" }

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
    uint32_t imu_muestras_malas;    /* R7F-08: muestras con NaN/Inf que el estimador descartó */
    float v_bateria;            /* V; < 0 = sin medida */
    bool tabla_empuje_valida;   /* la tabla de NVS se USA (fuente_empuje == TABLA), no solo "es válida" */
    fuente_empuje_t fuente_empuje;
    bool bateria_baja;          /* < BATERIA_V_CELDA_AVISO sostenido en vuelo (se queda hasta desarmar) */
    /* Geocerca de misión tal como la ve el núcleo 1 (R2F-02: el panel ve el estado real). */
    bool geocerca_activa;       /* hay misión con geocerca (persiste tras desarmar hasta fin/abortar) */
    bool geocerca_vigilando;    /* motores activos en MODO_VUELO: se está aplicando */
    bool geocerca_fin_pendiente;/* fin/abortar llegó en vuelo: se quita al aterrizar */
    uint32_t geocerca_mision;   /* mission_number (0 = ninguna) */
    float geocerca_dist_m;      /* al home del plan; < 0 = no vigila */
    float geocerca_alt_m;       /* sobre el despegue; < 0 = sin dato */
    uint32_t cambios;           /* sube en cada cambio de estado/modo: el enlace manda estado_dron */
    char motivo[48];            /* por qué se rechazó/cambió lo último ("no nivelado", "paro"...) */
} telemetria_vuelo_t;

void vuelo_leer_telemetria(telemetria_vuelo_t *copia);

/* Lo que usa ota_dron.c para rechazar una OTA en vuelo. */
bool vuelo_esta_armado(void);   /* ARMADO o FAILSAFE */

/* Inicialización (main.c, antes de crear tareas). */
void vuelo_estado_iniciar(void);
