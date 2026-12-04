/*
 * tarea_vuelo.c — lazo de vuelo a 1 kHz en el núcleo 1 (plan 3, 5.3-5.8).
 *
 * Por cada muestra del IMU (1 ms, reloj del propio sensor):
 *   1. imu_a_cuerpo  : ejes del chip -> marco FRD del dron (contratos.h §2)
 *   2. estimador     : Kalman + complementario (actitud.h)
 *   3. comandos      : armar, paro, pid... que dejó el núcleo 0 en la cola
 *   4. armado_paso   : failsafe, volteo, ralentí, ERROR (armado.c, probado en la PC)
 *   5. acelerador    : integra la palanca de potencia (vuelve sola a 0 en el panel)
 *   6. controlador   : PID en cascada (ángulo -> velocidad)
 *   7. mezclador     : X + saturación + tabla de empuje por motor
 *   8. esc_escribir  : 4 pulsos por LEDC (o 1000 us si no hay motores activos)
 *
 * La lectura del IMU es la MISMA lógica robusta de Examples/Dron_telemetria_ws/
 * main/tarea_imu.c (medida en la placa: 999-1000 Hz, 0 pérdidas):
 *   - el SENSOR marca el ritmo: su FIFO guarda las muestras con su reloj y se lee
 *     cada 2 muestras (INT en GPIO16) o cada 2 ms si INT no llega;
 *   - la temperatura viaja en el FIFO como marca de sincronía: si salta, el FIFO
 *     está corrido (giro leído como acelerómetro) y se reinicia;
 *   - el bias del giro se calibra con el dron QUIETO (2000 muestras).
 *
 * REGLA DE ORO de este archivo: dentro del lazo NO hay ESP_LOG ni printf. Un log
 * por el UART bloquea varios ms y además comparte un candado con el núcleo 0: si
 * main.c está imprimiendo su línea de estado, el lazo esperaría > 20 ms y el perro
 * guardián lo daría por atrasado (ERROR). Todo se cuenta y se publica en la
 * telemetría; main.c lo imprime desde el núcleo 0.
 *
 * DUEÑO: C-HW.
 */
#include "tarea_vuelo.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "actitud.h"
#include "armado.h"
#include "controlador.h"
#include "esc_pwm.h"
#include "mezclador.h"
#include "curvas_empuje.h"
#include "mpu6x00.h"
#include "vuelo_estado.h"

static const char *TAG = "vuelo";

/* ---- Lectura del IMU (valores del ejemplo, medidos en la placa) ---- */
#define MUESTRAS_CALIBRACION  2000  /* 2 s a 1 kHz con el dron QUIETO */
#define PERIODO_FIFO_MS       2     /* sin INT: leer el FIFO cada 2 ms */
#define MUESTRAS_POR_LECTURA  2     /* con INT: una ráfaga de 2 muestras (28 B) cada 2 ms */
#define SALTO_TEMP_MAX        300   /* LSB; ~0.9 °C entre dos muestras = FIFO desalineado */
#define MAX_RAFAGA            32    /* 32 x 14 B = 448 B < 512 B del FIFO */

/* ---- Comprobación de "quieto" tras calibrar ----
 * mpu_calibrate_gyro() promedia sin mirar si el dron se movió. Si alguien lo tocó
 * durante esos 2 s, el bias queda mal y, ya restado, el giro marca algo con el dron
 * quieto. Se miran 200 muestras más: si el promedio de algún eje pasa del umbral,
 * se repite. El Kalman también estima el sesgo (corrige lo pequeño), pero arrancar
 * con un bias de varios °/s hace que el ángulo tarde segundos en asentarse. */
#define MUESTRAS_VERIFICAR    200
#define UMBRAL_QUIETO_DPS     2.0f
#define INTENTOS_I2C_CALIBRAR 5     /* fallos de I2C seguidos antes de declarar la IMU en falla */

/* ---- Banco ----
 * calibrar_esc "max" deja 2000 us en los 4 ESC hasta que el panel mande "min". Es
 * guiado (nunca automático), pero si el panel se cuelga en ese paso no queremos
 * 2000 us para siempre: red de seguridad de 30 s (tiempo de sobra para conectar
 * la batería y oír los pitidos). No forma parte del procedimiento del ESC. */
#define CALIBRAR_MAX_US_TIEMPO (30 * 1000000LL)

