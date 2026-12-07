/*
 * test_tarea_vuelo.c — main/tarea_vuelo.c REAL (incluido) con stubs mínimos de IMU, ESC, cola y
 * sensores: se llama paso_de_vuelo() como el lazo de 1 kHz. Auditoría R2 del firmware:
 * R2F-02 (la geocerca persiste tras desarmar en tierra), R2F-03 (centro = home del plan,
 * altura sobre el despegue), R2F-06 (sin airmode en tierra) y R2F-07 (en vuelo nadie quita ni
 * mueve la geocerca). Basado en el arnés del auditor (scratchpad r2fw/arnes_vuelo.c).
 */
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "tarea_vuelo.c"

/* ---- reloj y FreeRTOS ---- */
static int64_t reloj_us;
int64_t esp_timer_get_time(void) { return reloj_us; }
void vTaskDelay(TickType_t t) { reloj_us += (int64_t)t * 1000; }
void vTaskDelayUntil(TickType_t *p, TickType_t i) { (void)p; reloj_us += (int64_t)i * 1000; }
TickType_t xTaskGetTickCount(void) { return (TickType_t)(reloj_us / 1000); }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return NULL; }
UBaseType_t uxTaskPriorityGet(TaskHandle_t t) { (void)t; return 23; }
BaseType_t xPortGetCoreID(void) { return 1; }
/* ---- IMU (no se usa: se llama paso_de_vuelo directo) ---- */
esp_err_t mpu_fifo_start(mpu_handle_t d) { (void)d; return ESP_OK; }
esp_err_t mpu_fifo_reset(mpu_handle_t d) { (void)d; return ESP_OK; }
int mpu_fifo_read(mpu_handle_t d, mpu_raw_t *o, int m) { (void)d; (void)o; (void)m; return 0; }
void mpu_convert(mpu_handle_t d, const mpu_raw_t *r, mpu_data_t *o) { (void)d; (void)r; memset(o, 0, sizeof(*o)); }
uint32_t mpu_wait_sample(TickType_t t) { (void)t; return 0; }
esp_err_t mpu_int_attach(mpu_handle_t d, TaskHandle_t t) { (void)d; (void)t; return ESP_FAIL; }
esp_err_t mpu_read_raw(mpu_handle_t d, mpu_raw_t *r) { (void)d; (void)r; return ESP_FAIL; }
esp_err_t mpu_read(mpu_handle_t d, mpu_data_t *o) { (void)d; (void)o; return ESP_FAIL; }
esp_err_t mpu_calibrate_gyro(mpu_handle_t d, int n) { (void)d; (void)n; return ESP_FAIL; }
/* ---- ESC ---- */
static uint16_t esc_us[NUM_MOTORES];
void esc_escribir(const uint16_t us[NUM_MOTORES]) { memcpy(esc_us, us, sizeof(esc_us)); }
void esc_parar_todos(void) { for (int i = 0; i < NUM_MOTORES; i++) esc_us[i] = ESC_US_PARADO; }
esp_err_t esc_vigia_iniciar(uint32_t l) { (void)l; return ESP_OK; }
bool esc_vigia_disparado(void) { return false; }
/* ---- vuelo_estado (lado núcleo 1) ---- */
static comando_vuelo_t cola[16]; static int cola_n;
static void encolar(comando_vuelo_t c) { cola[cola_n++] = c; }
bool vuelo_tomar_comando(comando_vuelo_t *c) { if (!cola_n) return false; *c = cola[0]; memmove(cola, cola + 1, sizeof(cola[0]) * (size_t)--cola_n); return true; }
static entradas_enlace_t ent;
void vuelo_leer_entradas(entradas_enlace_t *e) { *e = ent; }
static telemetria_vuelo_t tel_pub;
void vuelo_escribir_telemetria(const telemetria_vuelo_t *t) { tel_pub = *t; }
/* ---- sensores ---- */
static estado_sensores_t sens;
void sensores_leer(estado_sensores_t *c) { *c = sens; }

