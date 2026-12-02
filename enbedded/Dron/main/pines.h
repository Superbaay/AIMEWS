/*
 * pines.h — ÚNICO lugar con números de GPIO del dron v1 mejorado (ESP32-S3 N16R8).
 * DUEÑO: coordinador (Fase 0). ESC cambiados el 28-nov a pedido de Baay (sin conflicto con el LiDAR).
 *
 * Reglas (verificadas en la guía de hardware de Espressif, "ESP32-S3 Schematic
 * Checklist", y en la hoja de datos del ESP32-S3):
 *   - Pines de arranque (strapping): GPIO0, GPIO3, GPIO45, GPIO46  -> NO se usan.
 *   - USB nativo D-/D+: GPIO19 / GPIO20                              -> NO.
 *   - Flash SPI del módulo: GPIO26..32                               -> NO.
 *   - PSRAM octal (la "R8" de N16R8): GPIO33..37                     -> NO.
 *   - UART0 (consola por el CH343, flasheo y logs): GPIO43 TX / GPIO44 RX -> NO.
 *   - ADC2 (GPIO11..20) comparte hardware con el WiFi: la batería va en ADC1 (GPIO1..10).
 *   - El LEDC (PWM por hardware) sale por CUALQUIER GPIO a través de la matriz de GPIO.
 *
 * TODO(Baay): confirmar con la serigrafía de TU placa que estos números existen en
 * sus pines (las placas "S3 N16R8" genéricas copian el DevKitC-1, pero hay variantes).
 */
#pragma once

/* ---- IMU (cableado PROBADO en Dron_telemetria_ws: 999 Hz, 0 pérdidas) ---- */
#define PIN_IMU_SDA     12
#define PIN_IMU_SCL     15
#define PIN_IMU_INT     16      /* opcional: sin él se lee el FIFO cada 2 ms */
#define IMU_DIRECCION   0x68    /* AD0 a GND */

/* ---- Barómetro HW-291 (MS5607): MISMO bus I2C que el IMU, dirección 0x77 ---- */

/* ---- GPS NEO-6M en UART1 (cableado de Dron_telemetria_ws, verificado a 5 Hz) ----
 * TX del GPS -> GPIO18, RX del GPS <- GPIO17. Si van cruzados, tarea_gps.c lo
 * detecta escuchando pasivamente qué pin tiene actividad. VCC 3V3. */
#define PIN_GPS_A       18
#define PIN_GPS_B       17

/* ---- LiDAR TF Mini Plus en UART2 (cableado de Dron_telemetria_ws) ----
 * Verde (TX del sensor) -> GPIO6, blanco (RX del sensor) <- GPIO7. Rojo a 5 V (¡no 3V3!).
 * Cruzados se detecta solo (auto_swap del driver). */
#define PIN_LIDAR_RX    6
#define PIN_LIDAR_TX    7

/* ---- Señal de los ESC (LEDC, 4 canales, mismo temporizador) ----
 * GPIO10, 11, 13 y 14: GPIO generales, sin función de arranque, ni USB, ni
 * flash/PSRAM, ni JTAG, ni consola. Están en el mismo lado del conector (en el
 * DevKitC-1: J1, junto a GPIO12 del IMU).
 * Por qué NO otros: la placa de Dron_telemetria_ws ya usa GPIO6/7 (LiDAR, UART2),
 * 4/5 (pines por defecto de la librería del LiDAR), 17/18 (GPS) y 12/15/16 (IMU +
 * barómetro). Con estos, el mismo cableado sirve para el dron y para esa placa.
 * (11..14 son del ADC2, pero aquí solo se usan como salida PWM: no importa.)
 * Durante el reset y el arranque estos pines son ENTRADAS (alta impedancia):
 * el ESC no ve pulsos y no arma. Recomendado: resistencia de 10 kΩ de cada
 * señal a GND para que el cable no "flote" y capte ruido mientras arranca. */
#define PIN_ESC_M1      10      /* atrás-derecha,  CW  */
#define PIN_ESC_M2      11      /* frente-derecha, CCW */
#define PIN_ESC_M3      13      /* atrás-izquierda, CCW */
#define PIN_ESC_M4      14      /* frente-izquierda, CW */
#define PINES_ESC       { PIN_ESC_M1, PIN_ESC_M2, PIN_ESC_M3, PIN_ESC_M4 }

/* ---- Voltaje de batería: divisor a ADC1 ----
 * GPIO1 = ADC1_CH0. Divisor R_ARRIBA (a +BAT) / R_ABAJO (a GND) + 100 nF del pin a GND.
 * 3S llena = 12.6 V -> 12.6 * 22 / 122 = 2.27 V en el pin, dentro del rango con
 * atenuación de 12 dB (hasta ~3.1 V) y con margen. Consumo: 12.6 V / 122 kΩ ≈ 0.1 mA. */
#define PIN_BATERIA_ADC         1
#define BATERIA_R_ARRIBA_OHM    100000.0f
#define BATERIA_R_ABAJO_OHM     22000.0f
/* TODO(Baay): factor de corrección medido con multímetro (V_multímetro / V_firmware). */
#define BATERIA_FACTOR_CAL      1.0f

/* ---- LED de estado (externo, con 330 Ω a GND) ----
 * GPIO21: libre, sin arranque ni ADC. Apagado = desarmado, fijo = armado,
 * parpadeo rápido = failsafe/error.
 * TODO(Baay): si tu placa trae LED RGB integrado (WS2812, suele ser GPIO48 o GPIO38),
 * se puede usar ese en su lugar. */
#define PIN_LED_ESTADO  21