/* ---- Perro guardián ----
 * Con motores activos (ARMADO/FAILSAFE) la regla es la del contrato: > 20 ms sin
 * muestras o con el lazo atrasado = ERROR y motores a 1000 us.
 * DESARMADO es distinto: escribir en la flash (guardar el PID en NVS, una OTA)
 * congela los DOS núcleos varios ms (hasta decenas al borrar un sector) y el FIFO
 * puede desbordarse. Ahí no hay nada girando que proteger, así que un atraso solo
 * se cuenta, y la IMU se da por muerta si pasa IMU_MUERTA_DESARMADO_MS sin
 * muestras (un congelamiento de flash dura mucho menos que eso). Así una OTA o un
 * guardado no dejan el dron en ERROR hasta reiniciar. */
#define IMU_MUERTA_DESARMADO_MS 500

static const orientacion_imu_t ORIENTACION = ORIENTACION_IMU_GY521_ARRIBA;

/* Todo el estado del lazo en un struct static: no gasta pila y se ve junto. */
typedef struct {
    mpu_handle_t imu;
    bool esc_ok;

    estimador_t est;
    controlador_t ctl;
    armado_t arm;
    tabla_empuje_t tabla;
    tabla_empuje_t tabla_pendiente;     /* llegó armado: se aplica al desarmar */
    bool hay_tabla_pendiente;

    actitud_t kalman;                   /* última estimación (la usa el PID y el armado) */
    float acelerador;                   /* 0..1 integrado desde la palanca */
    bool imu_lista;
    bool imu_falla;
    bool lazo_atrasado;
    estado_vuelo_t estado_lazo_previo;  /* para reiniciar el PID al cambiar de estado */

    /* banco */
    int banco_motor;                    /* -1 = ninguno; 0..3 = M1..M4 */
    uint16_t banco_us;
    int64_t banco_hasta_us;
    bool calibrando;
    uint16_t calibrar_us;
    int64_t calibrar_hasta_us;

    /* lectura del IMU */
    int temp_ref;
    int64_t t_ultima_muestra_us;
    uint32_t errores_i2c;               /* acumulado: FIFO desbordado o desalineado */

    /* medidas del lazo (ventana de 1 s) */
    int64_t t_segundo_us;
    uint32_t muestras_segundo;
    uint32_t hueco_max_segundo_us;
    float lazo_hz;
    uint32_t hueco_max_us;              /* el del último segundo completo */

    /* salidas */
    uint16_t motores_us[NUM_MOTORES];
    bool saturado;

    /* lo que ve el panel */
    char motivo[48];
    uint32_t cambios;
    estado_vuelo_t estado_visto;
    modo_t modo_visto;
    char motivo_armado_visto[48];
    entradas_enlace_t enlace;
    telemetria_vuelo_t tel;
} vuelo_t;

static vuelo_t v;

/* ------------------------------------------------------------------ motivos */

static void copiar_motivo(char destino[48], const char *texto)
{
    snprintf(destino, 48, "%s", texto ? texto : "");
}

/* Motivo propio de la tarea (p. ej. un comando de banco rechazado): sube "cambios"
 * para que el enlace mande estado_dron y el panel vea por qué. */
static void motivo_tarea(const char *texto)
{
    copiar_motivo(v.motivo, texto);
    v.cambios++;
}

/* Después de cada llamada al armado: si cambió el estado, el modo o su motivo, se
 * copia y sube "cambios". forzar = true tras un comando del panel (aunque el motivo
 * se repita, p. ej. dos "no nivelado" seguidos, el panel debe recibir respuesta). */
static void sincronizar_armado(bool forzar)
{
    bool cambio = v.arm.estado != v.estado_visto || v.arm.modo != v.modo_visto ||
                  strcmp(v.arm.motivo, v.motivo_armado_visto) != 0;
    if (!cambio && !forzar) return;
    v.estado_visto = v.arm.estado;
    v.modo_visto = v.arm.modo;
    copiar_motivo(v.motivo_armado_visto, v.arm.motivo);
    copiar_motivo(v.motivo, v.arm.motivo);
    v.cambios++;
}

/* Rampa de motores (Kconfig DRON_RAMPA_MOTOR_MS): paso máximo por ciclo de 1 ms para cubrir
 * 1000 us (de 1000 a 2000) en ese tiempo. 0 = sin límite. */
#if CONFIG_DRON_RAMPA_MOTOR_MS > 0
#define RAMPA_PASO_US ((uint16_t)((1000 + CONFIG_DRON_RAMPA_MOTOR_MS - 1) / CONFIG_DRON_RAMPA_MOTOR_MS))
#else
#define RAMPA_PASO_US ((uint16_t)0)
#endif
static uint16_t rampa_us[NUM_MOTORES] = { ESC_US_PARADO, ESC_US_PARADO, ESC_US_PARADO, ESC_US_PARADO };