static int fallos;
#define REVISA(c, ...) do { if (c) { printf("ok    "); } else { printf("FALLA "); fallos++; } printf(__VA_ARGS__); printf("\n"); } while (0)

static void iniciar(void)
{
    static const ganancias_pid_t pid[NUM_EJES_PID] = PID_DEFECTO;
    static const kalman_ajuste_t kal = KALMAN_AJUSTE_DEFECTO;
    memset(&v, 0, sizeof(v));
    v.esc_ok = true;
    banco_iniciar(&v.banco, CONFIG_DRON_CALIBRAR_MAX_S);
    for (int i = 0; i < NUM_MOTORES; i++) v.motores_us[i] = ESC_US_PARADO;
    armado_iniciar(&v.arm);
    v.estado_visto = v.arm.estado; v.modo_visto = v.arm.modo; v.estado_lazo_previo = v.arm.estado;
    estimador_iniciar(&v.est, &kal);
    controlador_iniciar(&v.ctl, pid);
    tabla_empuje_t t0; memset(&t0, 0, sizeof(t0)); aplicar_tabla(&t0);
    mezclador_fijar_curvas(CURVAS_EMPUJE_MEDIDAS);
    configurar_armado();
    v.imu_lista = true;
    memset(&ent, 0, sizeof(ent));
    ent.enlace_autorizado = true; ent.hay_palancas = true; ent.ms_sin_control = 0; ent.v_bateria = -1.0f;
    memset(&sens, 0, sizeof(sens));
    sens.con_baro = sens.con_gps = sens.con_lidar = true;
    sens.baro.listo = true; sens.baro.altura_m = 0.0f;
    sens.gps.listo = true; sens.gps.fix = true;
    cola_n = 0; reloj_us = 1000000;
}
static void pasos(int n) { for (int i = 0; i < n; i++) { reloj_us += 1000; paso_de_vuelo(reloj_us); } }
/* Desplaza la posición GPS "metros" al este del punto (lat, lon). */
static double lon_mas(double lat, double lon, double metros) { return lon + metros / (111320.0 * cos(lat * M_PI / 180.0)); }
static comando_vuelo_t cmd(tipo_comando_t t) { comando_vuelo_t c; memset(&c, 0, sizeof(c)); c.tipo = t; return c; }
static comando_vuelo_t cmd_modo(modo_t m) { comando_vuelo_t c = cmd(CMD_MODO); c.dato.modo = m; return c; }
static comando_vuelo_t geocerca(double lat, double lon, float radio, float alt)
{
    comando_vuelo_t c = cmd(CMD_GEOCERCA);
    c.dato.geocerca = (geocerca_t){.activa = true, .mission_number = 7, .home = {lat, lon, 0}, .radio_m = radio, .altura_max_m = alt};
    return c;
}
/* Sube el acelerador a ~0.5 (en_vuelo) con la palanca y la suelta. */
static void despegar(void) { ent.palancas.potencia = 1.0f; pasos(1500); ent.palancas.potencia = 0.0f; pasos(10); }

static const double H_LAT = 21.16, H_LON = -86.85;

