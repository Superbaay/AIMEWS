/*
 * armado — máquina de estados DESARMADO / ARMADO / FAILSAFE / ERROR (plan 5.8).
 * C PURO (sin ESP-IDF) para probarla en la PC: el tiempo entra como argumento.
 * DUEÑO DE LA INTERFAZ: coordinador. Implementa C-HW en armado.c (+ prueba en la PC).
 * Constantes: contratos.h (ARMAR_*, DESARMAR_*, CONTROL_*, FAILSAFE_*). Lo ajustable
 * (peso, descenso, topes) va en ajustes_armado_t: tarea_vuelo lo llena desde Kconfig.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "contratos.h"

/* R7F-01: vigía del barómetro "congelado con ruido" (lo usan armado.c en vuelo y tarea_vuelo.c al
 * armar y en tierra). */
typedef struct {
    float t_s, vmin, vmax;      /* ventana en curso */
    bool quieto;                /* la última ventana completa se movió menos de BARO_RANGO_MIN_M */
} baro_vigia_t;
void baro_vigia_iniciar(baro_vigia_t *b);
/* Una muestra (válida o no) cada dt_s; devuelve b->quieto. Un dato inválido reinicia la ventana. */
bool baro_vigia_paso(baro_vigia_t *b, bool valido, float altura_m, float dt_s);

typedef struct {
    bool imu_lista;
    bool imu_falla;             /* la IMU dejó de responder -> ERROR */
    bool lazo_atrasado;         /* atraso > LAZO_ATRASO_MAX_MS -> ERROR */
    float alabeo, cabeceo;      /* grados (Kalman) */
    float acelerador;           /* 0..1 integrado */
    float palanca_potencia;     /* -1..1, último paquete */
    bool enlace_autorizado;
    uint32_t ms_sin_control;    /* desde el último paquete de palancas */
    float v_celda;              /* V por celda; < 0 = sin medida (no bloquea el armado) */
    /* Sensores para el failsafe (los dos opcionales: false = no hay o el dato es viejo). */
    bool baro_valido;
    float altura_m;             /* barómetro, relativa (solo importan sus cambios) */
    bool lidar_valido;
    float suelo_m;              /* LiDAR: distancia al suelo (ya sin el offset de montaje) */
    /* Geocerca de misión (components/control/geocerca.c, la vigila tarea_vuelo): NULL = dentro
     * o sin misión; si no, el texto de la violación -> FAILSAFE con ese motivo (solo MODO_VUELO). */
    const char *geocerca_motivo;
    /* IMU (R2F-01/06, R4F-01): acel_g = fuerza específica VERTICAL (marco tierra, + = arriba) en g:
     * el vector del acelerómetro (FRD) proyectado con la actitud del Kalman. Quieto o apoyado (aun
     * en pendiente) vale 1 g; en el aire, empuje/peso. Es LINEAL en la vibración (la lateral no
     * suma, la vertical promedia 0), a diferencia del módulo |a|, que la rectifica. giro_dps =
     * |giro| en °/s. acel_valida = false: no se usa. */
    bool acel_valida;
    float acel_g;
    float giro_dps;
} entradas_armado_t;

/* Lo ajustable del armado y del failsafe (Kconfig en el firmware; en la PC, lo que pida la prueba). */
typedef struct {
    float acelerador_flotar;    /* acelerador con el que flota (peso / empuje común); <= 0 = desconocido */
    float failsafe_factor;      /* descenso abierto = factor * flotar (o * acelerador al entrar si no se conoce) */
    float failsafe_vel_bajada;  /* m/s de bajada con barómetro (lazo cerrado), cerca del suelo */
    float failsafe_vel_bajada_alta; /* m/s de bajada por encima de ARMADO_FS_ALTURA_RAPIDA_M (R2F-01) */
    float suelo_lidar_m;        /* LiDAR por debajo = indicio de suelo: con IMU lo confirma la sonda (R4F-07) */
    float banco_acelerador_max; /* tope del acelerador en MODO_BANCO (no despega en la mesa) */
    bool bateria_aterrizar;     /* < BATERIA_V_CELDA_MIN sostenido -> FAILSAFE (vuelo) / desarmar (banco) */
} ajustes_armado_t;

