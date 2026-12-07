/*
 * contratos.h — CONTRATO del firmware del dron v1 mejorado (SAMATI).
 *
 * DUEÑO: el coordinador (Fase 0 del plan Documents/SAMATI/planes/Plan_dron_v1_mejorado.md).
 * Los subagentes lo LEEN y no lo cambian; si hace falta un cambio, se pide.
 *
 * C puro (C11, sin ESP-IDF): lo incluyen el componente control (que se prueba
 * en la PC con gcc) y el firmware (main/).
 *
 * ---------------------------------------------------------------------------
 *  1. MARCO DE REFERENCIA DEL CUERPO: FRD (Frente, Derecha, Abajo)
 * ---------------------------------------------------------------------------
 *    X = hacia el FRENTE del dron (flecha "FRENTE" grabada en la placa)
 *    Y = hacia la DERECHA
 *    Z = hacia ABAJO
 *  Es el estándar aeronáutico (el de PX4/Betaflight). Con él, la regla de la
 *  mano derecha da directamente los signos que pide el plan (sección 5.6):
 *    alabeo  (roll,  phi)   + = ala DERECHA ABAJO     (gira sobre +X)
 *    cabeceo (pitch, theta) + = NARIZ ARRIBA          (gira sobre +Y)
 *    guiñada (yaw,   psi)   + = girar a la DERECHA visto desde arriba (sobre +Z)
 *  Velocidades angulares p, q, r (°/s) con los mismos signos.
 *
 *  Ángulos desde el acelerómetro (f = fuerza específica medida, en g, marco FRD;
 *  quieto y nivelado f = (0, 0, -1)):
 *    alabeo_acel  = atan2(-f_y, -f_z)
 *    cabeceo_acel = atan2( f_x, sqrt(f_y^2 + f_z^2))
 *  Comprobación: ala derecha abajo un ángulo a  ->  f_y = -sin a, f_z = -cos a  ->  alabeo = +a.
 *               nariz arriba un ángulo b         ->  f_x = +sin b                ->  cabeceo = +b.
 *
 *  OJO: el ejemplo Dron_telemetria_ws usa los ejes del SENSOR sin rotar
 *  (atan2(ay, az), cabeceo = atan2(-ax, ...)), que dan cabeceo + = nariz ABAJO y
 *  guiñada + = antihorario. Este firmware NO copia esas fórmulas: primero rota
 *  al marco FRD con orientacion_imu_t y luego aplica las de arriba.
 *
 * ---------------------------------------------------------------------------
 *  2. MONTAJE DEL IMU (sensor -> cuerpo)
 * ---------------------------------------------------------------------------
 *  GY-521 plano, componentes hacia ARRIBA, flecha X del módulo hacia el FRENTE:
 *  el sensor tiene Z arriba y Y a la izquierda, o sea, está girado 180° sobre X
 *  respecto a FRD:  cuerpo = (x_s, -y_s, -z_s)  (ORIENTACION_IMU_GY521_ARRIBA).
 *  Se aplica IGUAL al acelerómetro y al giroscopio. Se verifica en la prueba
 *  7.1-b (inclina a la derecha -> alabeo positivo; nariz arriba -> cabeceo positivo).
 *
 * ---------------------------------------------------------------------------
 *  3. MOTORES (cuadricóptero en X, numeración y giro de Betaflight "Quad X")
 * ---------------------------------------------------------------------------
 *            FRENTE
 *      M4 (CW)    M2 (CCW)
 *            \  /
 *            /  \
 *      M3 (CCW)   M1 (CW)
 *    índice C:  M1 = 0 (atrás-der), M2 = 1 (frente-der), M3 = 2 (atrás-izq), M4 = 3 (frente-izq)
 *    CW/CCW visto desde ARRIBA.
 *
 *  Mezcla (u = correcciones normalizadas, ver 4):
 *    M1 = potencia - u_alabeo - u_cabeceo - u_guinada
 *    M2 = potencia - u_alabeo + u_cabeceo + u_guinada
 *    M3 = potencia + u_alabeo - u_cabeceo + u_guinada
 *    M4 = potencia + u_alabeo + u_cabeceo - u_guinada
 *  Por qué: u_alabeo > 0 pide girar a la derecha -> suben los de la IZQUIERDA (M3, M4).
 *  u_cabeceo > 0 pide nariz arriba -> suben los del FRENTE (M2, M4).
 *  u_guinada > 0 pide girar a la derecha (horario visto desde arriba) -> suben los
 *  CCW (M2, M3): su par de reacción empuja el cuerpo en sentido horario.
 *  Los signos REALES se confirman en la prueba 7.1-c (inclina a la derecha a mano
 *  -> en modo banco deben subir M1 y M2, los del lado derecho, que corrigen).
 *
 * ---------------------------------------------------------------------------
 *  4. UNIDADES
 * ---------------------------------------------------------------------------
 *    ángulos: grados · velocidades angulares: °/s · aceleración: g · tiempo: s (dt)
 *    pulsos a los ESC: microsegundos (uint16_t, 1000 = parado, 2000 = máximo)
 *    empuje: gramos-fuerza (g) · voltaje: V
 *    potencia (acelerador) y empuje pedido por motor: fracción 0..1
 *    correcciones del PID de velocidad (u_*): fracción -1..1 de "empuje común"
 * ---------------------------------------------------------------------------
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- general */
#define CONTRATO_VERSION        1
#define NUM_MOTORES             4
#define MOTOR_M1                0   /* atrás-derecha,  CW  */
#define MOTOR_M2                1   /* frente-derecha, CCW */
#define MOTOR_M3                2   /* atrás-izquierda, CCW */
#define MOTOR_M4                3   /* frente-izquierda, CW */

