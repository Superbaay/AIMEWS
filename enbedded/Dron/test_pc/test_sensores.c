/*
 * test_sensores.c — pruebas en la PC de los parsers y drivers de sensores (auditoría R1, lote L7).
 * Se compilan los fuentes REALES (neo6m_nmea.c, tfminiplus_proto.c, ms5611.c, mpu6x00.c y
 * main/tarea_barometro.c) sobre el ESP-IDF simulado de mock_idf.c (reloj, tareas y un bus I2C
 * con un MPU y un MS5607 simulados, con inyección de fallos).
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "mock_idf.h"
#include "mpu6x00.h"
#include "ms5611.h"
#include "neo6m.h"
#include "sensores.h"
#include "tfminiplus.h"

static int fallos = 0, comprobaciones = 0;
#define COMPROBAR(c)                                                       \
    do {                                                                   \
        comprobaciones++;                                                  \
        if (!(c)) {                                                        \
            fallos++;                                                      \
            printf("  FALLO %s:%d: %s\n", __FILE__, __LINE__, #c);         \
        }                                                                  \
    } while (0)

static void nmea(char *out, const char *cuerpo)
{
    uint8_t x = 0;
    for (const char *p = cuerpo; *p; p++) x ^= (uint8_t)*p;
    sprintf(out, "$%s*%02X", cuerpo, x);
}

/* ================================================================== NMEA (GPS) */

static void prueba_checksum(void)   /* L7-08 */
{
    char l[200], crlf[210];
    nmea(l, "GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");
    COMPROBAR(neo6m_nmea_checksum_ok(l));
    snprintf(crlf, sizeof crlf, "%s\r\n", l);
    COMPROBAR(neo6m_nmea_checksum_ok(crlf));
    strcat(l, "ZZZ,basura");   /* antes: basura tras *hh aceptada */
    COMPROBAR(!neo6m_nmea_checksum_ok(l));
    static const char corto[3] = {'$', '*', '\0'};     /* antes: leía fuera de la cadena */
    COMPROBAR(!neo6m_nmea_checksum_ok(corto));
    static const char corto2[4] = {'$', '*', '4', '\0'};
    COMPROBAR(!neo6m_nmea_checksum_ok(corto2));
}

static void prueba_coordenadas(void)   /* L7-07 */
{
    neo6m_data_t d;
    char l[200];
    memset(&d, 0, sizeof d);
    nmea(l, "GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W");
    COMPROBAR(neo6m_nmea_parse(&d, l) == ESP_OK);
    COMPROBAR(d.valid && fabs(d.lat - 48.1173) < 1e-4 && fabs(d.lon - 11.5166667) < 1e-4);
    nmea(l, "GPRMC,123520,A,1925.000,,09908.000,W,022.4,084.4,230394,003.1,W");   /* sin hemisferio */
    neo6m_nmea_parse(&d, l);
    COMPROBAR(!d.valid);
    const char *malas[] = {
        "GPRMC,123519,A,9999.999,N,99999.000,E,022.4,084.4,230394,003.1,W",
        "GPRMC,123519,A,4875.000,N,01131.000,E,022.4,084.4,230394,003.1,W",
        "GPRMC,123519,A,4807.038,X,01131.000,E,022.4,084.4,230394,003.1,W",
        "GPRMC,123519,A,4807.038,N,01131.000,N,022.4,084.4,230394,003.1,W",
        "GPRMC,123519,A,48O7.038,N,01131.000,E,022.4,084.4,230394,003.1,W",
        "GPRMC,123519,A,4807.0.38,N,01131.000,E,022.4,084.4,230394,003.1,W",
        "GPRMC,123519,A,9100.000,N,01131.000,E,022.4,084.4,230394,003.1,W",
    };
    for (unsigned i = 0; i < sizeof(malas) / sizeof(malas[0]); i++) {
        memset(&d, 0, sizeof d);
        nmea(l, malas[i]);
        neo6m_nmea_parse(&d, l);
        COMPROBAR(!d.valid);
    }
    memset(&d, 0, sizeof d);
    nmea(l, "GPRMC,123519,A,1925.956,S,09907.991,W,0.0,0.0,041226,,");
    neo6m_nmea_parse(&d, l);
    COMPROBAR(d.valid && d.lat < -19.4 && d.lon < -99.1);
    memset(&d, 0, sizeof d);
    nmea(l, "GPGGA,123519,4807.038,N,99999.000,E,1,08,0.9,545.4,M,46.9,M,,");
    neo6m_nmea_parse(&d, l);
    COMPROBAR(d.quality == 0);
    nmea(l, "GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");
    neo6m_nmea_parse(&d, l);
    COMPROBAR(d.quality == 1 && fabs(d.lat - 48.1173) < 1e-4);
}