/* Defaults CONSERVADORES (los mismos que los de Kconfig.projbuild). */
#define ARMADO_FS_FACTOR_DEFECTO        0.90f
#define ARMADO_FS_VEL_BAJADA_DEFECTO    0.5f
#define ARMADO_FS_VEL_BAJADA_ALTA_DEFECTO 1.5f
#define ARMADO_FS_ALTURA_RAPIDA_M       15.0f   /* por encima (baro sobre el cero, o LiDAR) se baja rápido */
#define ARMADO_SUELO_LIDAR_DEFECTO_M    0.20f
#define ARMADO_BANCO_ACEL_MAX_DEFECTO   0.40f

/* Detección de "en tierra" y batería (fijas; ver armado.c). */
#define FS_SUELO_LIDAR_S        0.5f    /* SIN acelerómetro: LiDAR bajo el umbral seguido y barómetro quieto */
/* Respaldo SIN acelerómetro (en el firmware no pasa: sin IMU no se arma): barómetro quieto
 * con el acelerador muy por debajo de flotar. */
#define FS_SUELO_BARO_S         2.0f
#define FS_BARO_QUIETO_MS       0.20f   /* |v vertical| menor = "no se mueve" */
#define FS_SUELO_ACEL_FRAC      0.60f   /* acelerador <= esto * flotar para creer que está apoyado */
#define FS_BAJA_QUIETO_POR_S    0.10f   /* (solo sin acelerómetro) quieto: el acelerador baja así */
#define FS_BARO_CONGELADO_S     0.6f    /* misma altura exacta este tiempo = barómetro trabado (R3F-03) */
/* R7F-01: barómetro "fresco pero falso" (congelado con ruido mínimo): en cada ventana de
 * BARO_VENTANA_S el rango de sus lecturas debe pasar de BARO_RANGO_MIN_M. Un MS5611/MS5607 real, con
 * la media de ~9 lecturas, tiene ruido de cm (y en vuelo el soplo de las hélices suma más): moverse
 * menos de 4 mm en 2 s es un sensor trabado. Con el dron armado, una ventana así lo deja como caído
 * hasta desarmar. */
#define BARO_VENTANA_S          2.0f
#define BARO_RANGO_MIN_M        0.004f
/* R7F-01: piso del integrador del lazo con baro (x el menor flotar conocido), salvo que el propio baro
 * lo vea subir (corriente ascendente), en la sonda o con indicio de contacto. */
#define FS_PISO_BARO_FRAC       0.5f
/* R7F-05: una falla corta del baro en un failsafe con baro no lo pasa a la bajada fija: se mantiene
 * el acelerador (sin subir) hasta FS_BARO_GRACIA_S; si vuelve, sigue el lazo con baro. */
#define FS_BARO_GRACIA_S        1.5f
/* R8F-05: baro intermitente: más de FS_BARO_INTERMITENTE_FRAC del tiempo sin dato (media de
 * FS_BARO_INTERMITENTE_TAU_S, en el aire) = caído hasta desarmar. */
#define FS_BARO_INTERMITENTE_TAU_S 10.0f
#define FS_BARO_INTERMITENTE_FRAC  0.3f
/* R7F-04: sin baro, con el LiDAR viendo el suelo acercarse rápido (< FS_SB_LIDAR_M y bajando más rápido
 * que FS_SB_LIDAR_VEL_MS), se frena con la velocidad del LiDAR hasta el acelerador inicial de la bajada (R8F-02):
 * solo mientras el suelo se acerca (no puede subir: al dejar de bajar el freno se apaga). */