#define LAZO_HZ                 1000            /* lazo interno (velocidad) */
#define LAZO_DT_S               (1.0f / LAZO_HZ)
#define LAZO_EXTERNO_DIVISOR    2               /* lazo de ángulo a 500 Hz (plan 5.5: 250-500 Hz) */

/* --------------------------------------------------------- pulsos de ESC */
#define ESC_US_PARADO           1000u
#define ESC_US_MAXIMO           2000u
#define ESC_US_MIN_VALIDO       900u    /* nada fuera de [900, 2100] sale por un pin de ESC */
#define ESC_US_MAX_VALIDO       2100u
#define RALENTI_ARMADO          0.05f   /* fracción de empuje con el dron armado (plan 5.6) */

/* ------------------------------------------------- vectores y orientación */
typedef struct { float x, y, z; } vec3_t;

/* Montaje del IMU: cuerpo[i] = signo[i] * sensor[eje[i]]  (eje: 0=x, 1=y, 2=z). */
typedef struct {
    uint8_t eje[3];
    int8_t  signo[3];
} orientacion_imu_t;

#define ORIENTACION_IMU_GY521_ARRIBA  { .eje = {0, 1, 2}, .signo = {1, -1, -1} }
/* Montaje REAL del dron v1m (calibrado el 3-dic-2026 con la página samati-motores-web, pestaña
 * «Orientación»): la IMU está girada 90° sobre Z respecto a GY521_ARRIBA. Con GY521_ARRIBA, bajar el
 * lado derecho movía el cabeceo y levantar la nariz movía el alabeo (–): el control corregía en el eje
 * equivocado. cuerpo = (−y_s, −x_s, −z_s); determinante +1 (rotación, no espejo). */
#define ORIENTACION_IMU_SAMATI_V1M    { .eje = {1, 0, 2}, .signo = {-1, -1, -1} }

/* Muestra del IMU YA en el marco FRD. */
typedef struct {
    vec3_t acel_g;      /* fuerza específica, g (quieto y nivelado: z = -1) */
    vec3_t giro_dps;    /* p, q, r en °/s, bias del arranque ya restado */
} muestra_imu_t;