static void prueba_hora_fecha(void)   /* L7-09 */
{
    neo6m_data_t d;
    char l[200];
    memset(&d, 0, sizeof d);
    nmea(l, "GPRMC,9X:Z19,A,4807.038,N,01131.000,E,022.4,084.4,231394,003.1,W");
    neo6m_nmea_parse(&d, l);
    COMPROBAR(!d.time_valid && !d.date_valid);
    COMPROBAR(neo6m_unix_time(&d) == (time_t)-1);
    nmea(l, "GPRMC,250000,A,4807.038,N,01131.000,E,022.4,084.4,320194,003.1,W");
    neo6m_nmea_parse(&d, l);
    COMPROBAR(!d.time_valid && !d.date_valid);
    nmea(l, "GPRMC,235959.50,A,4807.038,N,01131.000,E,022.4,084.4,311226,003.1,W");
    neo6m_nmea_parse(&d, l);
    COMPROBAR(d.time_valid && d.hour == 23 && d.minute == 59 && d.second == 59 && d.millis == 500);
    COMPROBAR(d.date_valid && d.day == 31 && d.month == 12 && d.year == 2026);
}

static void prueba_ubx_copia(void)   /* L7-10 */
{
    uint8_t src[100], dst[16];
    for (int i = 0; i < 100; i++) src[i] = (uint8_t)i;
    bool trunc = false;
    COMPROBAR(neo6m_ubx_copy(dst, sizeof dst, src, sizeof src, &trunc) == 16 && trunc && dst[15] == 15);
    COMPROBAR(neo6m_ubx_copy(dst, sizeof dst, src, 8, &trunc) == 8 && !trunc);
    COMPROBAR(neo6m_ubx_copy(NULL, 0, src, 8, &trunc) == 0 && trunc);
}

static void prueba_epoca_sin_rmc(void)   /* L7-12 */
{
    neo6m_data_t d;
    char l[200];
    memset(&d, 0, sizeof d);
    nmea(l, "GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W");
    neo6m_nmea_parse(&d, l);
    d.rmc_us = 1000000;                       /* el driver lo pone al recibir un RMC bueno */
    neo6m_epoch_close(&d, 1200000, 2030000);
    COMPROBAR(d.valid);
    neo6m_epoch_close(&d, 4000000, 2030000);  /* 3 s sin RMC (checksum malo, frases cortadas) */
    COMPROBAR(!d.valid && d.quality == 0);
    memset(&d, 0, sizeof d);
    d.valid = true;
    neo6m_epoch_close(&d, 5000000, 2030000);  /* nunca llegó un RMC */
    COMPROBAR(!d.valid);
}

/* ================================================================== LiDAR */

static void prueba_mediana(void)   /* L7-04 */
{
    tfminiplus_mediana_t m;
    tfminiplus_mediana_reiniciar(&m);
    COMPROBAR(tfminiplus_mediana_valor(&m) == 0);
    for (int i = 0; i < 3; i++) tfminiplus_mediana_agregar(&m, 500);
    tfminiplus_mediana_reiniciar(&m);         /* > 300 ms sin medidas válidas */
    tfminiplus_mediana_agregar(&m, 120);
    COMPROBAR(tfminiplus_mediana_valor(&m) == 120);   /* antes: 500 (medida vieja) */
    tfminiplus_mediana_agregar(&m, 130);
    tfminiplus_mediana_agregar(&m, 900);      /* un reflejo: la mediana lo ignora */
    COMPROBAR(tfminiplus_mediana_valor(&m) == 130);
    for (int i = 0; i < 7; i++) tfminiplus_mediana_agregar(&m, (uint16_t)(200 + i));
    COMPROBAR(tfminiplus_mediana_valor(&m) == 204);   /* solo las 5 últimas: 202..206 */
}