#define FS_SB_LIDAR_M           8.0f
#define FS_SB_LIDAR_VEL_MS      0.60f
#define FS_SB_LIDAR_OBJ_MS      0.30f
#define FS_TAU_VZ_LIDAR_S       0.1f
#define FS_SB_LIDAR_KP          3.0f    /* x la ganancia del lazo con baro (frenar en pocos metros) */
/* R8F-02: lecturas del LiDAR que no puede dar un dron (follaje que entra y sale, un techo): un salto de
 * más de FS_SB_LIDAR_SALTO_M entre lecturas o más de FS_SB_LIDAR_VMAX_MS reinicia la referencia; hacen
 * falta FS_SB_LIDAR_COH lecturas coherentes seguidas para frenar. El freno nunca pasa del acelerador
 * con que arrancó la bajada fija (sigue siendo monótono respecto de ese techo). */
#define FS_SB_LIDAR_SALTO_M     0.3f
#define FS_SB_LIDAR_VMAX_MS     15.0f
#define FS_SB_LIDAR_COH         5u

/* Acelerómetro: fuerza específica vertical filtrada. En el aire mide empuje/peso (+ arrastre);
 * APOYADO mide 1 g aunque el empuje baje. Eso es la base de la "sonda de suelo" (R3F-01). */
#define FS_TAU_ACEL_S           0.02f   /* para golpes y para integrar la velocidad vertical */
#define FS_TAU_LENTO_S          0.15f   /* para "apoyado" / "cayendo" (quita la vibración) */
#define FS_QUIETO_ACEL_G        0.15f   /* | |a| - 1 g | menor = apoyado o flotando quieto */
#define FS_QUIETO_GIRO_DPS      20.0f
#define FS_CAIDA_G              0.6f    /* |a| filtrada por debajo = cayendo (nunca "en tierra") */
#define FS_TOQUE_G              1.3f    /* x cero sobre el "1 g en vuelo" (+0.3 g) = golpe/toque (posible contacto) */
#define FS_GOLPE_MAX_S          0.15f   /* golpe más corto que esto = impacto (se detuvo) */

/* Retención al entrar (R4F-01/03): FS_RETENCION_S con el acelerador de flotar del PILOTO (media de
 * los últimos segundos de vuelo). Con poco vuelo (< FS_PILOTO_MIN_S), la media del acelerómetro en
 * ese tiempo es su "1 g en vuelo" (absorbe el error de escala en vuelo, la deriva térmica y lo que
 * quede de la vibración). Con más vuelo, ver R5F-01 abajo. */
#define FS_RETENCION_S          1.0f
#define FS_TAU_PILOTO_S         2.0f    /* media del acelerador del piloto en vuelo */
#define FS_PILOTO_MIN_S         2.0f    /* con menos vuelo que esto se usa el acelerador al entrar */
#define FS_REF_MIN              0.45f   /* x flotar configurado: límites del flotar del piloto */
#define FS_REF_MAX              1.15f
#define FS_RET_MIN_S            0.2f    /* R5F-03: con menos muestras la retención no fija el "1 g" (se usa el cero) */
/* R5F-01/04/05: con vuelo suficiente el "1 g en vuelo" sale del VUELO (ARMADO con enlace fresco),
 * no de la retención: media lenta de la vertical menos lo que cambió la velocidad estimada en esa
 * ventana (una subida o un crucero que acelera no se toman por sesgo). Se congela en cuanto el
 * enlace se atrasa (el dron se nivela y acelera de verdad). Con barómetro no hay retención. */
#define FS_TAU_REF_AIRE_S       3.0f
#define FS_REF_FRESCO_MS        150u    /* palancas más viejas: no se actualiza (ni el flotar del piloto) */
/* R6: flotar APRENDIDO en ARMADO con el barómetro sano (vz del baro ≈ 0, casi nivelado, sin
 * maniobra): u · cos(alabeo) · cos(cabeceo), corregido por lo poco que acelere. */
