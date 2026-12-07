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
#include "banco.h"
#include "geocerca.h"
#include "sensores.h"
#include "sdkconfig.h"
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
 * La lógica de probar_motor y calibrar_esc vive en components/control/banco.c (C puro,
 * probada en la PC). calibrar_esc "max" tiene una red de seguridad de
 * CONFIG_DRON_CALIBRAR_MAX_S (Kconfig, 15 s por defecto) por si el panel se cuelga. */

/* ---- Perro guardián ----
 * Con motores activos (ARMADO/FAILSAFE) la regla es la del contrato: > 20 ms sin
 * muestras o con el lazo atrasado = ERROR y motores a 1000 us.
 * DESARMADO es distinto: escribir en la flash (guardar el PID en NVS, una OTA)
 * congela los DOS núcleos varios ms (hasta decenas al borrar un sector) y el FIFO
 * puede desbordarse. Ahí no hay nada girando que proteger, así que un atraso solo
 * se cuenta, y la IMU se da por muerta si pasa IMU_MUERTA_DESARMADO_MS sin
 * muestras (un congelamiento de flash dura mucho menos que eso). Así una OTA o un
 * guardado no dejan el dron en ERROR hasta reiniciar.
 * Además hay un VIGÍA fuera de esta tarea (esc_pwm.c, núcleo 0): si esta tarea deja
 * de escribir los ESC con algún motor girando, corta las salidas (L6-13). */
#define IMU_MUERTA_DESARMADO_MS 500
#define VIGIA_ESC_MS            100     /* sin escribir los ESC con un motor girando -> corte */
#define CADA_MS_SENSORES        10      /* barómetro/LiDAR para el failsafe: 100 Hz sobra (publican a 10/100 Hz) */
#define BARO_TRABADO_MS         1000u   /* misma lectura exacta este tiempo: barómetro trabado (R6, armar) */
#define BARO_TIERRA_MS          1000u   /* R8F-04: baro no sano este tiempo, armado en tierra -> desarma */
#define ACELERADOR_DESPEGUE     0.15f   /* el mismo umbral de armado.c para "despegó" */

static const orientacion_imu_t ORIENTACION = ORIENTACION_IMU_SAMATI_V1M;   /* calibrado 3-dic (antes GY521_ARRIBA) */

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
    fuente_empuje_t fuente_empuje;      /* qué linealización se usa DE VERDAD (L6-14) */

    actitud_t kalman;                   /* última estimación (la usa el PID y el armado) */
    float acelerador;                   /* 0..1 integrado desde la palanca */
    bool imu_lista;
    bool imu_falla;
    bool lazo_atrasado;
    estado_vuelo_t estado_lazo_previo;  /* para reiniciar el PID al cambiar de estado */

    /* banco (components/control/banco.c) */
    banco_t banco;
    uint32_t banco_cambios_visto;

    /* sensores para el failsafe (copiados cada CADA_MS_SENSORES) */
    uint32_t cuenta_sensores;
    bool baro_valido, lidar_valido;
    float altura_m, suelo_m;
    bool gps_fix;
    double gps_lat, gps_lon;
    float gps_alt_m;

    /* geocerca de misión (CMD_GEOCERCA del enlace; components/control/geocerca.c) */
    geocerca_t geo;
    geocerca_monitor_t geo_mon;
    bool geo_vigilando;
    const char *geo_motivo;             /* NULL = dentro; si no, va al armado -> FAILSAFE */
    bool geo_fin_pendiente;             /* fin/abortar llegó en vuelo: se quita al desarmar (R2F-07) */
    float alt_ref_baro_m, alt_ref_gps_m; /* al armar (despegue); NaN = sin dato (R2F-03) */

    /* IMU para el armado: contacto con el suelo (R2F-01/06) */
    bool acel_valida;
    float acel_g, giro_dps;   /* acel_g: vertical (R4F-01); giro_dps: |giro| filtrado por eje */
    float giro_f[3];
    bool baro_tomando_cero;             /* cero_altura en curso: no se arma (R3F-12) */
    float baro_previo;                  /* R6: última altura leída, para ver si el baro está trabado */
    uint32_t baro_igual_ms;             /* R6: ms con la misma lectura exacta */
    baro_vigia_t baro_vigia;            /* R7F-01: congelado con ruido (rango de 2 s < 4 mm) */
    uint32_t baro_malo_ms;              /* R8F-04: ms seguidos sin baro sano, armado en tierra */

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