/* ================================================================== MS5611 */

static const uint16_t PROM07[8] = {0, 46372, 43981, 29059, 27842, 31553, 28165, 0};

static void prom_valida(uint16_t p[8])
{
    memcpy(p, PROM07, sizeof(PROM07));
    p[7] = (uint16_t)((p[7] & 0xFFF0) | ms5611_crc4(p));
}

static void baro_sano(void)
{
    mock_reiniciar();
    prom_valida(mock_ms.prom);
    mock_ms.d1 = 6465444;
    mock_ms.d2 = 8077636;
}

static ms5611_handle_t iniciar_baro(esp_err_t *err)
{
    i2c_master_bus_handle_t bus;
    i2c_master_bus_config_t bc = {0};
    i2c_new_master_bus(&bc, &bus);
    ms5611_config_t cfg = MS5611_CONFIG_DEFAULT();
    cfg.bus = bus;
    ms5611_handle_t h = NULL;
    *err = ms5611_init(&cfg, &h);
    return h;
}

static void prueba_ms5611(void)   /* L7-03, L7-05 */
{
    ms5611_data_t o;
    ms5611_calc(PROM07, MS5611_VARIANT_MS5607, 6465444, 8077636, &o);
    COMPROBAR(o.temp_c100 == 2000 && o.pressure_pa == 110002);
    ms5611_calc(PROM07, MS5611_VARIANT_MS5607, 6465444, 0, &o);   /* D2 = 0: basura */
    COMPROBAR(!ms5611_pressure_plausible(o.pressure_pa));
    COMPROBAR(ms5611_pressure_plausible(110002) && ms5611_pressure_plausible(78153));

    uint16_t ceros[8] = {0}, unos[8], buena[8];
    for (int i = 0; i < 8; i++) unos[i] = 0xFFFF;
    COMPROBAR(ms5611_crc4(ceros) == 0);                               /* pasa el CRC... */
    COMPROBAR(ms5611_prom_check(ceros) == ESP_ERR_INVALID_RESPONSE);  /* ...pero se rechaza */
    COMPROBAR(ms5611_prom_check(unos) != ESP_OK);
    prom_valida(buena);
    COMPROBAR(ms5611_prom_check(buena) == ESP_OK);

    esp_err_t err;
    mock_reiniciar();   /* PROM toda en 0: antes init daba ESP_OK y altura NaN */
    ms5611_handle_t h = iniciar_baro(&err);
    COMPROBAR(err != ESP_OK && h == NULL);

    baro_sano();
    h = iniciar_baro(&err);
    COMPROBAR(err == ESP_OK && h);
    if (h) {
        uint32_t adc = 12345;   /* fetch con ADC = 0: error y *adc NO cambia (antes, 0) */
        mock_ms.adc_cero = 1;
        ms5611_start(h, MS5611_D2_TEMPERATURE);
        COMPROBAR(ms5611_fetch(h, &adc) == ESP_ERR_INVALID_RESPONSE && adc == 12345);
        ms5611_deinit(h);
    }
    baro_sano();   /* AUTO con presión absurda para las dos fórmulas: falla */
    mock_ms.d1 = 100;
    h = iniciar_baro(&err);
    COMPROBAR(err != ESP_OK && h == NULL);
    COMPROBAR(ms5611_backoff_ms(0) == 0 && ms5611_backoff_ms(1) == 10 && ms5611_backoff_ms(2) == 20);
    COMPROBAR(ms5611_backoff_ms(10) == 500 && ms5611_backoff_ms(1000) == 500);
}

/* ---- tarea_barometro REAL sobre el MS5607 simulado ---- */
static estado_barometro_t baro_pub;
static uint32_t baro_publicaciones;
static int64_t cero_en_us;      /* > 0: el panel pide cero_altura desde ese instante (una vez) */
static bool dron_armado;
static bool armar_al_tomar_cero, vio_tomando_cero, baro_listo_visto;
void sensores_escribir_baro(const estado_barometro_t *b)
{
    baro_pub = *b;
    baro_publicaciones++;
    if (b->listo) baro_listo_visto = true;
    if (b->tomando_cero) {
        vio_tomando_cero = true;
        if (armar_al_tomar_cero) dron_armado = true;   /* el panel arma justo en ese segundo */
    }
}
bool sensores_tomar_cero_altura(void)
{
    if (cero_en_us > 0 && mock_t_us >= cero_en_us) {
        cero_en_us = 0;
        return true;
    }
    return false;
}
bool vuelo_esta_armado(void) { return dron_armado; }