#define FS_FLOTAR_VZ_MS         0.3f
#define FS_FLOTAR_INCL_GRADOS   15.0f
#define FS_FLOTAR_GIRO_DPS      30.0f
#define FS_FLOTAR_TAU_S         3.0f
#define FS_FLOTAR_MIN_S         2.0f    /* con menos tiempo aprendido no se usa */
#define FS_FLOTAR_ALTURA_M      1.5f    /* sobre el despegue (en el suelo el acelerador no es el flotar) */
/* R6 (R6F-01..04): SIN barómetro sano la altura no es observable y toda estimación en vuelo (flotar
 * medido, escala, corrientes) se puede engañar. tarea_vuelo no arma en MODO_VUELO sin barómetro;
 * si el barómetro falla EN EL AIRE, el failsafe usa un acelerador MONÓTONO NO CRECIENTE:
 *   u0 = FS_SB_INICIO x mín(flotar configurado, flotar aprendido con el baro); sin flotar
 *        aprendido, FS_SB_INICIO_PILOTO x mín(configurado, media del piloto o acelerador al entrar),
 *   y baja FS_SB_DECAE_POR_S x u0 por segundo (FS_SB_SUBE_X veces más rápido mientras el
 *   acelerómetro lo ve subir: corriente ascendente) hasta FS_SB_PISO_FRAC x u0. La sonda baja y
 *   vuelve, como mucho, a ese plan. Nunca sube por una estimación: termina abajo aunque la estimación
 *   esté mal; lo peor es un toque más duro (PROTOCOLO.md, failsafe sin barómetro). */
#define FS_SB_INICIO            0.95f
#define FS_SB_INICIO_PILOTO     0.90f   /* sin flotar aprendido con el baro (configurado o media del piloto: no son medidas) */
#define FS_SB_DECAE_POR_S       0.0040f
#define FS_SB_PISO_FRAC         0.80f
#define FS_SB_SUBE_X            25.0f   /* x el ritmo mientras sube con claridad (vz_f > FS_SUBE_MS) */
/* R6F-06: con baro, si sigue bajando más rápido que lo pedido + FS_FRENO_MARGEN_MS durante
 * FS_BAJA_SOSTENIDA_S (no una ráfaga en el baro), el integrador puede quedar sobre el tope. */
#define FS_BAJA_SOSTENIDA_S     4.0f
/* Con baro, subiendo con claridad (corriente ascendente) el integrador del lazo baja más rápido. */
#define FS_SUBE_MS              1.5f
#define FS_SUBE_BARO_MS         1.0f
#define FS_SUBE_KI              4.0f

/* Velocidad vertical (R3F-01/02/07, R4F-01/03): integra el acelerómetro vertical menos su sesgo y,
 * si hay barómetro, lo corrige con él: filtro complementario de 3.er orden (altura, velocidad y
 * SESGO del acelerómetro; polos en ω = 0.6 rad/s): un sesgo constante ya no deja error de
 * velocidad. Sin barómetro, fuga lenta hacia 0 (solo la usa la sonda: el acelerador es el monótono). */
#define VZ_K1                   1.8f    /* 3 ω */
#define VZ_K2                   1.08f   /* 3 ω^2 */
#define VZ_K3                   0.216f  /* ω^3 */
#define VZ_SESGO_MAX            10.0f   /* m/s^2 */
#define VZ_FUGA_S               30.0f
#define VZ_TAU_BARO_S           0.5f    /* velocidad SOLO del barómetro (la sonda no depende del acelerómetro) */

/* Sonda de suelo del failsafe (R3F-01/03, R4F-02): baja el acelerador en rampa hasta
 * FS_SONDA_PISO x el acelerador que llevaba (no el configurado: un dron más liviano que
 * DRON_PESO_G también cae a medio empuje). En el aire la vertical cae enseguida: se aborta y el
 * lazo vuelve a subir el acelerador. Apoyado se queda en 1 g: FS_SONDA_S así = en tierra. Todas
 * las condiciones (no una) deben cumplirse: 1 g respecto al cero de tierra Y respecto al "1 g en
 * vuelo" (salvo tras un golpe/LiDAR), sin giro, sin subir (corriente ascendente) y, con
 * barómetro, sin bajar. Si en el piso no confirma en FS_SONDA_CONFIRMA_S, se aborta. */