/* Lo mismo para el banco: su motivo pasa al panel cuando cambia. */
static void sincronizar_banco(void)
{
    if (v.banco.cambios == v.banco_cambios_visto) return;
    v.banco_cambios_visto = v.banco.cambios;
    motivo_tarea(v.banco.motivo);
}

/* Rampa de motores (Kconfig DRON_RAMPA_MOTOR_MS): paso máximo por ciclo de 1 ms para cubrir
 * 1000 us (de 1000 a 2000) en ese tiempo. 0 = sin límite (en vuelo; el banco siempre tiene rampa). */
#if CONFIG_DRON_RAMPA_MOTOR_MS > 0
#define RAMPA_PASO_US ((uint16_t)((1000 + CONFIG_DRON_RAMPA_MOTOR_MS - 1) / CONFIG_DRON_RAMPA_MOTOR_MS))
#else
#define RAMPA_PASO_US ((uint16_t)0)
#endif
static uint16_t rampa_us[NUM_MOTORES] = { ESC_US_PARADO, ESC_US_PARADO, ESC_US_PARADO, ESC_US_PARADO };

/* ---------------------------------------------------------------- comandos */

static float v_celda(void)
{
    /* Sin batería (o sin medida) se dice "sin medida" (-1) y no 0 V por celda: si
     * no, armado.c rechazaría "bateria baja" en las pruebas con solo USB (7.1-c/d),
     * donde los motores ni siquiera tienen energía. */
    if (v.enlace.v_bateria < 0.0f || !(v.enlace.v_bateria > BANCO_BATERIA_V_PRESENTE)) return -1.0f;
    return v.enlace.v_bateria / (float)BATERIA_CELDAS;
}

/* Barómetro y LiDAR (núcleo 0) para el failsafe: solo datos frescos (las tareas ponen
 * listo/valido = false si su dato envejece). */
static void leer_sensores(void)
{
    if (v.cuenta_sensores++ % CADA_MS_SENSORES != 0) return;
    estado_sensores_t s;
    sensores_leer(&s);
    v.baro_valido = s.con_baro && s.baro.listo && isfinite(s.baro.altura_m);
    v.baro_tomando_cero = s.con_baro && s.baro.tomando_cero;
    /* R6: la media de ~9 lecturas de 24 bits nunca se repite exacta (R3F-03): si se repite
     * BARO_TRABADO_MS seguidos, no se cuenta como sano para armar. */
    if (v.baro_valido && s.baro.altura_m == v.baro_previo) {
        if (v.baro_igual_ms < 0xFFFF0000u) v.baro_igual_ms += CADA_MS_SENSORES;
    } else {
        v.baro_igual_ms = 0;
        v.baro_previo = v.baro_valido ? s.baro.altura_m : NAN;
    }
    baro_vigia_paso(&v.baro_vigia, v.baro_valido, s.baro.altura_m, (float)CADA_MS_SENSORES * LAZO_DT_S);
    v.altura_m = s.baro.altura_m;
    v.lidar_valido = s.con_lidar && s.lidar.listo && s.lidar.valido && isfinite(s.lidar.distancia_m);
    v.suelo_m = s.lidar.distancia_m;
    v.gps_fix = s.con_gps && s.gps.listo && s.gps.fix;
    v.gps_lat = s.gps.latitud;
    v.gps_lon = s.gps.longitud;
    v.gps_alt_m = s.gps.altitud_m;
    if (v.geo_vigilando) {
        geocerca_entrada_t ge = {
            .fix = v.gps_fix, .lat = v.gps_lat, .lon = v.gps_lon, .alt_gps_m = v.gps_alt_m,
            .baro_valido = v.baro_valido, .altura_baro_m = v.altura_m,
        };
        geocerca_resultado_t r = geocerca_monitor_paso(&v.geo_mon, &ge, CADA_MS_SENSORES * LAZO_DT_S);
        v.geo_motivo = r == GEOCERCA_OK ? NULL : geocerca_texto(r);
    }
}