/* ------------------------------------------------------------------- banco */

static bool banco_activo(void)
{
    return v.calibrando || v.banco_motor >= 0;
}

static void cancelar_banco(const char *motivo)
{
    bool habia = banco_activo();
    v.calibrando = false;
    v.banco_motor = -1;
    if (habia && motivo) motivo_tarea(motivo);
}

/* Pulsos de banco (con el dron DESARMADO). Devuelve true si algún motor no está en 1000. */
static bool salida_banco(uint16_t us[NUM_MOTORES], int64_t ahora_us)
{
    for (int i = 0; i < NUM_MOTORES; i++) us[i] = ESC_US_PARADO;
    if (v.calibrando) {
        if (ahora_us > v.calibrar_hasta_us) {
            cancelar_banco("calibrar_esc: tiempo agotado");
            return false;
        }
        for (int i = 0; i < NUM_MOTORES; i++) us[i] = v.calibrar_us;
        return v.calibrar_us != ESC_US_PARADO;
    }
    if (v.banco_motor >= 0) {
        if (ahora_us > v.banco_hasta_us) {
            /* Se apaga solo: si el panel deja de repetir el comando, el motor para. */
            cancelar_banco("probar_motor: fin (3 s)");
            return false;
        }
        us[v.banco_motor] = v.banco_us;
        return v.banco_us != ESC_US_PARADO;
    }
    return false;
}

static bool banco_permitido(const char *accion)
{
    if (v.arm.modo != MODO_BANCO || v.arm.estado != VUELO_DESARMADO) {
        char m[48];
        snprintf(m, sizeof(m), "%s: solo banco y desarmado", accion);
        motivo_tarea(m);
        return false;
    }
    if (!v.enlace.enlace_autorizado) {
        motivo_tarea("banco: sin enlace");
        return false;
    }
    return true;
}

/* ---------------------------------------------------------------- comandos */

/* Por debajo de esto en el divisor "no hay batería conectada" (solo USB, pruebas
 * 7.1): el pin lee ~0 V. Una 3S, aun agotada (3 x 3.0 V = 9 V), está muy por
 * encima; 5 V deja margen al ruido del ADC sin confundir nunca una 3S real. */
#define BATERIA_V_PRESENTE 5.0f

static bool bateria_conectada(void)
{
    return v.enlace.v_bateria > BATERIA_V_PRESENTE;
}

static float v_celda(void)
{
    /* Sin batería (o sin medida) se dice "sin medida" (-1) y no 0 V por celda: si
     * no, armado.c rechazaría "bateria baja" en las pruebas con solo USB (7.1-c/d),
     * donde los motores ni siquiera tienen energía. */
    if (v.enlace.v_bateria < 0.0f || !bateria_conectada()) return -1.0f;
    return v.enlace.v_bateria / (float)BATERIA_CELDAS;
}

static void llenar_entradas(entradas_armado_t *e)
{
    memset(e, 0, sizeof(*e));
    e->imu_lista = v.imu_lista;
    e->imu_falla = v.imu_falla;
    e->lazo_atrasado = v.lazo_atrasado;
    e->alabeo = v.kalman.alabeo;
    e->cabeceo = v.kalman.cabeceo;
    e->acelerador = v.acelerador;
    /* "Palanca de potencia en cero en el ÚLTIMO paquete" (plan 5.8): se usa tal cual. */
    e->palanca_potencia = v.enlace.hay_palancas ? v.enlace.palancas.potencia : 0.0f;
    e->enlace_autorizado = v.enlace.enlace_autorizado;
    e->ms_sin_control = v.enlace.ms_sin_control;
    e->v_celda = v_celda();
}

static void aplicar_tabla(const tabla_empuje_t *t)
{
    v.tabla = *t;
    /* Una tabla mal medida (no creciente) haría que más señal diera menos empuje:
     * el mezclador la ignora y usa el mapeo lineal. */
    v.tabla.valida = t->valida && tabla_empuje_es_valida(t);
}