#define FS_SONDA_PISO_SB        0.25f   /* R6: sin barómetro, la sonda baja hasta aquí (x lo que llevaba) */
#define FS_SONDA_PISO           0.50f   /* x acelerador al empezar: apoyado no despega; en el aire caería a 0.5 g */
#define FS_SONDA_RAMPA          0.25f   /* x flotar por segundo */
#define FS_SONDA_S              1.0f    /* en el piso, apoyado, este tiempo */
#define FS_SONDA_CONFIRMA_S     0.5f    /* en el piso sin "apoyado" este tiempo: aborta */
#define FS_SONDA_CAIDA_G        0.93f   /* x cero de tierra, por debajo: en el aire (apoyado >= 1 g) */
#define FS_SONDA_RAZON_MIN      0.92f   /* x "1 g en vuelo", por debajo: en el aire (sin indicio de contacto) */
#define FS_SONDA_REF_MAX        1.03f   /* R5F-02: ese criterio solo si el "1 g en vuelo" no pasa de esto x cero */
#define FS_SONDA_GOLPE_G        1.35f   /* x cero, por encima: todavía rebotando */
#define FS_SONDA_GIRO_DPS       60.0f   /* giro filtrado por encima: se está moviendo */
#define FS_SONDA_SUBE_MS        0.5f    /* subiendo más rápido que esto: no está apoyado */
#define FS_SONDA_SUBE_REL_MS    1.0f    /* sin barómetro, tras un impacto: subió esto desde que llegó al piso */
#define FS_SONDA_SUBE_SB_MS     1.0f    /* sin barómetro, en absoluto (vz_f sin baro lleva error) */
#define FS_SONDA_VZ_MS          0.7f    /* con barómetro (solo): bajando esto más rápido que al empezar = en el aire */
#define FS_SONDA_BAJA_M         1.5f    /* con barómetro: bajó más que esto durante la sonda = en el aire */
#define FS_SONDA_PERIODO_S      10.0f   /* sin indicio, una sonda cada tanto (red de seguridad) */
#define FS_SONDA_ESPERA_S       2.0f    /* tras una sonda abortada, mínimo antes de otra por indicio */
#define FS_SONDA_MAX_S          6.0f    /* sonda sin veredicto: se termina (y se repite luego) */
#define FS_LIDAR_CERCA_M        0.5f    /* LiDAR que deja de medir tras leer menos: zona ciega = indicio */

#define TIERRA_ARMADO_S         1.0f    /* ARMADO con acelerador 0 y evidencia de suelo -> en_vuelo = false */
#define TIERRA_BARO_M           0.3f    /* el barómetro no se movió más de esto en la ventana */
#define TIERRA_CAIDA_G          0.85f   /* acelerador 0 y |a| por debajo = cayó: sin golpe, la IMU sola no vale (R3F-08) */
#define BATERIA_AVISO_S         3.0f    /* < BATERIA_V_CELDA_AVISO sostenido -> bateria_baja */
#define BATERIA_CRITICA_S       5.0f    /* < BATERIA_V_CELDA_MIN sostenido -> aterrizar */

typedef enum {
    ARMAR_RECHAZADO = 0,        /* motivo dice por qué */
    ARMAR_NUEVO,                /* DESARMADO -> ARMADO: quien llama reinicia acelerador y PID */
    ARMAR_YA_ARMADO,            /* ya estaba ARMADO: NO es un armado nuevo; no tocar nada (L6-01) */
} resultado_armar_t;