/* Vigilar la geocerca solo con motores activos en MODO_VUELO y misión activa (R2F-02/03):
 *   - centro = home DEL PLAN; altura = sobre el despegue (barómetro/GPS guardados al armar);
 *   - la misión NO se olvida al desarmar en tierra: sigue hasta que el enlace la termine o
 *     la aborte (CMD_GEOCERCA activa = false). Si eso llega en vuelo, se aplica al desarmar
 *     (R2F-07: nadie quita la geocerca a un dron en el aire). */
static void actualizar_geocerca(bool activos)
{
    bool vigilar = activos && v.arm.modo == MODO_VUELO && v.geo.activa;
    if (vigilar && !v.geo_vigilando) {
        geocerca_monitor_iniciar(&v.geo_mon, &v.geo, v.alt_ref_baro_m, v.alt_ref_gps_m);
        v.geo_motivo = NULL;
        v.geo_vigilando = true;
    } else if (!vigilar && v.geo_vigilando) {
        v.geo_vigilando = false;
        v.geo_motivo = NULL;
    }
    if (!activos && v.geo_fin_pendiente) {
        v.geo_fin_pendiente = false;
        v.geo.activa = false;
        motivo_tarea("geocerca desactivada (mision terminada)");
    }
}

/* Referencias del despegue (R2F-03): se guardan en cada armado nuevo. */
static void guardar_referencias_despegue(void)
{
    v.alt_ref_baro_m = v.baro_valido ? v.altura_m : NAN;
    v.alt_ref_gps_m = v.gps_fix ? v.gps_alt_m : NAN;
}

/* Con una misión activa en MODO_VUELO solo se arma con fix y dentro del radio del home del
 * plan (R2F-03). NULL = se puede. */
static const char *rechazo_geocerca_al_armar(char *texto, size_t tam)
{
    if (!v.geo.activa || v.arm.modo != MODO_VUELO || armado_motores_activos(&v.arm)) return NULL;
    if (!v.gps_fix || !geocerca_coordenada_valida(v.gps_lat, v.gps_lon)) return "armar: mision sin fix GPS";
    float d = geocerca_distancia_m(v.geo.home.lat, v.geo.home.lon, v.gps_lat, v.gps_lon);
    if (d > v.geo.radio_m) {
        snprintf(texto, tam, "armar: a %.0f m del home (max %.0f)", (double)d, (double)v.geo.radio_m);
        return texto;
    }
    return NULL;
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
    e->baro_valido = v.baro_valido;
    e->altura_m = v.altura_m;
    e->lidar_valido = v.lidar_valido;
    e->suelo_m = v.suelo_m;
    e->geocerca_motivo = v.geo_motivo;
    e->acel_valida = v.acel_valida;
    e->acel_g = v.acel_g;
    e->giro_dps = v.giro_dps;
}

static banco_entradas_t entradas_banco(void)
{
    return (banco_entradas_t){
        .permitido = v.arm.modo == MODO_BANCO && v.arm.estado == VUELO_DESARMADO && v.enlace.enlace_autorizado,
        .imu_lista = v.imu_lista && !v.imu_falla,
        .alabeo = v.kalman.alabeo,
        .cabeceo = v.kalman.cabeceo,
        .v_bateria = v.enlace.v_bateria,
    };
}

/* Acelerador de FLOTAR para el failsafe (L6-03): peso (Kconfig) / empuje común de la
 * linealización que se usa de verdad. Sin curvas ni tabla no se sabe (-1): el failsafe usa
 * el acelerador que llevaba el piloto. Solo se llama desarmado. */