int main(void)
{
    /* R2F-A: la geocerca de una misión aceptada se pierde EN SILENCIO tras un armar/desarmar en tierra. */
    iniciar();
    sens.gps.latitud = H_LAT; sens.gps.longitud = H_LON;
    encolar(geocerca(H_LAT, H_LON, 100.0f, 50.0f)); pasos(5);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    REVISA(v.arm.estado == VUELO_ARMADO && v.geo_vigilando, "armado con mision: geocerca vigilando");
    encolar(cmd(CMD_DESARMAR)); pasos(20);
    REVISA(v.geo.activa, "tras desarmar en tierra (sin volar) la geocerca de la mision sigue activa (geo.activa=%d)", v.geo.activa);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    despegar();
    sens.gps.longitud = lon_mas(H_LAT, H_LON, 500.0);   /* 500 m > 100 + 20 */
    pasos(200);
    REVISA(v.arm.estado == VUELO_FAILSAFE, "re-armado y a 500 m del home con radio 100: FAILSAFE (estado=%d, motivo='%s')", v.arm.estado, v.arm.motivo);

    /* R2F-B: el centro de la geocerca a bordo no es el home del plan (contrato §7.3). */
    iniciar();
    sens.gps.latitud = H_LAT; sens.gps.longitud = lon_mas(H_LAT, H_LON, 90.0);   /* la API acepta: 90 m <= radio */
    encolar(geocerca(H_LAT, H_LON, 100.0f, 50.0f)); pasos(5);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    despegar();
    sens.gps.longitud = lon_mas(H_LAT, H_LON, 200.0);   /* 200 m del home del plan (> 120), 110 m del punto de armado */
    pasos(200);
    REVISA(v.arm.estado == VUELO_FAILSAFE, "a 200 m del home del PLAN (radio 100 + 20): FAILSAFE (estado=%d, dist a bordo=%.0f m)", v.arm.estado, (double)v.geo_mon.distancia_m);

    /* R2F-B (altura): misión recibida ya en el aire a 100 m: el techo se mide desde ahí. */
    iniciar();
    sens.gps.latitud = H_LAT; sens.gps.longitud = H_LON;
    encolar(cmd(CMD_ARMAR)); pasos(20);
    despegar();
    sens.baro.altura_m = 100.0f; pasos(50);
    encolar(geocerca(H_LAT, H_LON, 100.0f, 50.0f)); pasos(50);
    sens.baro.altura_m = 140.0f; pasos(200);
    REVISA(v.arm.estado == VUELO_FAILSAFE, "mision aceptada a 100 m y sube a 140 m (techo 50 m sobre el home): FAILSAFE (estado=%d, altura a bordo=%.0f m)", v.arm.estado, (double)v.geo_mon.altura_m);

    /* R2F-C: airmode en tierra tras aterrizar (en_vuelo no se borra al aterrizar). */
    iniciar();
    encolar(cmd(CMD_ARMAR)); pasos(20);
    despegar();
    ent.palancas.potencia = -1.0f; pasos(3000); ent.palancas.potencia = 0.0f;   /* acelerador a 0: aterrizó */
    v.kalman.alabeo = 8.0f;   /* apoyado en un terreno con 8 grados de pendiente; giro = 0 */
    /* el estimador se recalcula en cada muestra real; aquí se fija la actitud medida a mano */
    for (int i = 0; i < 500; i++) { reloj_us += 1000; v.kalman.alabeo = 8.0f; v.kalman.vel_alabeo = 0; paso_de_vuelo(reloj_us); }
    uint16_t con_pendiente[NUM_MOTORES];
    memcpy(con_pendiente, v.motores_us, sizeof(con_pendiente));
    /* Referencia: el mismo dron apoyado y nivelado (= ralentí; cada motor tiene su propio
     * arranque CONFIG_DRON_ARRANQUE_Mx_US, así que M1 y M3 no son iguales entre sí). */
    for (int i = 0; i < 500; i++) { reloj_us += 1000; v.kalman.alabeo = 0.0f; v.kalman.vel_alabeo = 0; paso_de_vuelo(reloj_us); }
    int peor = 0;
    for (int i = 0; i < NUM_MOTORES; i++) { int d = abs((int)con_pendiente[i] - (int)v.motores_us[i]); if (d > peor) peor = d; }
    REVISA(v.acelerador == 0.0f && peor <= 3, "apoyado con acelerador 0 tras aterrizar: motores al ralenti, sin corregir la pendiente (us %u %u %u %u vs nivelado %u %u %u %u, en_vuelo=%d)",
           con_pendiente[0], con_pendiente[1], con_pendiente[2], con_pendiente[3], v.motores_us[0], v.motores_us[1], v.motores_us[2], v.motores_us[3], v.arm.en_vuelo);

    /* R2F-07 (vuelo): abortar en el aire NO quita la geocerca; se quita al desarmar. */
    iniciar();
    sens.gps.latitud = H_LAT; sens.gps.longitud = H_LON;
    encolar(geocerca(H_LAT, H_LON, 100.0f, 50.0f)); pasos(5);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    despegar();
    comando_vuelo_t fin = cmd(CMD_GEOCERCA);   /* activa = false */
    encolar(fin); pasos(20);
    REVISA(v.geo.activa && v.geo_vigilando && v.geo_fin_pendiente, "abortar en vuelo: la geocerca sigue vigilando (fin pendiente)");
    REVISA(tel_pub.geocerca_activa && tel_pub.geocerca_fin_pendiente && tel_pub.geocerca_mision == 7,
           "telemetria: geocerca activa, fin pendiente, mision 7");
    /* Otra misión en vuelo (otro centro): no mueve la geocerca. */
    encolar(geocerca(H_LAT + 0.5, H_LON, 8000.0f, 122.0f)); pasos(20);
    REVISA(v.geo.home.lat == H_LAT && v.geo.radio_m == 100.0f, "nueva geocerca en vuelo rechazada (motivo '%s')", v.motivo);
    sens.gps.longitud = lon_mas(H_LAT, H_LON, 500.0);
    pasos(200);
    REVISA(v.arm.estado == VUELO_FAILSAFE, "tras el abortar en vuelo, fuera del radio: FAILSAFE igual (estado=%d)", v.arm.estado);
    encolar(cmd(CMD_PARO)); pasos(20);
    REVISA(!v.geo.activa && !v.geo_fin_pendiente, "al desarmar se aplica el fin pendiente (geo.activa=%d)", v.geo.activa);

    /* R2F-03 (armado): con misión, solo con fix y dentro del radio del home del plan. */
    iniciar();
    sens.gps.latitud = H_LAT; sens.gps.longitud = lon_mas(H_LAT, H_LON, 150.0);
    encolar(geocerca(H_LAT, H_LON, 100.0f, 50.0f)); pasos(5);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    REVISA(v.arm.estado == VUELO_DESARMADO, "armar a 150 m del home del plan (radio 100): rechazado ('%s')", v.motivo);
    sens.gps.fix = false; sens.gps.longitud = H_LON; pasos(20);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    REVISA(v.arm.estado == VUELO_DESARMADO, "armar con mision sin fix: rechazado ('%s')", v.motivo);
    sens.gps.fix = true; pasos(20);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    REVISA(v.arm.estado == VUELO_ARMADO, "con fix en el home: arma");
    /* Sin misión, el GPS no importa (vuelo manual, banco). */
    iniciar();
    sens.gps.fix = false;
    encolar(cmd(CMD_ARMAR)); pasos(20);
    REVISA(v.arm.estado == VUELO_ARMADO, "sin mision arma sin GPS");

    /* R3F-05 era "baro SIN dato al armar": desde R6 eso ya no arma en modo vuelo (sin barómetro
     * sano la altura no es observable). En banco sí arma. Barómetro trabado (misma lectura exacta
     * más de 1 s): tampoco. */
    iniciar();
    {
        const double GPS0 = 2240.0;
        sens.gps.latitud = H_LAT; sens.gps.longitud = H_LON; sens.gps.altitud_m = (float)GPS0;
        encolar(geocerca(H_LAT, H_LON, 100.0f, 50.0f)); pasos(5);
        sens.baro.listo = false; pasos(20);
        encolar(cmd(CMD_ARMAR)); pasos(20);
        REVISA(v.arm.estado == VUELO_DESARMADO && strstr(v.motivo, "sin barometro") != NULL,
               "R6: baro sin dato al armar (modo vuelo): rechazado ('%s')", v.motivo);
        sens.baro.listo = true; sens.baro.altura_m = 0.37f; pasos(20);
        encolar(cmd(CMD_ARMAR)); pasos(20);
        REVISA(v.arm.estado == VUELO_ARMADO, "R6: con el baro de vuelta, arma");
        encolar(cmd(CMD_DESARMAR)); pasos(20);
        pasos(1200);   /* la altura no cambió en 1.2 s: trabado */
        encolar(cmd(CMD_ARMAR)); pasos(20);
        REVISA(v.arm.estado == VUELO_DESARMADO && strstr(v.motivo, "sin barometro") != NULL,
               "R6: baro trabado (misma lectura > 1 s): rechazado ('%s')", v.motivo);
        sens.baro.altura_m = 0.41f; pasos(20);
        encolar(cmd(CMD_ARMAR)); pasos(20);
        REVISA(v.arm.estado == VUELO_ARMADO, "R6: el baro vuelve a cambiar: arma");
    }
    iniciar();
    {
        sens.baro.listo = false; pasos(20);
        encolar(cmd_modo(MODO_BANCO)); pasos(20);
        encolar(cmd(CMD_ARMAR)); pasos(20);
        REVISA(v.arm.modo == MODO_BANCO && v.arm.estado == VUELO_ARMADO, "R6: en banco arma sin barometro (modo=%d estado=%d '%s')",
               v.arm.modo, v.arm.estado, v.motivo);
    }
    /* R7F-02: armado en tierra (sin despegar), si el baro se cae se desarma. */
    iniciar();
    {
        sens.baro.altura_m = 0.21f; pasos(20);
        encolar(cmd(CMD_ARMAR)); pasos(20);
        int armo = v.arm.estado == VUELO_ARMADO;
        sens.baro.listo = false; pasos(500);
        int sigue = v.arm.estado == VUELO_ARMADO;   /* R8F-04: histéresis de 1 s */
        pasos(700);
        REVISA(armo && sigue && v.arm.estado == VUELO_DESARMADO && strstr(v.motivo, "sin barometro") != NULL,
               "R7F-02/R8F-04: el baro se cae armado en tierra: a los 0.5 s sigue armado (%d), al 1.2 s desarma ('%s')", sigue, v.motivo);
    }
    /* R7F-01: baro "congelado con ruido" (+-1 mm, nunca repite exacto) 2.5 s: no arma. */
    iniciar();
    {
        for (int i = 0; i < 250; i++) { sens.baro.altura_m = 0.30f + ((i & 1) ? 0.0008f : -0.0008f); pasos(10); }
        encolar(cmd(CMD_ARMAR)); pasos(20);
        REVISA(v.arm.estado == VUELO_DESARMADO && strstr(v.motivo, "sin barometro") != NULL,
               "R7F-01: baro congelado con 1 mm de ruido: armar rechazado ('%s')", v.motivo);
        for (int i = 0; i < 250; i++) { sens.baro.altura_m = 0.30f + ((i & 1) ? 0.03f : -0.03f); pasos(10); }
        encolar(cmd(CMD_ARMAR)); pasos(20);
        REVISA(v.arm.estado == VUELO_ARMADO, "R7F-01: con ruido normal (cm) arma ('%s')", v.motivo);
    }
    /* R3F-12: con el barómetro tomando el cero (cero_altura, ~1.3 s) no se arma. */
    iniciar();
    sens.baro.tomando_cero = true; pasos(20);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    REVISA(v.arm.estado == VUELO_DESARMADO && strstr(v.motivo, "cero") != NULL, "R3F-12: armar con cero_altura en curso: rechazado ('%s')", v.motivo);
    sens.baro.tomando_cero = false; pasos(20);
    encolar(cmd(CMD_ARMAR)); pasos(20);
    REVISA(v.arm.estado == VUELO_ARMADO, "R3F-12: terminado el cero, arma");
    /* R3F-10 (arnés R3-G3 con acelerómetro): FAILSAFE apoyado en 8 grados -> la sonda quita el
     * airmode (los 4 motores sin "enderezar") y desarma. */
    iniciar();
    v.acel_valida = true; v.acel_g = 1.0f; v.giro_dps = 2.0f;
    encolar(cmd(CMD_ARMAR)); pasos(20);
    despegar();
    ent.enlace_autorizado = false;
    sens.baro.listo = false; sens.con_lidar = false;
    {
        int sin_airmode = 0, ms = 0, peor = 0;
        for (ms = 0; ms < 15000 && v.arm.estado != VUELO_DESARMADO; ms++) {
            reloj_us += 1000; v.kalman.alabeo = 8.0f; v.kalman.vel_alabeo = 0; paso_de_vuelo(reloj_us);
            if (v.arm.estado == VUELO_FAILSAFE && !v.arm.en_vuelo) {
                sin_airmode = 1;
                int d = abs((int)v.motores_us[0] - (int)v.motores_us[1]);
                if (d > peor) peor = d;
            }
        }
        REVISA(sin_airmode && v.arm.estado == VUELO_DESARMADO && strstr(v.arm.motivo, "sonda") != NULL,
               "R3F-10: FAILSAFE apoyado en 8 grados: sin airmode en la sonda y desarma a los %d ms ('%s')", ms, v.arm.motivo);
    }

    /* R4F-01: el failsafe recibe la fuerza específica VERTICAL (vector FRD con la actitud), no
     * |a|: quieto vale 1 g con cualquier inclinación y la vibración lateral NO la sesga (|a| la
     * rectificaba: +12 % con +-0.5 g por eje). */
    {
        const float rad = 3.14159265f / 180.0f;
        vec3_t quieto = {0.0f, 0.0f, -1.0f};
        REVISA(fabsf(acel_vertical_g(&quieto, 0.0f, 0.0f) - 1.0f) < 1e-6f, "R4F-01: nivelado y quieto: 1 g");
        float fi = 25.0f, th = -12.0f;
        vec3_t incl = {sinf(th * rad), -sinf(fi * rad) * cosf(th * rad), -cosf(fi * rad) * cosf(th * rad)};
        REVISA(fabsf(acel_vertical_g(&incl, fi, th) - 1.0f) < 1e-5f, "R4F-01: inclinado (25, -12 grados) y quieto: 1 g (%.6f)",
               (double)acel_vertical_g(&incl, fi, th));
        double suma_v = 0, suma_mod = 0;
        int n = 0;
        for (int i = 0; i < 1000; i++) {
            float t = (float)i * 0.001f;
            vec3_t f = {0.5f * sinf(2.0f * 3.14159265f * 80.0f * t), 0.5f * sinf(2.0f * 3.14159265f * 93.0f * t + 1.7f),
                        -1.0f + 0.3f * sinf(2.0f * 3.14159265f * 86.0f * t)};
            suma_v += acel_vertical_g(&f, 0.0f, 0.0f);
            suma_mod += sqrt((double)(f.x * f.x + f.y * f.y + f.z * f.z));
            n++;
        }
        REVISA(fabs(suma_v / n - 1.0) < 0.005 && suma_mod / n > 1.05, "R4F-01: vibracion +-0.5 g XY y +-0.3 g Z: media vertical %.4f g (|a| daba %.4f g)",
               suma_v / n, suma_mod / n);
    }
    /* R4F-04: armar (motores activos) marca la batería como vista en el banco; desarmar o
     * paro desde el panel sin haber armado, no. */
    iniciar();
    encolar(cmd(CMD_PARO)); pasos(20);
    REVISA(!v.banco.bateria_vista, "R4F-04: paro sin armar: la bateria no se da por vista");
    encolar(cmd(CMD_ARMAR)); pasos(20);
    encolar(cmd(CMD_DESARMAR)); pasos(20);
    REVISA(v.banco.bateria_vista, "R4F-04: tras armar en este arranque, un \"max\" sin ADC se rechaza (bateria_vista)");

    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO OK", fallos);
    return fallos ? 1 : 0;
}