/* ------------------------------------------------------- estimación (5.4) */
typedef struct {
    float alabeo, cabeceo, guinada;           /* grados; guiñada solo integrada (deriva) */
    float vel_alabeo, vel_cabeceo, vel_guinada; /* °/s (giroscopio filtrado, lo que usa el PID) */
} actitud_t;

/* Kalman de 2 estados (ángulo, sesgo) por eje. Las "perillas" Q y R. */
typedef struct {
    float q_angulo;     /* varianza del proceso del ángulo   (°^2 por paso) */
    float q_sesgo;      /* varianza del proceso del sesgo    ((°/s)^2 por paso) */
    float r_medida;     /* varianza de la medida del acelerómetro (°^2) */
    /* R6F-05/R7F-06/07: confianza adaptativa en el acelerómetro. R efectiva = r_medida ·
     * (1 + (desvío/acel_tol_g)² + g²), g = giro/giro_ref_dps, con desvío = |f| − |f| quieto (f filtrada) y
     * giro = módulo del giro filtrado (≈ 1 s). En vuelo sostenido (crucero, círculo) el acelerómetro
     * mide casi solo el empuje y no la gravedad: así no arrastra la actitud. 0 = sin adaptación. */
    float acel_tol_g;
    float giro_ref_dps;
} kalman_ajuste_t;

/* Valores de PARTIDA (Fase 2 los ajusta con datos reales grabados en el banco).
 * Q se suma en CADA paso de 1 ms (no se multiplica por dt). R = varianza del ángulo del
 * acelerómetro: ±3° de ruido por vibración -> ~3 °^2. Con estos valores la prueba
 * sintética (sesgo 0.5 °/s, ruido ±3°) da ~0.04° RMS, contra ~0.25° del complementario.
 * q_sesgo un poco mayor que el óptimo sintético (1e-9) para seguir la deriva térmica real. */
#define KALMAN_ACEL_TOL_G_DEFECTO   0.01f
#define KALMAN_GIRO_REF_DPS_DEFECTO 2.0f
#define KALMAN_AJUSTE_DEFECTO   { .q_angulo = 1e-5f, .q_sesgo = 1e-8f, .r_medida = 3.0f, \
                                  .acel_tol_g = KALMAN_ACEL_TOL_G_DEFECTO, .giro_ref_dps = KALMAN_GIRO_REF_DPS_DEFECTO }
#define KALMAN_FACTOR_R_MAX     1.0e4f  /* tope de la R adaptativa (x r_medida) */
#define KALMAN_TAU_F_S          0.05f   /* paso bajo del vector f para su módulo (quita la vibración) */
#define KALMAN_TAU_GIRO_S       1.0f    /* paso bajo del módulo del giro ("giro sostenido") */
#define KALMAN_TAN_MAX          5.7f    /* tan(80°): tope del acoplamiento de Euler cerca de ±90° */
/* R7F-06: giro coordinado sostenido (órbita): |r| filtrado sobre KALMAN_ORBITA_R_DPS con más de
 * KALMAN_ORBITA_INCL de inclinación -> el acelerómetro no corrige (ni ángulo ni sesgo): manda el
 * giro con la cinemática de Euler. (Congelar el sesgo con giro alto en general hacía perder el control
 * con ráfagas: no se hace.) */
#define KALMAN_ORBITA_R_DPS     5.0f
#define KALMAN_ORBITA_INCL      5.0f
#define KALMAN_ORBITA_FIRMA     0.50f    /* R8F-01: |f|/|f quieto| >= 1 + esto x (1/(cos φ cos θ) - 1) */
#define KALMAN_ORBITA_R_X       1000.0f  /* R8F-01: R x esto en órbita (no se apaga la corrección) */
#define KALMAN_SESGO_LISTO_S    3.0f    /* quieto este tiempo (al armar) antes de que valga lo anterior */
/* R7F-07: |f| de referencia (escala real del chip) = media lenta de |f| quieto (giro filtrado bajo y
 * |f| cerca de la referencia): un error de escala de ±4 % no deja la R adaptativa alta en reposo. */
