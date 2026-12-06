/*
 * banco — pruebas de banco con el dron DESARMADO (probar_motor y calibrar_esc), C puro.
 *
 * Antes vivía dentro de tarea_vuelo.c y no se podía probar en la PC. Aquí está la lógica
 * entera (qué se acepta, cuándo se corta, rampa del pulso) y tarea_vuelo solo la llama:
 *   - banco_probar_motor / banco_calibrar: un comando del panel (devuelven si se aceptó;
 *     b->motivo dice qué pasó, para el panel).
 *   - banco_paso: una vez por ms; devuelve los 4 pulsos YA con rampa.
 *
 * Reglas de seguridad (auditoría R1, L6-02/L6-06/L6-12):
 *   - Solo con permitido = (modo banco + DESARMADO + enlace), lo decide quien llama.
 *   - Solo con la IMU lista (calibrada): mientras se calibra el giro no se arranca nada.
 *   - Corte por VOLTEO: con la IMU lista, |alabeo| o |cabeceo| > DESARMAR_INCLINACION
 *     cancela la prueba (el dron se soltó de la sujeción o se volcó).
 *   - Rampa: el pulso sube/baja como mucho paso_rampa_us por ms (sin escalones de 1000 us
 *     que hacen perder la sincronía al ESC). CANCELAR corta a 1000 al instante (parar
 *     nunca necesita rampa).
 *   - calibrar_esc "max": rechazado con batería conectada (los ESC ya armados irían A
 *     FONDO); después de "min" exige "fin" antes de otro "max"; un "max" repetido no
 *     renueva el tiempo. Sin medida de batería no se puede comprobar: se acepta, pero
 *     el tiempo de "max" es el corto (cal_max_s) y el motivo lo avisa.
 * Lo que SÍ se puede hacer en banco sin hélices: max/min/fin y probar_motor hasta 2000 us.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "contratos.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Mismos valores que paso_calibracion_t (vuelo_estado.h): CAL_MAX = 0, CAL_MIN, CAL_FIN,
 * CAL_MAX_CONFIRMADO ("max" con "bateria_desconectada": true; sin ADC es el único "max" válido, R3F-04). */
typedef enum { BANCO_CAL_MAX = 0, BANCO_CAL_MIN, BANCO_CAL_FIN, BANCO_CAL_MAX_CONFIRMADO } banco_cal_t;

/* Por debajo de esto en el divisor "no hay batería conectada" (solo USB): el pin lee ~0 V.
 * Una 3S, aun agotada (3 x 3.0 V = 9 V), está muy por encima. */
#define BANCO_BATERIA_V_PRESENTE   5.0f
#define BANCO_CAL_MAX_SIN_MEDIDA_S 5u      /* R2F-04: "max" SIN medida de batería: tope corto */
#define BANCO_CAL_MIN_S            30u     /* red de seguridad de "min" (1000 us: no es peligroso) */
#define BANCO_PASO_RAMPA_DEFECTO   7u      /* us por ms si quien llama pide 0 (= 150 ms de 1000 a 2000) */

typedef struct {
    bool permitido;          /* modo banco + DESARMADO + enlace autorizado */
    bool imu_lista;          /* IMU calibrada (sin ella no hay corte por volteo) */
    float alabeo, cabeceo;   /* grados */
    float v_bateria;         /* V del paquete; < 0 = sin medida */
} banco_entradas_t;

typedef struct {
    /* probar_motor */
    int motor;                       /* -1 = ninguno; 0..3 = M1..M4 */
    uint16_t motor_us;
    int64_t motor_hasta_us;
    /* calibrar_esc */
    bool calibrando;
    uint16_t calibrar_us;
    int64_t calibrar_hasta_us;
    bool min_hecho;                  /* pasó por "min": otro "max" exige "fin" antes (solo "fin" lo borra) */
    bool max_sin_medida_usado;       /* R2F-04: sin medida de batería, "max" UNA vez por arranque */
    bool bateria_vista;              /* R3F-04/R4F-04: hubo "min", probar_motor o motores armados en este arranque */
    /* salida con rampa */
    uint16_t salida_us[NUM_MOTORES];
    /* ajustes */
    uint32_t cal_max_s;              /* tiempo máximo en "max" (Kconfig DRON_CALIBRAR_MAX_S) */
    /* para el panel */
    char motivo[48];
    uint32_t cambios;                /* sube cada vez que cambia motivo */
} banco_t;

void banco_iniciar(banco_t *b, uint32_t cal_max_s);
bool banco_activo(const banco_t *b);
/* Corta YA (sin rampa) a 1000 us. motivo NULL = sin mensaje.
 * banco_cancelar: la llama tarea_vuelo con los motores ARMADOS (armado/vuelo); además marca la
 * batería como vista (R4F-04: tras volar, "max" sin ADC se rechaza hasta reiniciar).
 * banco_parar: desarmar, paro o cambio de modo desde el panel (no dice nada de la batería). */
void banco_cancelar(banco_t *b, const char *motivo);
void banco_parar(banco_t *b, const char *motivo);

bool banco_probar_motor(banco_t *b, const banco_entradas_t *e, int indice, uint16_t us, int64_t ahora_us);
bool banco_calibrar(banco_t *b, const banco_entradas_t *e, banco_cal_t paso, int64_t ahora_us);

/* Un paso (1 ms): tiempos, corte por permiso/volteo y rampa. Escribe los 4 pulsos y
 * devuelve true si alguno no está en 1000 (hay que escribirlos a los ESC). */
bool banco_paso(banco_t *b, const banco_entradas_t *e, int64_t ahora_us, uint16_t paso_rampa_us,
                uint16_t us[NUM_MOTORES]);

#ifdef __cplusplus
}
#endif