static void configurar_armado(void)
{
    float comun = mezclador_curvas_comun_g();
    if (comun > 0.0f) {
        v.fuente_empuje = FUENTE_EMPUJE_CURVAS;
    } else if (v.tabla.valida) {
        comun = tabla_empuje_comun_g(&v.tabla);
        v.fuente_empuje = FUENTE_EMPUJE_TABLA;
    } else {
        v.fuente_empuje = FUENTE_EMPUJE_LINEAL;
    }
    ajustes_armado_t c;
    armado_ajustes_defecto(&c);
    c.acelerador_flotar = armado_flotar_estimado((float)CONFIG_DRON_PESO_G, comun);
    c.failsafe_factor = (float)CONFIG_DRON_FAILSAFE_FACTOR_PCT / 100.0f;
    c.failsafe_vel_bajada = (float)CONFIG_DRON_FAILSAFE_BAJADA_CM_S / 100.0f;
    c.failsafe_vel_bajada_alta = (float)CONFIG_DRON_FAILSAFE_BAJADA_ALTA_CM_S / 100.0f;
    c.suelo_lidar_m = (float)CONFIG_DRON_FAILSAFE_SUELO_CM / 100.0f;
    c.banco_acelerador_max = (float)CONFIG_DRON_BANCO_ACELERADOR_MAX_PCT / 100.0f;
#if CONFIG_DRON_BATERIA_ATERRIZAR
    c.bateria_aterrizar = true;
#else
    c.bateria_aterrizar = false;
#endif
    armado_configurar(&v.arm, &c);
}

static void aplicar_tabla(const tabla_empuje_t *t)
{
    v.tabla = *t;
    /* Una tabla mal medida (no creciente) haría que más señal diera menos empuje:
     * el mezclador la ignora y usa el mapeo lineal. */
    v.tabla.valida = t->valida && tabla_empuje_es_valida(t);
    configurar_armado();
}

/* R6/R7F-01: barómetro presente, con dato fresco, que no repite la lectura exacta y que en la
 * última ventana de 2 s se movió al menos BARO_RANGO_MIN_M (no está congelado con ruido mínimo). */
static bool baro_sano(void)
{
    return v.baro_valido && v.baro_igual_ms < BARO_TRABADO_MS && !v.baro_vigia.quieto;
}