#define KALMAN_TAU_GREF_S 30.0f
#define KALMAN_GREF_GIRO_DPS    1.0f
#define KALMAN_GREF_VENTANA_G 0.015f
#define KALMAN_TAU_GREF_INI_S   0.5f    /* (antes de KALMAN_SESGO_LISTO_S quieto) */
#define KALMAN_GREF_VENTANA_INI_G 0.1f
#define KALMAN_GREF_MIN         0.9f
#define KALMAN_GREF_MAX         1.1f

/* Constantes internas del estimador (antes solo en actitud.c). */
#define GIRO_CORTE_HZ           100.0f  /* paso bajo del giroscopio que usa el PID */
#define KALMAN_P0_ANGULO        10.0f   /* incertidumbre inicial del ángulo, °^2 */
#define KALMAN_P0_SESGO         1.0f    /* incertidumbre inicial del sesgo, (°/s)^2 */

/* Rechazo de aceleraciones (plan 5.4): solo se corrige con el acelerómetro si |f| está en [G_MIN, G_MAX]. */
#define ACEL_G_MIN              0.85f
#define ACEL_G_MAX              1.15f

/* -------------------------------------------------------------- PID (5.5) */
typedef struct { float kp, ki, kd; } ganancias_pid_t;

/* Ejes de PID que entiende el firmware (nombres EXACTOS del JSON "pid"):
 *   "alabeo", "cabeceo", "guinada"  -> lazo INTERNO de velocidad (°/s -> u, PID completo)
 *   "nivel_alabeo", "nivel_cabeceo" -> lazo EXTERNO de ángulo   (° -> °/s, solo kp; ki y kd deben ser 0)
 * Un eje que no está en esta lista (p. ej. "altitud" del panel) se IGNORA y no se
 * devuelve en la respuesta {"tipo":"pid"}. */
typedef enum {
    PID_VEL_ALABEO = 0,
    PID_VEL_CABECEO,
    PID_VEL_GUINADA,
    PID_NIVEL_ALABEO,
    PID_NIVEL_CABECEO,
    NUM_EJES_PID
} eje_pid_t;

#define NOMBRES_EJES_PID  { "alabeo", "cabeceo", "guinada", "nivel_alabeo", "nivel_cabeceo" }

/* Rangos válidos: el firmware RECHAZA el comando "pid" completo si una ganancia sale de aquí. */
#define PID_KP_MAX              5.0f
#define PID_KI_MAX              5.0f
#define PID_KD_MAX              0.5f
#define PID_NIVEL_KP_MAX        15.0f

/* Ganancias iniciales BAJAS (plan 5.5: D = 0, I = 0; se suben en el banco).
 * Interno: u = kp * error(°/s). Con kp 0.002, un error de 100 °/s pide 0.2 de corrección. */
#define PID_DEFECTO {                                   \
    [PID_VEL_ALABEO]    = { 0.002f, 0.0f, 0.0f },       \
    [PID_VEL_CABECEO]   = { 0.002f, 0.0f, 0.0f },       \
    [PID_VEL_GUINADA]   = { 0.003f, 0.0f, 0.0f },       \
    [PID_NIVEL_ALABEO]  = { 3.0f,   0.0f, 0.0f },       \
    [PID_NIVEL_CABECEO] = { 3.0f,   0.0f, 0.0f },       \
}

#define PID_LIMITE_INTEGRAL     0.15f   /* |término I| máximo (fracción de u) */
#define PID_LIMITE_SALIDA       0.5f    /* |u| máximo por eje */
#define PID_DERIVADA_CORTE_HZ   40.0f   /* filtro paso bajo de 1er orden de la derivada */