static void atender_comando(const comando_vuelo_t *c, const entradas_armado_t *e, int64_t ahora_us)
{
    switch (c->tipo) {
    case CMD_ARMAR:
        if (banco_activo()) {
            motivo_tarea("armar: termina la prueba de banco");
            break;
        }
        if (armado_pedir_armar(&v.arm, e)) {
            v.acelerador = 0.0f;
            controlador_reset(&v.ctl);   /* sin integrales viejas al arrancar */
        }
        sincronizar_armado(true);
        break;
    case CMD_DESARMAR:
        cancelar_banco(NULL);
        armado_desarmar(&v.arm, "desarmar");
        sincronizar_armado(true);
        break;
    case CMD_PARO:
        /* Corte inmediato, sin rampa y sin esperar al final del paso. */
        cancelar_banco(NULL);
        armado_paro(&v.arm);
        esc_parar_todos();
        for (int i = 0; i < NUM_MOTORES; i++) v.motores_us[i] = ESC_US_PARADO;
        sincronizar_armado(true);
        break;
    case CMD_MODO:
        if (armado_pedir_modo(&v.arm, c->dato.modo) && c->dato.modo != MODO_BANCO) {
            cancelar_banco(NULL);
        }
        sincronizar_armado(true);
        break;
    case CMD_PID:
        /* Se acepta armado (para ajustar en el banco). fijar_ganancias no borra la
         * integral: un cambio de ki no da saltos. El enlace ya validó los rangos. */
        controlador_fijar_ganancias(&v.ctl, c->dato.pid);
        break;
    case CMD_EMPUJE:
        if (armado_motores_activos(&v.arm)) {
            /* Cambiar la linealización con los motores girando cambiaría el empuje de
             * golpe: se guarda y se aplica al desarmar. */
            v.tabla_pendiente = c->dato.tabla;
            v.hay_tabla_pendiente = true;
            motivo_tarea("tabla de empuje: se aplica al desarmar");
        } else {
            aplicar_tabla(&c->dato.tabla);
            motivo_tarea(v.tabla.valida ? "tabla de empuje aplicada" : "tabla de empuje no valida");
        }
        break;
    case CMD_PROBAR_MOTOR: {
        if (!banco_permitido("probar_motor")) break;
        if (v.calibrando) {
            motivo_tarea("probar_motor: calibrando ESC");
            break;
        }
        if (c->dato.motor.indice >= NUM_MOTORES) {
            motivo_tarea("probar_motor: motor 1..4");
            break;
        }
        uint16_t us = c->dato.motor.us;
        if (us < ESC_US_PARADO) us = ESC_US_PARADO;
        if (us > BANCO_MOTOR_US_MAX) us = BANCO_MOTOR_US_MAX;  /* = ESC_US_MAXIMO (sin tope propio) */
        v.banco_motor = c->dato.motor.indice;
        v.banco_us = us;
        v.banco_hasta_us = ahora_us + (int64_t)BANCO_MOTOR_TIMEOUT_MS * 1000;
        char m[48];
        snprintf(m, sizeof(m), "probar_motor M%d a %u us", v.banco_motor + 1, (unsigned)us);
        motivo_tarea(m);
        break;
    }
    case CMD_CALIBRAR_ESC:
        if (c->dato.calibrar == CAL_FIN) {
            /* "fin" siempre se acepta: terminar nunca es peligroso. */
            v.calibrando = false;
            motivo_tarea("calibrar_esc: fin");
            break;
        }
        if (!banco_permitido("calibrar_esc")) break;
        if (c->dato.calibrar == CAL_MAX && !v.calibrando && bateria_conectada()) {
            /* Si los ESC ya tienen batería y armaron con 1000 us, mandarles 2000 us no
             * los calibra: los motores giran A FONDO. El orden correcto es "max" con
             * la batería DESconectada y luego conectarla (README 7.2-b). Sin medida
             * de batería (-1) no se puede comprobar: queda en manos del procedimiento. */
            motivo_tarea("desconecta la bateria antes de calibrar");
            break;
        }
        v.banco_motor = -1;
        v.calibrando = true;
        v.calibrar_us = c->dato.calibrar == CAL_MAX ? ESC_US_MAXIMO : ESC_US_PARADO;
        v.calibrar_hasta_us = ahora_us + CALIBRAR_MAX_US_TIEMPO;
        motivo_tarea(c->dato.calibrar == CAL_MAX ? "calibrar_esc: max (2000 us)"
                                                 : "calibrar_esc: min (1000 us)");
        break;
    default:
        break;
    }
}

/* -------------------------------------------------------------- telemetría */