typedef struct {
    estado_vuelo_t estado;
    modo_t modo;
    uint32_t ms_ralenti;        /* armado con acelerador en 0 */
    float t_failsafe_s;         /* tiempo dentro de FAILSAFE */
    float acelerador_failsafe;  /* acelerador de la rampa de descenso */
    char motivo[48];
    ajustes_armado_t ajustes;
    bool en_vuelo;              /* airmode: despegó y no se detectó suelo (lo usa el mezclador) */
    bool despego;               /* desde el armado el acelerador pasó de 0.15 alguna vez (no se borra en tierra) */
    bool bateria_baja;          /* aviso (se queda hasta desarmar) */
    float t_bateria_aviso_s, t_bateria_critica_s;
    /* failsafe */
    float fs_entrada;           /* acelerador al entrar */
    float fs_base;              /* objetivo de la rampa (lazo abierto) */
    float fs_integral;          /* lazo de velocidad vertical (barómetro) */
    float fs_ref;               /* "flotar" de referencia (estimado o acelerador al entrar) */
    float fs_t_suelo_lidar_s, fs_t_suelo_baro_s;
    bool fs_contacto;           /* indicio de suelo (toque, LiDAR cerca o en su zona ciega) */
    bool fs_lidar_cerca;        /* el LiDAR leía < FS_LIDAR_CERCA_M */
    bool fs_sonda;              /* sonda de suelo en curso */
    float fs_sonda_u;           /* techo del acelerador durante la sonda (rampa hacia el piso) */
    float fs_sonda_t_s, fs_sonda_apoyado_s, fs_t_sin_sonda_s;
    float fs_sonda_h0;          /* altura del barómetro (cruda) al empezar la sonda (NaN sin él) */
    float fs_sonda_piso;        /* acelerador mínimo de esta sonda */
    float fs_golpe_s;           /* duración del golpe en curso */
    float fs_sonda_vz0;         /* vz_f al llegar al piso de la sonda */
    float fs_sonda_vzb0;        /* velocidad del barómetro al empezar la sonda */
    float fs_sonda_sin_conf_s;  /* en el piso sin "apoyado" */
    bool fs_retencion;          /* primer segundo: acelerador de flotar del piloto, mide el "1 g en vuelo" */
    float fs_ret_suma;
    uint32_t fs_ret_n;
    float fs_acel_ref;          /* "1 g en vuelo" (crudo); 0 = sin medir (se usa acel_cero) */
    float u_piloto_f, t_vuelo_s;/* media del acelerador del piloto y tiempo en el aire (ARMADO) */
    float ref_aire;             /* R5F-01: "1 g en vuelo" medido en ARMADO (0 = sin dato) */
    float ref_aire_a, ref_aire_vz; /* sus medias lentas de la vertical y de vz_f */
    float t_ref_aire_s;         /* tiempo acumulado en esa media */
    float fs_u_ret;             /* acelerador durante la retención */
    float fs_flotar_med;        /* flotar "medido" que usa el failsafe sin baro (0 = sin dato) */
    float flotar_aprendido, t_flotar_s; /* R6: flotar aprendido con el baro en ARMADO y su tiempo */
    float h_despegue;           /* R6: baro al despegar (NaN = sin dato): no aprende en el suelo */
    bool fs_sb;                 /* R6: failsafe sin barómetro (acelerador monótono) en curso */
    float fs_baja_s;            /* R6F-06: tiempo seguido con el baro bajando más rápido que lo pedido */
    float fs_base_min;          /* R6F-06: base del tope aprendida en este failsafe (más pesado de lo creído) */
    float fs_sb_u0, fs_sb_u;    /* su arranque y su valor actual */
    /* acelerómetro y giro filtrados */
    bool acel_f_ini;
    float acel_f, acel_lento, giro_f;
    float acel_cero;            /* |a| apoyado antes de despegar (calibra la escala); 0 = sin dato */
    /* velocidad vertical (+ = sube) y altura del barómetro filtradas */
    bool h_ini;
    float h_f, vz_f;
    float vz_sesgo;             /* sesgo del acelerómetro vertical (m/s^2) */
    float h_baro_f, vz_baro;    /* barómetro solo: altura filtrada y su velocidad */
    bool baro_f_ini;
    bool baro_ok;               /* barómetro válido y no trabado */
    float baro_ultimo, baro_igual_s;
    baro_vigia_t baro_vigia;    /* R7F-01 */
    bool baro_falso;            /* R7F-01: se vio quieto de más armado: caído hasta desarmar */
    float fs_sin_baro_s;        /* R7F-05: tiempo sin baro dentro de un failsafe que lo tenía */
    bool fs_baro_visto;         /* R7F-05: este failsafe tuvo baro sano */
    float flotar_proy, t_proy_s;/* R7F-03: acelerador del piloto proyectado (cos φ cos θ) con el baro quieto */
    float u_proy_f;             /* R8F-03: media del acelerador del piloto proyectado, SIEMPRE (con o sin baro) */
    float lidar_dt;             /* R8F-02: tiempo desde la última lectura distinta del LiDAR */
    uint32_t lidar_coh;         /* R8F-02: lecturas seguidas coherentes (sin saltos imposibles) */
    bool toque_visto;           /* R8F-04: hubo un toque (pico > FS_TOQUE_G) desde el despegue */
    float baro_muerto_ema;      /* R8F-05: fracción del tiempo sin baro (media de FS_BARO_INTERMITENTE_TAU_S) */
    float lidar_prev, vz_lidar; /* R7F-04: velocidad del LiDAR (NaN prev = sin dato) */
    /* detección de tierra en ARMADO (R2F-06, R3F-08) */
    float tierra_s, tierra_alt_ref;
    bool tierra_caida;
} armado_t;