/* Palancas -> consignas (modo "vuelo", estabilizado): */
#define CONSIGNA_ANGULO_MAX     30.0f   /* palanca alabeo/cabeceo = ±1  ->  ±30° */
#define CONSIGNA_GUINADA_MAX    120.0f  /* palanca guiñada = ±1 -> ±120 °/s (modo velocidad, plan 5.4) */
#define CONSIGNA_VEL_MAX        250.0f  /* límite de la salida del lazo de ángulo, °/s */

/* ------------------------------------------------- mezcla y empuje (5.6b) */
/* Tabla de empuje por pareja motor+ESC (prueba 7.3-a), en los mismos puntos para los 4. */
#define EMPUJE_PUNTOS           8
#define EMPUJE_US_TABLA         { 1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800 }

typedef struct {
    bool  valida;                               /* false = aún no medida: mapeo lineal */
    float gramos[NUM_MOTORES][EMPUJE_PUNTOS];   /* empuje medido en cada punto de EMPUJE_US_TABLA */
} tabla_empuje_t;

/* Curvas de empuje por motor (0.1.6): ecuación ajustada a lo medido con báscula. Si están
 * fijadas (mezclador_fijar_curvas) tienen PRIORIDAD sobre la tabla y sobre el mapeo lineal.
 *   LINEAL:      g = a·(us − u0)
 *   EXPONENCIAL: g = a·(e^(b·(us − u0)) − 1)
 * Debajo de u0 el empuje es 0; encima de us_max (último pulso MEDIDO) no se supone más empuje:
 * nunca se extrapola, y el pulso que se manda nunca pasa de us_max. */
typedef enum { CURVA_NINGUNA = 0, CURVA_LINEAL = 1, CURVA_EXPONENCIAL = 2 } tipo_curva_t;

typedef struct {
    tipo_curva_t tipo;
    float u0;       /* us con empuje 0 (arranque de la curva) */
    float a;        /* LINEAL: g/us · EXPONENCIAL: g */
    float b;        /* EXPONENCIAL: 1/us (LINEAL: sin uso) */
    float us_max;   /* último pulso medido */
} curva_empuje_t;

#define CURVA_GRAMOS_MIN        20.0f   /* una curva que a us_max da menos de esto no sirve */
#define CURVA_GRAMOS_MAX        5000.0f

/* Linealización (plan 5.6b):
 *  - Con tabla válida: "empuje común máximo" = el MENOR de gramos[i][último] de los 4
 *    motores (todos pueden darlo). Empuje pedido e_i (0..1) -> gramos = e_i * común ->
 *    us = interpolación lineal en la tabla del motor i (1000 us <-> 0 g; por encima del
 *    último punto se extrapola con la última pendiente, limitado a ESC_US_MAXIMO).
 *  - Sin tabla: us = 1000 + e_i * (US_LINEAL_MAX - 1000). */
#define US_LINEAL_MAX           1800u

/* Saturación (plan 5.6): si algún motor pide > 1 se BAJA la potencia de los 4 (se
 * conserva la corrección de actitud); si alguno pide < ralentí, se SUBE. Si la
 * corrección sola no cabe en [ralentí, 1], se escala la corrección. */
typedef struct {
    float potencia;                 /* 0..1 */
    float u_alabeo, u_cabeceo, u_guinada;  /* -1..1 */
} entrada_mezcla_t;

typedef struct {
    float    empuje[NUM_MOTORES];   /* 0..1, ya saturado */
    uint16_t us[NUM_MOTORES];       /* pulso final a cada ESC */
    bool     saturado;              /* hubo que mover la potencia o escalar la corrección */
} salida_mezcla_t;

/* ------------------------------------------------ palancas y acelerador */
/* Palancas del panel ({"tipo":"control","action":"movimiento","ejes":{...}}), todas -1..1.
 * La palanca de POTENCIA del panel vuelve sola a 0 al soltarla, así que NO es el
 * acelerador directo: el firmware la INTEGRA (sube o baja el acelerador mientras
 * se empuja y lo mantiene al soltar). Ver acelerador_actualizar() en control. */