static void atender_comando(const comando_vuelo_t *c, const entradas_armado_t *e, int64_t ahora_us)
{
    banco_entradas_t eb = entradas_banco();
    switch (c->tipo) {
    case CMD_ARMAR:
        if (banco_activo(&v.banco)) {
            motivo_tarea("armar: termina la prueba de banco");
            break;
        }
        /* L6-01: solo un armado NUEVO reinicia el acelerador y el PID. Un "armar" con el
         * dron ya armado (doble clic, segundo panel, reenvío) no toca nada. */
        if (v.baro_tomando_cero && !armado_motores_activos(&v.arm)) {
            motivo_tarea("armar: barometro tomando el cero");   /* R3F-12 */
            break;
        }
        /* R6 (R6F-01..04): sin barómetro sano la altura no es observable y el failsafe no puede
         * garantizar ni bajar suave ni no subir: en MODO_VUELO no se arma (en banco sí). */
        if (v.arm.modo == MODO_VUELO && !armado_motores_activos(&v.arm) && !baro_sano()) {
            motivo_tarea("armar: sin barometro (modo vuelo)");
            break;
        }
        {
            char texto[48];
            const char *rechazo = rechazo_geocerca_al_armar(texto, sizeof(texto));
            if (rechazo) {
                motivo_tarea(rechazo);
                break;
            }
        }
        if (armado_pedir_armar(&v.arm, e) == ARMAR_NUEVO) {
            v.acelerador = 0.0f;
            controlador_reset(&v.ctl);   /* sin integrales viejas al arrancar */
            guardar_referencias_despegue();
        }
        sincronizar_armado(true);
        break;
    case CMD_DESARMAR:
        banco_parar(&v.banco, NULL);
        armado_desarmar(&v.arm, "desarmar");
        sincronizar_armado(true);
        break;
    case CMD_PARO:
        /* Corte inmediato, sin rampa y sin esperar al final del paso. */
        banco_parar(&v.banco, NULL);
        armado_paro(&v.arm);
        esc_parar_todos();
        for (int i = 0; i < NUM_MOTORES; i++) v.motores_us[i] = ESC_US_PARADO;
        sincronizar_armado(true);
        break;
    case CMD_MODO:
        if (armado_pedir_modo(&v.arm, c->dato.modo) && c->dato.modo != MODO_BANCO) {
            banco_parar(&v.banco, NULL);
        }
        sincronizar_armado(true);
        break;
    case CMD_PID:
        /* Se acepta armado (para ajustar en el banco). fijar_ganancias no borra la
         * integral (salvo ki = 0, que la quita). El enlace ya validó los rangos. */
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
            /* L6-14: con las curvas medidas activas (Kconfig) la tabla se guarda pero NO se usa. */
            if (v.fuente_empuje == FUENTE_EMPUJE_CURVAS) {
                motivo_tarea(v.tabla.valida ? "tabla guardada; no se usa: curvas activas" : "tabla de empuje no valida");
            } else {
                motivo_tarea(v.tabla.valida ? "tabla de empuje aplicada" : "tabla de empuje no valida");
            }
        }
        break;
    case CMD_PROBAR_MOTOR:
        banco_probar_motor(&v.banco, &eb, c->dato.motor.indice, c->dato.motor.us, ahora_us);
        sincronizar_banco();
        break;
    case CMD_CALIBRAR_ESC:
        banco_calibrar(&v.banco, &eb, (banco_cal_t)c->dato.calibrar, ahora_us);
        sincronizar_banco();
        break;
    case CMD_GEOCERCA: {
        const geocerca_t *g = &c->dato.geocerca;
        bool activos = armado_motores_activos(&v.arm);
        if (!g->activa) {
            if (!v.geo.activa) {
                motivo_tarea("geocerca desactivada");
            } else if (activos) {
                /* R2F-07: en el aire no se quita: se quita al desarmar (tras aterrizar). */
                v.geo_fin_pendiente = true;
                motivo_tarea("geocerca: se quita al aterrizar");
            } else {
                v.geo.activa = false;
                v.geo_fin_pendiente = false;
                motivo_tarea("geocerca desactivada");
            }
            break;
        }
        if (!geocerca_parametros_validos(g->radio_m, g->altura_max_m) ||
            !geocerca_coordenada_valida(g->home.lat, g->home.lon)) {
            motivo_tarea("geocerca: radio/altura/home invalidos");
            break;
        }
        if (activos && v.geo.activa) {
            /* R2F-03/07: con una geocerca vigilando en el aire no se mueve el centro ni el techo. */
            motivo_tarea("geocerca: ya hay una en vuelo");
            break;
        }
        v.geo = *g;
        v.geo_fin_pendiente = false;
        v.geo_vigilando = false;   /* actualizar_geocerca la reinicia con el home del plan y la altura del despegue */
        v.geo_motivo = NULL;
        motivo_tarea("geocerca de mision activa");
        break;
    }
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
    t->imu_muestras_malas = v.est.muestras_malas;
    /* L6-14: "tabla_empuje" = la tabla de NVS se USA (no solo es válida). */
    t->tabla_empuje_valida = v.fuente_empuje == FUENTE_EMPUJE_TABLA;
    t->fuente_empuje = v.fuente_empuje;
    t->bateria_baja = v.arm.bateria_baja;
    t->geocerca_activa = v.geo.activa;
    t->geocerca_vigilando = v.geo_vigilando;
    t->geocerca_fin_pendiente = v.geo_fin_pendiente;
    t->geocerca_mision = v.geo.activa ? v.geo.mission_number : 0;
    t->geocerca_dist_m = v.geo_vigilando ? v.geo_mon.distancia_m : -1.0f;
    t->geocerca_alt_m = v.geo_vigilando && isfinite(v.geo_mon.altura_m) ? v.geo_mon.altura_m : -1.0f;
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
    leer_sensores();
    entradas_armado_t e;
    llenar_entradas(&e);

    /* 3) Comandos. Se vacía la cola: un PARO no debe esperar a otro ms. */
    comando_vuelo_t cmd;
    while (vuelo_tomar_comando(&cmd)) {
        atender_comando(&cmd, &e, ahora_us);
        llenar_entradas(&e);   /* el acelerador pudo cambiar al armar */
    }

    /* R7F-02: armado en tierra en modo vuelo (aún no despegó), el barómetro tiene que SEGUIR sano:
     * si se cae entre el armar y el despegue, se desarma (no despega sin altura observable). */
    /* R8F-04: con histéresis (BARO_TIERRA_MS seguido) y solo con el acelerador en ralentí: una falta
     * corta del dato (> 300 ms) ya no desarma, y nunca mientras el piloto da acelerador. */
    if (v.arm.estado == VUELO_ARMADO && v.arm.modo == MODO_VUELO && !v.arm.despego && !baro_sano() &&
        v.acelerador < ACELERADOR_DESPEGUE) {
        if (v.baro_malo_ms < 0xFFFF0000u) v.baro_malo_ms++;
    } else {
        v.baro_malo_ms = 0;
    }
    if (v.baro_malo_ms >= BARO_TIERRA_MS) {
        v.baro_malo_ms = 0;
        armado_desarmar(&v.arm, "sin barometro: desarmado en tierra");
        sincronizar_armado(true);
        llenar_entradas(&e);
    }

    /* 4) Transiciones automáticas. */
    float acel_usar = armado_paso(&v.arm, &e, LAZO_DT_S);
    sincronizar_armado(false);
    bool activos = armado_motores_activos(&v.arm);
    actualizar_geocerca(activos);

    /* El PID se reinicia al armar, al desarmar y en ERROR; NO al entrar a FAILSAFE: la
     * integral compensa el centro de gravedad justo cuando empieza el descenso (L6-10). */
    if (v.arm.estado != v.estado_lazo_previo) {
        if (armado_reiniciar_pid(v.estado_lazo_previo, v.arm.estado)) controlador_reset(&v.ctl);
        v.estado_lazo_previo = v.arm.estado;
    }
    if (!activos && v.hay_tabla_pendiente) {
        aplicar_tabla(&v.tabla_pendiente);
        v.hay_tabla_pendiente = false;
    }

    /* 5) Acelerador. Palancas viejas (> 300 ms) no lo mueven: se mantiene (plan 5.8). */
    bool vigente = v.enlace.hay_palancas && v.enlace.ms_sin_control <= CONTROL_VIGENTE_MS;
    if (v.arm.estado == VUELO_ARMADO) {
        float palanca = vigente ? v.enlace.palancas.potencia : 0.0f;
        /* En banco, tope por debajo de flotar (L6-05). */
        v.acelerador = armado_limitar_acelerador(&v.arm, acelerador_actualizar(v.acelerador, palanca, LAZO_DT_S));
        /* R8F-04: en tierra (sin despegar, o aterrizado armado) y sin baro sano no pasa del umbral de
         * despegue mientras corre la histéresis: no vuelve a despegar sin altura observable. */
        if (v.arm.modo == MODO_VUELO && !v.arm.despego && !baro_sano() && v.acelerador > ACELERADOR_DESPEGUE - 0.01f)
            v.acelerador = ACELERADOR_DESPEGUE - 0.01f;
        acel_usar = v.acelerador;
    } else if (v.arm.estado == VUELO_FAILSAFE) {
        v.acelerador = acel_usar;   /* el descenso del armado */
    } else {
        v.acelerador = 0.0f;
    }

    if (activos) {
        banco_cancelar(&v.banco, NULL);   /* y marca la batería como vista (R4F-04) */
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
         *    ESC no tenga que arrancar desde cero en el aire). Ya en el aire, el
         *    acelerador a 0 conserva las correcciones de actitud (airmode, L6-04). */
        salida_mezcla_t sal;
        mezclador_mezclar_aire(&mezcla, &v.tabla, RALENTI_ARMADO, armado_en_vuelo(&v.arm), &sal);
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
        /* Banco: permiso (banco + desarmado + enlace), IMU lista, corte por volteo,
         * tiempos y rampa: todo en banco.c. */
        banco_entradas_t eb = entradas_banco();
        if (v.arm.estado == VUELO_ERROR) eb.permitido = false;
        uint16_t us[NUM_MOTORES];
        bool girando = banco_paso(&v.banco, &eb, ahora_us, RAMPA_PASO_US, us);
        sincronizar_banco();
        if (girando) {
            memcpy(v.motores_us, us, sizeof(v.motores_us));
            esc_escribir(v.motores_us);
        } else {
            for (int i = 0; i < NUM_MOTORES; i++) v.motores_us[i] = ESC_US_PARADO;
            esc_parar_todos();
        }
    }

    publicar();
}