void armado_iniciar(armado_t *a);                     /* DESARMADO, MODO_VUELO, ajustes por defecto */
void armado_ajustes_defecto(ajustes_armado_t *c);
void armado_configurar(armado_t *a, const ajustes_armado_t *c);   /* valores fuera de rango -> defecto */

/* Acelerador con el que el dron flota: peso / (4 * empuje común por motor). <= 0 si no se sabe
 * (sin curvas ni tabla). Si el empuje no alcanza (>= 1) devuelve 1. */
float armado_flotar_estimado(float peso_g, float empuje_comun_g);

/* Devuelve ARMAR_NUEVO / ARMAR_YA_ARMADO si se aceptó; ARMAR_RECHAZADO con a->motivo si no. */
resultado_armar_t armado_pedir_armar(armado_t *a, const entradas_armado_t *e);
void armado_desarmar(armado_t *a, const char *motivo);
void armado_paro(armado_t *a);                        /* desde cualquier estado salvo ERROR -> DESARMADO */
bool armado_pedir_modo(armado_t *a, modo_t modo);     /* solo DESARMADO */

/* Transiciones automáticas, una vez por ms (dt_s = paso real; si no es (0, 0.1] se usa
 * LAZO_DT_S). Devuelve el acelerador que debe usarse este paso: el de la entrada en
 * ARMADO (limitado en banco), el del descenso en FAILSAFE, 0 si no.
 * Reglas (5.8 + auditoría R1): inclinación > 60° desarma; 10 s armado en ralentí desarma;
 * > CONTROL_PERDIDO_MS o enlace caído -> FAILSAFE (en MODO_BANCO -> DESARMADO); en FAILSAFE
 * se baja en lazo cerrado de velocidad vertical (acelerómetro vertical + barómetro; sin
 * barómetro, acelerador monótono no creciente, R6) y SOLO se desarma con la sonda de suelo
 * (con el acelerador a la mitad de lo que llevaba la vertical sigue en 1 g; el LiDAR bajo es
 * solo indicio, R4F-07); NUNCA por tiempo;
 * batería crítica sostenida -> FAILSAFE; imu_falla o lazo_atrasado -> ERROR (no sale). */
float armado_paso(armado_t *a, const entradas_armado_t *e, float dt_s);

/* Tope del acelerador según el modo (MODO_BANCO: ajustes.banco_acelerador_max). */
float armado_limitar_acelerador(const armado_t *a, float acelerador);

/* true si las palancas de actitud deben ir a 0 (nivelar): > CONTROL_VIGENTE_MS o FAILSAFE. */
bool armado_nivelar(const armado_t *a, const entradas_armado_t *e);

bool armado_motores_activos(const armado_t *a);       /* ARMADO o FAILSAFE */

/* "Airmode": el dron despegó desde el armado (mantener correcciones con acelerador 0). */
bool armado_en_vuelo(const armado_t *a);

/* ¿Reiniciar el PID en este cambio de estado? Sí al armar, al desarmar y al pasar a ERROR;
 * NO de ARMADO a FAILSAFE (la integral compensa el centro de gravedad justo cuando empieza
 * el descenso sin piloto, L6-10). */
bool armado_reiniciar_pid(estado_vuelo_t previo, estado_vuelo_t nuevo);