typedef struct {
    float potencia, alabeo, cabeceo, guinada;   /* -1..1 */
    uint32_t t_ms;                              /* cuándo llegó: esp_timer_get_time()/1000 del dron (lo
                                                   pone vuelo_estado.c al recibirlo, no el panel) */
} palancas_t;

#define ACELERADOR_TASA_POR_S   0.35f   /* palanca de potencia a fondo: 0 -> 100 % en ~3 s */
#define ACELERADOR_ZONA_MUERTA  0.05f   /* |palanca| menor que esto no mueve el acelerador */

/* --------------------------------------------------------- armado (5.8) */
typedef enum {
    VUELO_DESARMADO = 0,
    VUELO_ARMADO,
    VUELO_FAILSAFE,
    VUELO_ERROR,
} estado_vuelo_t;

#define NOMBRES_ESTADO_VUELO    { "DESARMADO", "ARMADO", "FAILSAFE", "ERROR" }

typedef enum { MODO_VUELO = 0, MODO_BANCO } modo_t;
#define NOMBRES_MODO            { "vuelo", "banco" }

/* Condiciones para armar (todas): IMU lista y calibrada; |alabeo| y |cabeceo| < ARMAR_INCLINACION_MAX;
 * acelerador == 0 y |palanca potencia| < ACELERADOR_ZONA_MUERTA; enlace autorizado y control < CONTROL_VIGENTE_MS.
 * (En MODO_BANCO no se exige control vigente: se arma desde el panel sin palancas.) */
#define ARMAR_INCLINACION_MAX   10.0f
#define DESARMAR_INCLINACION    60.0f   /* se volteó */
#define DESARMAR_RALENTI_MS     10000u  /* 10 s armado con acelerador en 0 -> desarma */
#define LAZO_ATRASO_MAX_MS      20u     /* perro guardián del lazo de 1 kHz -> ERROR */

/* Failsafe por enlace (tabla 5.8). */
#define CONTROL_VIGENTE_MS      300u    /* > 300 ms sin palancas: alabeo/cabeceo/guiñada a 0, potencia se mantiene */
#define CONTROL_PERDIDO_MS      1000u   /* > 1 s o WS desconectado: FAILSAFE */
#define FAILSAFE_RAMPA_S        2.0f    /* tiempo para llevar el acelerador del valor al entrar al de descenso */
/* El acelerador de DESCENSO y el FIN del failsafe ya no son constantes (auditoría R1, L6-03):
 *  - descenso = factor (Kconfig DRON_FAILSAFE_FACTOR_PCT, 90 %) x acelerador de FLOTAR, que se
 *    calcula de las curvas de empuje medidas y del peso (Kconfig DRON_PESO_G); con barómetro
 *    se cierra el lazo de velocidad vertical (acelerómetro + barómetro; R3: también sin
 *    barómetro) a DRON_FAILSAFE_BAJADA_CM_S cerca del suelo y _BAJADA_ALTA_CM_S en altura;
 *  - solo se DESARMA con evidencia de estar en tierra (LiDAR, o la "sonda de suelo": con el
 *    acelerador a 0.5 x flotar el acelerómetro sigue en 1 g). NUNCA por tiempo (R2F-01, R3F-01).
 *  Ver main/armado.c (ajustes_armado_t) y main/Kconfig.projbuild. */

/* ----------------------------------------------------- batería (5.8) */
#define BATERIA_CELDAS          3
#define BATERIA_V_CELDA_AVISO   3.5f    /* en vuelo: aterrizar */
#define BATERIA_V_CELDA_MIN     3.3f    /* no armar por debajo */

/* ------------------------------------------------- banco (pruebas 7.x) */
#define BANCO_MOTOR_US_MAX      ESC_US_MAXIMO   /* probar_motor: sin tope propio desde 0.1.5 (pedido del usuario para medir la tabla de empuje con hélices hasta 1800+) */
#define BANCO_MOTOR_TIMEOUT_MS  3000u   /* probar_motor se apaga solo si no se repite */

#ifdef __cplusplus
}
#endif