static void correr_tarea_baro(ms5611_handle_t h, int64_t hasta_us)
{
    mock_t_limite_us = hasta_us;
    if (setjmp(mock_salida) == 0) tarea_barometro(h);
}

static void prueba_tarea_barometro(void)   /* L7-02 */
{
    for (int armado = 0; armado <= 1; armado++) {
        baro_sano();
        esp_err_t err;
        ms5611_handle_t h = iniciar_baro(&err);
        if (!h) { COMPROBAR(0); return; }
        dron_armado = armado;
        cero_en_us = 0;
        baro_publicaciones = 0;
        int64_t t0 = mock_t_us;
        /* Arranca (5 s de calentamiento + referencia) y a los 8 s se suelta el SDA. */
        mock_ms.falla_desde_us = t0 + 8000000;
        correr_tarea_baro(h, t0 + 7900000);
        COMPROBAR(baro_publicaciones > 0 && baro_pub.listo);
        correr_tarea_baro(h, 0);   /* (sin efecto: el límite ya pasó) */
        ms5611_deinit(h);

        baro_sano();
        h = iniciar_baro(&err);
        if (!h) { COMPROBAR(0); return; }
        t0 = mock_t_us;
        mock_ms.falla_desde_us = t0 + 8000000;
        correr_tarea_baro(h, t0 + 12000000);   /* 4 s con el sensor muerto */
        uint32_t tx = mock_ms.transacciones - mock_ms.tx_al_fallar;
        printf("    barometro (%s): %u transacciones I2C en 4 s con el sensor muerto, %u resets de bus\n",
               armado ? "armado" : "desarmado", (unsigned)tx, (unsigned)mock_bus_resets);
        COMPROBAR(tx <= 200);          /* antes: ~20000 por segundo (giraba sin dormir a prioridad 19) */
        COMPROBAR(!baro_pub.listo);    /* la altura vieja ya no se publica como válida */
        COMPROBAR(baro_pub.errores_i2c > 0);
        if (armado) COMPROBAR(mock_bus_resets == 0);   /* bus del IMU intacto en vuelo */
        else COMPROBAR(mock_bus_resets > 0);
        ms5611_deinit(h);
    }
}

static void prueba_cero_altura_armado(void)   /* L7-13 */
{
    for (int armado = 1; armado >= 0; armado--) {
        baro_sano();
        esp_err_t err;
        ms5611_handle_t h = iniciar_baro(&err);
        if (!h) { COMPROBAR(0); return; }
        dron_armado = armado;
        int64_t t0 = mock_t_us;
        mock_ms.d1_cambio = 6460000;            /* sube unos metros */
        mock_ms.cambio_desde_us = t0 + 7000000;
        cero_en_us = t0 + 7500000;              /* y el panel pide cero_altura */
        correr_tarea_baro(h, t0 + 10000000);
        printf("    cero_altura con el dron %s: altura publicada %.2f m\n", armado ? "ARMADO" : "desarmado",
               (double)baro_pub.altura_m);
        if (armado) COMPROBAR(baro_pub.altura_m > 5.0f);          /* ignorado: el cero no cambió */
        else COMPROBAR(fabsf(baro_pub.altura_m) < 1.0f);         /* aplicado */
        ms5611_deinit(h);
    }
}

/* R3F-03: D1 trabado (el chip/bus devuelve siempre lo mismo, sin NACK): antes la altura quedaba
 * congelada con listo = true; ahora se cuenta como error y se publica "no listo". */