/* Fuerza específica vertical (g, + = arriba) desde el vector FRD y la actitud (grados). */
#define TAU_GIRO_FS_S 0.03f
static float acel_vertical_g(const vec3_t *f, float alabeo_deg, float cabeceo_deg)
{
    const float rad = 3.14159265f / 180.0f;
    float sf = sinf(alabeo_deg * rad), cf = cosf(alabeo_deg * rad);
    float st = sinf(cabeceo_deg * rad), ct = cosf(cabeceo_deg * rad);
    return st * f->x - sf * ct * f->y - cf * ct * f->z;
}

static void procesar_muestra(const mpu_data_t *d, int64_t ahora_us)
{
    const float acel[3] = {d->ax, d->ay, d->az};
    const float giro[3] = {d->gx, d->gy, d->gz};
    muestra_imu_t m;
    imu_a_cuerpo(&ORIENTACION, acel, giro, &m);       /* 1) */
    estimador_paso(&v.est, &m, LAZO_DT_S);            /* 2) dt = reloj del sensor */
    estimador_kalman(&v.est, &v.kalman);
    /* Para el failsafe (armado.c), R4F-01: fuerza específica VERTICAL (marco tierra, + = arriba)
     * = el vector FRD proyectado con la actitud del Kalman. Es lineal en la vibración: la lateral
     * no suma y la vertical promedia 0 (el módulo |a| la rectificaba: +5-10 % con ±0.5 g, y el
     * failsafe bajaba a 5-13 m/s). Quieto: (0, 0, -1) nivelado -> 1 g; inclinado o en pendiente,
     * también 1 g. El giro se filtra POR EJE antes del módulo (mismo motivo). */
    v.acel_g = acel_vertical_g(&m.acel_g, v.kalman.alabeo, v.kalman.cabeceo);
    const float k_giro = LAZO_DT_S / (TAU_GIRO_FS_S + LAZO_DT_S);
    v.giro_f[0] += (m.giro_dps.x - v.giro_f[0]) * k_giro;
    v.giro_f[1] += (m.giro_dps.y - v.giro_f[1]) * k_giro;
    v.giro_f[2] += (m.giro_dps.z - v.giro_f[2]) * k_giro;
    v.giro_dps = sqrtf(v.giro_f[0] * v.giro_f[0] + v.giro_f[1] * v.giro_f[1] + v.giro_f[2] * v.giro_f[2]);
    v.acel_valida = isfinite(v.acel_g) && isfinite(v.giro_dps);
    if (!isfinite(v.giro_dps)) v.giro_f[0] = v.giro_f[1] = v.giro_f[2] = 0.0f;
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
        /* El vigía externo cortó las salidas (esta tarea estuvo parada con un motor
         * girando): ya no se confía en el lazo -> ERROR (L6-13). */
        if (esc_vigia_disparado()) v.lazo_atrasado = true;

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
                /* Si el reinicio del FIFO falla, el driver lo reintenta y, si el FIFO quedó
                 * apagado, lo rehabilita solo en mpu_fifo_read (L7-06). */
                if (mpu_fifo_reset(v.imu) != ESP_OK) v.errores_i2c++;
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
            (v.imu_falla || v.lazo_atrasado || v.arm.estado == VUELO_ERROR || banco_activo(&v.banco))) {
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
    banco_iniciar(&v.banco, CONFIG_DRON_CALIBRAR_MAX_S);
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
        /* Acelerador de flotar para el failsafe (con la linealización ya decidida). */
        configurar_armado();
        if (v.arm.ajustes.acelerador_flotar > 0.0f) {
            ESP_LOGI(TAG, "failsafe: flota al %.0f %% (peso %d g), desciende al %.0f %%",
                     (double)(v.arm.ajustes.acelerador_flotar * 100.0f), CONFIG_DRON_PESO_G,
                     (double)(v.arm.ajustes.acelerador_flotar * v.arm.ajustes.failsafe_factor * 100.0f));
            if (v.arm.ajustes.acelerador_flotar > 0.9f) {
                ESP_LOGW(TAG, "empuje/peso bajo: flota por encima del 90 %% (sin margen para corregir)");
            }
        } else {
            ESP_LOGW(TAG, "failsafe: sin curvas ni tabla no se conoce el acelerador de flotar; "
                          "se usará el que lleve el piloto");
        }
        if (esc_vigia_iniciar(VIGIA_ESC_MS) != ESP_OK) ESP_LOGE(TAG, "no se pudo crear el vigía de los ESC");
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