static void publicar(void)
{
    telemetria_vuelo_t *t = &v.tel;
    t->estado = v.arm.estado;
    t->modo = v.arm.modo;
    t->imu_lista = v.imu_lista;
    t->kalman = v.kalman;
    estimador_complementario(&v.est, &t->complementario);
    t->acelerador = v.acelerador;
    memcpy(t->motores_us, v.motores_us, sizeof(t->motores_us));
    t->saturado = v.saturado;
    t->failsafe = v.arm.estado == VUELO_FAILSAFE
                  || (armado_motores_activos(&v.arm) && v.enlace.ms_sin_control > CONTROL_VIGENTE_MS);
    t->esc_ok = v.esc_ok;
    t->ms_sin_control = v.enlace.ms_sin_control;
    t->lazo_hz = v.lazo_hz;
    t->lazo_atraso_max_us = v.hueco_max_us;
    t->imu_errores_i2c = v.errores_i2c;
    t->tabla_empuje_valida = v.tabla.valida;
    t->cambios = v.cambios;
    copiar_motivo(t->motivo, v.motivo);
    vuelo_escribir_telemetria(t);   /* v_bateria lo pone vuelo_estado */
}

/* ------------------------------------------------------- un paso del lazo */

/* Se llama por cada muestra del IMU y, sin muestra nueva, cuando hay que procesar
 * una falla (si la IMU muere no llegan muestras, pero hay que pasar a ERROR igual). */
static void paso_de_vuelo(int64_t ahora_us)
{
    vuelo_leer_entradas(&v.enlace);
    entradas_armado_t e;
    llenar_entradas(&e);

    /* 3) Comandos. Se vacía la cola: un PARO no debe esperar a otro ms. */
    comando_vuelo_t cmd;
    while (vuelo_tomar_comando(&cmd)) {
        atender_comando(&cmd, &e, ahora_us);
        llenar_entradas(&e);   /* el acelerador pudo cambiar al armar */
    }

    /* 4) Transiciones automáticas. */
    float acel_usar = armado_paso(&v.arm, &e, LAZO_DT_S);
    sincronizar_armado(false);
    bool activos = armado_motores_activos(&v.arm);

    /* Cada cambio de estado reinicia el PID (armar, failsafe, desarmar): las
     * integrales de un estado no deben empujar en el siguiente. */
    if (v.arm.estado != v.estado_lazo_previo) {
        controlador_reset(&v.ctl);
        v.estado_lazo_previo = v.arm.estado;
    }
    if (v.arm.estado == VUELO_ERROR || !v.enlace.enlace_autorizado || v.arm.modo != MODO_BANCO ||
        v.arm.estado != VUELO_DESARMADO) {
        /* Las pruebas de banco solo viven en banco + DESARMADO y con enlace: si el WS
         * se cae con un motor girando en la mesa, se corta. */
        cancelar_banco(v.arm.estado == VUELO_ERROR ? NULL : "banco: cancelado");
    }
    if (!activos && v.hay_tabla_pendiente) {
        aplicar_tabla(&v.tabla_pendiente);
        v.hay_tabla_pendiente = false;
    }

    /* 5) Acelerador. Palancas viejas (> 300 ms) no lo mueven: se mantiene (plan 5.8). */
    bool vigente = v.enlace.hay_palancas && v.enlace.ms_sin_control <= CONTROL_VIGENTE_MS;
    if (v.arm.estado == VUELO_ARMADO) {
        float palanca = vigente ? v.enlace.palancas.potencia : 0.0f;
        v.acelerador = acelerador_actualizar(v.acelerador, palanca, LAZO_DT_S);
        acel_usar = v.acelerador;
    } else if (v.arm.estado == VUELO_FAILSAFE) {
        v.acelerador = acel_usar;   /* la rampa de descenso del armado */
    } else {
        v.acelerador = 0.0f;
    }

    if (activos) {
        /* 6) Palancas "limpias": sin control reciente o en failsafe -> nivelar. */
        palancas_t p = v.enlace.hay_palancas ? v.enlace.palancas : (palancas_t){0};
        if (armado_nivelar(&v.arm, &e)) {
            p.alabeo = 0.0f;
            p.cabeceo = 0.0f;
            p.guinada = 0.0f;
        }
        entrada_mezcla_t mezcla;
        controlador_paso(&v.ctl, &v.kalman, &p, acel_usar, LAZO_DT_S, &mezcla);

        /* 7) Mezcla con ralentí (armado: los motores no paran del todo, para que el
         *    ESC no tenga que arrancar desde cero en el aire). */
        salida_mezcla_t sal;
        mezclador_mezclar(&mezcla, &v.tabla, RALENTI_ARMADO, &sal);
        /* Rampa por motor (Kconfig DRON_RAMPA_MOTOR_MS): sin escalones grandes de pulso. */
        for (int i = 0; i < NUM_MOTORES; i++) {
            rampa_us[i] = mezclador_rampa(rampa_us[i], sal.us[i], RAMPA_PASO_US);
            v.motores_us[i] = rampa_us[i];
        }
        v.saturado = sal.saturado;
        /* 8) */
        esc_escribir(v.motores_us);
    } else {
        v.saturado = false;
        for (int i = 0; i < NUM_MOTORES; i++) rampa_us[i] = ESC_US_PARADO;   /* al armar parte de 1000 */
        uint16_t us[NUM_MOTORES];
        if (v.arm.estado != VUELO_ERROR && salida_banco(us, ahora_us)) {
            memcpy(v.motores_us, us, sizeof(v.motores_us));
            esc_escribir(v.motores_us);
        } else {
            for (int i = 0; i < NUM_MOTORES; i++) v.motores_us[i] = ESC_US_PARADO;
            esc_parar_todos();
        }
    }

    publicar();
}