static void prueba_baro_trabado(void)
{
    baro_sano();
    esp_err_t err;
    ms5611_handle_t h = iniciar_baro(&err);
    if (!h) { COMPROBAR(0); return; }
    dron_armado = true;
    cero_en_us = 0;
    int64_t t0 = mock_t_us;
    mock_ms.trabado_desde_us = t0 + 8000000;
    baro_listo_visto = false;
    correr_tarea_baro(h, t0 + 10000000);
    COMPROBAR(baro_listo_visto);   /* antes de trabarse publicaba bien */
    printf("    barometro trabado: listo=%d errores=%u\n", baro_pub.listo, (unsigned)baro_pub.errores_i2c);
    COMPROBAR(!baro_pub.listo && baro_pub.errores_i2c > 0);
    ms5611_deinit(h);
}

/* R3F-12: armar DURANTE la toma del cero: publica tomando_cero y el cero nuevo se descarta. */
static void prueba_cero_y_armar(void)
{
    baro_sano();
    esp_err_t err;
    ms5611_handle_t h = iniciar_baro(&err);
    if (!h) { COMPROBAR(0); return; }
    dron_armado = false;
    int64_t t0 = mock_t_us;
    mock_ms.d1_cambio = 6460000;            /* sube unos metros */
    mock_ms.cambio_desde_us = t0 + 7000000;
    cero_en_us = t0 + 7500000;
    armar_al_tomar_cero = true;             /* sensores_escribir_baro arma al ver tomando_cero */
    vio_tomando_cero = false;
    correr_tarea_baro(h, t0 + 10000000);
    armar_al_tomar_cero = false;
    printf("    cero_altura y se arma a la vez: altura publicada %.2f m\n", (double)baro_pub.altura_m);
    COMPROBAR(vio_tomando_cero);
    COMPROBAR(baro_pub.altura_m > 5.0f && !baro_pub.tomando_cero);   /* descartado: el cero no cambió */
    ms5611_deinit(h);
}

/* ================================================================== MPU */

static mpu_handle_t iniciar_mpu(esp_err_t *err, mpu_accel_fs_t afs, mpu_gyro_fs_t gfs)
{
    mpu_config_t cfg = MPU_CONFIG_DEFAULT();
    cfg.int_gpio = -1;
    cfg.accel_fs = afs;
    cfg.gyro_fs = gfs;
    mpu_handle_t h = NULL;
    *err = mpu_init(&cfg, &h);
    return h;
}

static void prueba_mpu_init(void)   /* L7-01, L7-11 */
{
    esp_err_t err;
    mock_reiniciar();
    mpu_handle_t h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    COMPROBAR(err == ESP_OK && h);
    COMPROBAR((mock_mpu.regs[0x1B] & 0x18) == (MPU_GYRO_2000 << 3) && (mock_mpu.regs[0x6B] & 0x40) == 0);

    /* Una escritura perdida (candado del bus ocupado) se reintenta y queda bien. */
    mock_reiniciar();
    mock_mpu.falla_reg = 0x1B;
    mock_mpu.falla_val = -1;
    mock_mpu.falla_veces = 1;
    h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    COMPROBAR(err == ESP_OK && (mock_mpu.regs[0x1B] & 0x18) == (MPU_GYRO_2000 << 3));

    /* GYRO_CONFIG que nunca se escribe: antes ESP_OK con ±250 °/s leído como ±2000 (giro 8x menor). */
    mock_reiniciar();
    mock_mpu.falla_reg = 0x1B;
    mock_mpu.falla_val = -1;
    mock_mpu.falla_veces = -1;
    h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    COMPROBAR(err != ESP_OK && h == NULL);
    /* ACK pero el registro no cambia (clon raro): también falla. */
    mock_reiniciar();
    mock_mpu.pegado_reg = 0x1C;
    h = iniciar_mpu(&err, MPU_ACCEL_8G, MPU_GYRO_2000);
    COMPROBAR(err != ESP_OK && h == NULL);
    /* PWR_MGMT_1 sin despertar (SLEEP sigue en 1). */
    mock_reiniciar();
    mock_mpu.falla_reg = 0x6B;
    mock_mpu.falla_val = 0x01;
    mock_mpu.falla_veces = -1;
    h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    COMPROBAR(err != ESP_OK);

    /* WHO_AM_I: 0x00 / 0xFF no son una IMU; uno desconocido con buena relectura se acepta. */
    mock_reiniciar();
    mock_mpu.who = 0x00;
    h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    COMPROBAR(err == ESP_ERR_NOT_FOUND);
    mock_reiniciar();
    mock_mpu.who = 0xFF;
    h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    COMPROBAR(err == ESP_ERR_NOT_FOUND);
    mock_reiniciar();
    mock_mpu.who = 0x70;   /* el clon de la placa del usuario */
    h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    COMPROBAR(err == ESP_OK);
    mock_reiniciar();
    mock_mpu.who = 0x12;
    h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    COMPROBAR(err == ESP_OK);
    /* Escalas fuera de rango indexaban fuera de las tablas. */
    mock_reiniciar();
    h = iniciar_mpu(&err, (mpu_accel_fs_t)7, MPU_GYRO_2000);
    COMPROBAR(err == ESP_ERR_INVALID_ARG);
}

static void prueba_mpu_fifo(void)   /* L7-06 */
{
    esp_err_t err;
    mock_reiniciar();
    mpu_handle_t h = iniciar_mpu(&err, MPU_ACCEL_4G, MPU_GYRO_2000);
    if (!h) { COMPROBAR(0); return; }
    COMPROBAR(mpu_fifo_start(h) == ESP_OK && (mock_mpu.regs[0x6A] & 0x40));
    mock_mpu.fifo_bytes = 28;
    mpu_raw_t m[8];
    COMPROBAR(mpu_fifo_read(h, m, 8) == 2);

    /* Reinicio a medias: FIFO_RESET bien y FIFO_EN perdido (una vez) -> se reintenta. */
    mock_mpu.falla_reg = 0x6A;
    mock_mpu.falla_val = 0x40;
    mock_mpu.falla_veces = 1;
    COMPROBAR(mpu_fifo_reset(h) == ESP_OK && (mock_mpu.regs[0x6A] & 0x40));
    /* FIFO_EN perdido siempre: error (antes ESP_OK no; el lazo seguía con count = 0). */
    mock_mpu.falla_veces = -1;
    COMPROBAR(mpu_fifo_reset(h) != ESP_OK);
    COMPROBAR((mock_mpu.regs[0x6A] & 0x40) == 0);   /* FIFO apagado */
    /* El bus vuelve: mpu_fifo_read detecta el FIFO apagado tras unas lecturas vacías y lo
     * rehabilita (antes devolvía 0 para siempre). */
    mock_mpu.falla_veces = 0;
    int r = 0, lecturas = 0;
    while (r == 0 && lecturas < 20) {
        r = mpu_fifo_read(h, m, 8);
        lecturas++;
    }
    COMPROBAR(r == -1 && lecturas <= 6 && (mock_mpu.regs[0x6A] & 0x40) && mock_mpu.regs[0x23] == 0xF8);
    COMPROBAR(mpu_fifo_read(h, m, 8) == 2);
}

int main(void)
{
    struct { const char *nombre; void (*fn)(void); } pruebas[] = {
        {"NMEA: checksum estricto (L7-08)", prueba_checksum},
        {"NMEA: coordenadas validadas (L7-07)", prueba_coordenadas},
        {"NMEA: hora y fecha validadas (L7-09)", prueba_hora_fecha},
        {"UBX: copia acotada al bufer (L7-10)", prueba_ubx_copia},
        {"GPS: epoca sin RMC no es valida (L7-12)", prueba_epoca_sin_rmc},
        {"LiDAR: mediana se reinicia entera (L7-04)", prueba_mediana},
        {"MS5611: PROM, ADC y presion creible (L7-03/05)", prueba_ms5611},
        {"tarea_barometro: espera creciente y dato viejo (L7-02)", prueba_tarea_barometro},
        {"tarea_barometro: cero_altura ignorado armado (L7-13)", prueba_cero_altura_armado},
        {"tarea_barometro: D1 trabado -> no listo (R3F-03)", prueba_baro_trabado},
        {"tarea_barometro: armar durante cero_altura (R3F-12)", prueba_cero_y_armar},
        {"MPU: init verificado y WHO_AM_I (L7-01/11)", prueba_mpu_init},
        {"MPU: FIFO_EN perdido se recupera (L7-06)", prueba_mpu_fifo},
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