static void procesar_muestra(const mpu_data_t *d, int64_t ahora_us)
{
    const float acel[3] = {d->ax, d->ay, d->az};
    const float giro[3] = {d->gx, d->gy, d->gz};
    muestra_imu_t m;
    imu_a_cuerpo(&ORIENTACION, acel, giro, &m);       /* 1) */
    estimador_paso(&v.est, &m, LAZO_DT_S);            /* 2) dt = reloj del sensor */
    estimador_kalman(&v.est, &v.kalman);
    v.muestras_segundo++;
    v.t_ultima_muestra_us = ahora_us;
    paso_de_vuelo(ahora_us);
}

/* Cada segundo: frecuencia real del lazo y peor hueco entre lecturas. */
static void cerrar_segundo(int64_t ahora_us)
{
    if (ahora_us - v.t_segundo_us < 1000000) return;
    v.lazo_hz = (float)v.muestras_segundo * 1e6f / (float)(ahora_us - v.t_segundo_us);
    v.hueco_max_us = v.hueco_max_segundo_us;
    v.muestras_segundo = 0;
    v.hueco_max_segundo_us = 0;
    v.t_segundo_us = ahora_us;
}

/* -------------------------------------------------------- lazo principal */

static void lazo(bool con_int)
{
    static mpu_raw_t rafaga[MAX_RAFAGA];
    TickType_t siguiente = xTaskGetTickCount();
    if (mpu_fifo_start(v.imu) != ESP_OK) v.imu_falla = true;

    int64_t t_previo = esp_timer_get_time();
    v.t_ultima_muestra_us = t_previo;
    v.t_segundo_us = t_previo;

    for (;;) {
        if (con_int) {
            /* Se lee cada MUESTRAS_POR_LECTURA interrupciones. Si INT falla, a los 5 ms
             * se lee igual: el FIFO no pierde nada (caben ~36 ms). */
            uint32_t llegadas = 0;
            while (llegadas < MUESTRAS_POR_LECTURA) {
                uint32_t n_int = mpu_wait_sample(pdMS_TO_TICKS(5));
                if (n_int == 0) break;
                llegadas += n_int;
            }
        } else {
            vTaskDelayUntil(&siguiente, pdMS_TO_TICKS(PERIODO_FIFO_MS));
        }

        /* Perro guardián 1: ¿el propio lazo se atrasó? (CPU ocupada, algo bloqueó) */
        int64_t inicio = esp_timer_get_time();
        uint32_t hueco_us = (uint32_t)(inicio - t_previo);
        t_previo = inicio;
        if (hueco_us > v.hueco_max_segundo_us) v.hueco_max_segundo_us = hueco_us;
        bool activos = armado_motores_activos(&v.arm);
        if (hueco_us > LAZO_ATRASO_MAX_MS * 1000u && activos) v.lazo_atrasado = true;

        int n = v.imu_falla ? 0 : mpu_fifo_read(v.imu, rafaga, MAX_RAFAGA);
        if (n < 0) {
            /* FIFO lleno o lectura cortada: el driver ya lo reinició. Se cuenta; si las
             * muestras no vuelven, el perro guardián 2 lo convierte en ERROR. */
            v.errores_i2c++;
            n = 0;
        }
        int procesadas = 0;
        for (int i = 0; i < n; i++) {
            /* Vigilante de alineación (igual que tarea_imu.c): la temperatura cambia
             * muy despacio; si salta, en su lugar llegó un trozo de otro eje. */
            int salto = (int)rafaga[i].temp - v.temp_ref;
            if (salto > SALTO_TEMP_MAX || salto < -SALTO_TEMP_MAX) {
                mpu_fifo_reset(v.imu);
                v.errores_i2c++;
                break;   /* el resto de la ráfaga también está corrido */
            }
            v.temp_ref += salto / 16;   /* sigue a la temperatura real del chip */
            mpu_data_t d;
            mpu_convert(v.imu, &rafaga[i], &d);
            procesar_muestra(&d, esp_timer_get_time());
            procesadas++;
        }

        /* Perro guardián 2: ¿hace cuánto que no llega una muestra buena? */
        int64_t ahora = esp_timer_get_time();
        int64_t limite_us = (int64_t)(activos ? LAZO_ATRASO_MAX_MS : IMU_MUERTA_DESARMADO_MS) * 1000;
        if (ahora - v.t_ultima_muestra_us > limite_us) v.imu_falla = true;
        if (procesadas == 0 &&
            (v.imu_falla || v.lazo_atrasado || v.arm.estado == VUELO_ERROR || banco_activo())) {
            /* Sin muestras igual hay que pasar a ERROR, parar motores y publicar. Y con
             * una prueba de banco en marcha (motor girando en la mesa) la cola (PARO) y
             * los tiempos del banco (3 s, 30 s) se atienden aunque la IMU calle: esta
             * vuelta se repite cada <= 5 ms (timeout de INT) o 2 ms (sin INT), sin
             * esperar a los 500 ms que tarda en darse por muerta desarmada. */
            paso_de_vuelo(ahora);
        }
        cerrar_segundo(ahora);
    }
}

/* Sin IMU (o sin ESC) no se vuela: ERROR permanente, pero la tarea sigue viva para
 * atender comandos (todos rechazados), mantener 1000 us y publicar el motivo. */
static void lazo_sin_imu(const char *motivo)
{
    v.imu_falla = true;
    paso_de_vuelo(esp_timer_get_time());   /* -> ERROR */
    motivo_tarea(motivo);
    for (;;) {
        paso_de_vuelo(esp_timer_get_time());
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* Calibra el bias del giro y comprueba que el dron estuvo quieto. Mientras tanto
 * sigue atendiendo la cola y publicando (el panel ve "calibrando"). */
static bool calibrar_quieto(void)
{
    int fallos_i2c = 0;
    for (int intento = 1;; intento++) {
        motivo_tarea("calibrando giro: no muevas el dron");
        paso_de_vuelo(esp_timer_get_time());
        /* Aún no corre el lazo: aquí sí se puede imprimir. */
        ESP_LOGI(TAG, "calibrando giroscopio (intento %d), no muevas el dron...", intento);
        if (mpu_calibrate_gyro(v.imu, MUESTRAS_CALIBRACION) != ESP_OK) {
            if (++fallos_i2c >= INTENTOS_I2C_CALIBRAR) return false;
            continue;
        }
        float suma[3] = {0};
        int validas = 0;
        for (int i = 0; i < MUESTRAS_VERIFICAR; i++) {
            mpu_data_t d;
            if (mpu_read(v.imu, &d) == ESP_OK) {
                suma[0] += d.gx;
                suma[1] += d.gy;
                suma[2] += d.gz;
                validas++;
            }
            vTaskDelay(1);   /* tick de 1 ms (sdkconfig.defaults) */
        }
        if (validas < MUESTRAS_VERIFICAR / 2) {
            if (++fallos_i2c >= INTENTOS_I2C_CALIBRAR) return false;
            continue;
        }
        float m[3];
        bool quieto = true;
        for (int k = 0; k < 3; k++) {
            m[k] = suma[k] / (float)validas;
            if (fabsf(m[k]) > UMBRAL_QUIETO_DPS) quieto = false;
        }
        if (quieto) return true;
        ESP_LOGW(TAG, "se movió al calibrar (resto %+.1f %+.1f %+.1f °/s): se repite", (double)m[0],
                 (double)m[1], (double)m[2]);
    }
}

void tarea_vuelo(void *arg)
{
    const config_tarea_vuelo_t *cfg = arg;
    memset(&v, 0, sizeof(v));
    v.imu = cfg->imu;
    v.esc_ok = cfg->esc_ok;
    v.banco_motor = -1;
    for (int i = 0; i < NUM_MOTORES; i++) v.motores_us[i] = ESC_US_PARADO;
    armado_iniciar(&v.arm);
    v.estado_visto = v.arm.estado;
    v.modo_visto = v.arm.modo;
    v.estado_lazo_previo = v.arm.estado;
    estimador_iniciar(&v.est, &cfg->kalman);
    controlador_iniciar(&v.ctl, cfg->pid);
    aplicar_tabla(&cfg->tabla);
    {
        const uint16_t arranque[NUM_MOTORES] = { CONFIG_DRON_ARRANQUE_M1_US, CONFIG_DRON_ARRANQUE_M2_US,
                                                 CONFIG_DRON_ARRANQUE_M3_US, CONFIG_DRON_ARRANQUE_M4_US };
#ifdef CONFIG_DRON_CURVAS_EMPUJE
        if (mezclador_fijar_curvas(CURVAS_EMPUJE_MEDIDAS)) {
            ESP_LOGI(TAG, "curvas de empuje medidas activas: común %.0f g por motor (prioridad sobre la tabla)",
                     (double)mezclador_curvas_comun_g());
        } else {
            ESP_LOGE(TAG, "curvas de empuje NO válidas: se usa la tabla o el mapeo lineal");
        }
#else
        mezclador_fijar_curvas(NULL);
#endif
#ifdef CONFIG_DRON_GIRO_ESPEJO
        mezclador_fijar_espejo(true);
        ESP_LOGI(TAG, "hélices en patrón ESPEJO (M1/M4 CCW, M2/M3 CW): guiñada invertida");
#else
        mezclador_fijar_espejo(false);
#endif
        ESP_LOGI(TAG, "rampa de motores: %d ms de 1000 a 2000 us (%u us por ciclo)", CONFIG_DRON_RAMPA_MOTOR_MS,
                 (unsigned)RAMPA_PASO_US);
        if (mezclador_fijar_arranque(arranque)) {
            ESP_LOGI(TAG, "arranque compensado (sin tabla): M1 %u, M2 %u, M3 %u, M4 %u us", arranque[0],
                     arranque[1], arranque[2], arranque[3]);
        } else {
            ESP_LOGI(TAG, "arranque de motores sin compensar");
        }
    }

    ESP_LOGI(TAG, "tarea de vuelo en el núcleo %d (prioridad %d)", xPortGetCoreID(),
             (int)uxTaskPriorityGet(NULL));

    if (!v.esc_ok) {
        ESP_LOGE(TAG, "ESC sin iniciar: ERROR (no se puede volar)");
        lazo_sin_imu("ERROR: ESC no iniciados (LEDC)");
    }
    if (!v.imu) {
        ESP_LOGE(TAG, "sin IMU: ERROR (no se puede volar)");
        lazo_sin_imu("ERROR: IMU no responde al arrancar");
    }

    if (!calibrar_quieto()) {
        ESP_LOGE(TAG, "la calibración del giroscopio falla por I2C: ERROR");
        lazo_sin_imu("ERROR: falla la calibracion del giro");
    }

    /* Temperatura inicial: referencia de la marca de sincronía del FIFO. Si no se
     * puede leer, todas las muestras se verían "desalineadas": mejor reintentar. */
    bool temp_ok = false;
    for (int i = 0; i < 5 && !temp_ok; i++) {
        mpu_raw_t crudo;
        if (mpu_read_raw(v.imu, &crudo) == ESP_OK) {
            v.temp_ref = crudo.temp;
            temp_ok = true;
        } else {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
    if (!temp_ok) lazo_sin_imu("ERROR: IMU no responde (temperatura)");

    /* ¿Llega INT? Se esperan 10 muestras: con INT a 1 kHz tardan ~10 ms. La ISR del
     * GPIO queda en este núcleo porque se instala desde esta tarea. */
    bool int_ok = mpu_int_attach(v.imu, xTaskGetCurrentTaskHandle()) == ESP_OK;
    for (int i = 0; int_ok && i < 10; i++) int_ok = mpu_wait_sample(pdMS_TO_TICKS(20)) > 0;
    if (int_ok) {
        ESP_LOGI(TAG, "lazo a 1 kHz: INT + FIFO");
    } else {
        ESP_LOGW(TAG, "INT no llega (¿cable INT -> GPIO16?): FIFO cada %d ms", PERIODO_FIFO_MS);
    }

    /* Lo que el panel mandó durante la calibración (~2.2 s o más) ya es viejo: un
     * "probar_motor" o un "modo" que llega segundos tarde sorprende. Se descarta y
     * el panel lo vuelve a pedir si sigue haciendo falta. (Armar era imposible:
     * sin IMU lista no se arma.) */
    comando_vuelo_t viejo;
    int descartados = 0;
    while (vuelo_tomar_comando(&viejo)) descartados++;
    if (descartados > 0) ESP_LOGW(TAG, "%d comandos de la calibración descartados", descartados);

    v.imu_lista = true;
    motivo_tarea(descartados > 0 ? "IMU lista (comandos viejos descartados)" : "IMU lista");
    lazo(int_ok);   /* no vuelve */
}
