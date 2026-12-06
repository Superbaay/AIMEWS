/*
 * geocerca.h — geocerca de misión a bordo (lado del vuelo de iniciar_mision; contrato en
 * docs/mapa/contratos_mapa.md §7). C puro, sin ESP-IDF: se prueba en la PC
 * (components/control/test/prueba_geocerca.c).
 *
 * Reparto:
 *   - enlace_api.c (B3) recibe "iniciar_mision" {mission_number, plan_number, home, coordinates_list,
 *     geocerca_m, altura_max_m}, valida el plan con geocerca_valida_plan() y, si pasa, manda al
 *     núcleo 1 un comando CMD_GEOCERCA con un geocerca_t (vuelo_estado.h). Fin/abortar misión:
 *     CMD_GEOCERCA con activa = false.
 *   - tarea_vuelo.c corre geocerca_monitor_* mientras los motores están activos en MODO_VUELO:
 *     home = posición con fix al armar (o al llegar la misión ya armado). Fuera de radio_m +
 *     GEOCERCA_MARGEN_M, por encima de altura_max_m o sin fix > GEOCERCA_SIN_FIX_MAX_S -> el
 *     failsafe existente (descenso vertical controlado y desarme en tierra).
 *
 * Distancias con haversine en float (la resta de coordenadas va en double para no perder los
 * metros; el resto en float, que el S3 calcula por hardware). Error < 0.5 % hasta 10 km.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GEOCERCA_MAX_WAYPOINTS  50        /* lo que acepta la API (3..50) */
#define GEOCERCA_MARGEN_M       20.0f     /* margen sobre el radio antes de abortar (ruido del GPS) */
#define GEOCERCA_SIN_FIX_MAX_S  5.0f      /* sin fix en misión más de esto -> failsafe */
#define GEOCERCA_RADIO_MAX_M    8000.0f   /* mapa_bm.geocerca_radio_m */
#define GEOCERCA_ALTURA_MAX_M   122.0f    /* NOM-107 (mapa_bm.altura_max_m) */
#define GEOCERCA_R_TIERRA_M     6371000.0f

typedef struct {
    double lat, lon;      /* grados (WGS84), como "latitude"/"longitude" del JSON */
    float alt_m;          /* "altitude" del waypoint: sobre el home (en el home no se usa) */
} geocerca_punto_t;

/* Lo que el enlace (B3) entrega al vuelo en CMD_GEOCERCA. */
typedef struct {
    bool activa;              /* false = sin misión (o fin/abortada): no se vigila nada */
    uint32_t mission_number;  /* para los eventos de misión que manda el enlace */
    geocerca_punto_t home;    /* home del plan (informativo: a bordo manda la posición al armar) */
    float radio_m;            /* "geocerca_m" */
    float altura_max_m;       /* "altura_max_m" */
} geocerca_t;

typedef enum {
    GEOCERCA_OK = 0,
    GEOCERCA_FUERA,           /* a más de radio_m + GEOCERCA_MARGEN_M del home */
    GEOCERCA_ALTURA,          /* por encima de altura_max_m */
    GEOCERCA_SIN_FIX,         /* sin fix > GEOCERCA_SIN_FIX_MAX_S */
    GEOCERCA_PARAMETROS,      /* radio/altura no finitos, <= 0 o por encima de los máximos */
    GEOCERCA_HOME_INVALIDO,   /* home fuera de rango, NaN o (0, 0) */
    GEOCERCA_PLAN_VACIO,      /* n <= 0 o > GEOCERCA_MAX_WAYPOINTS */
    GEOCERCA_WAYPOINT_INVALIDO, /* coordenada fuera de rango/NaN o altitud < 0, NaN */
    GEOCERCA_WAYPOINT_LEJOS,  /* waypoint a más de radio_m del home (sin margen) */
    GEOCERCA_WAYPOINT_ALTO,   /* waypoint por encima de altura_max_m */
} geocerca_resultado_t;

/* Texto corto para motivo/logs ("failsafe: fuera de geocerca", ...). */
const char *geocerca_texto(geocerca_resultado_t r);

/* Distancia sobre la esfera, en metros. */
float geocerca_distancia_m(double lat1, double lon1, double lat2, double lon2);
/* lat en [-90, 90], lon en [-180, 180], finitas y no (0, 0) (el "sin dato" de muchos GPS). */
bool geocerca_coordenada_valida(double lat, double lon);
/* radio en (0, GEOCERCA_RADIO_MAX_M] y altura en (0, GEOCERCA_ALTURA_MAX_M], finitos. */
bool geocerca_parametros_validos(float radio_m, float altura_max_m);
/* Valida un plan antes de aceptarlo. *indice_malo (si no es NULL) = waypoint culpable o -1. */
geocerca_resultado_t geocerca_valida_plan(const geocerca_punto_t *home, const geocerca_punto_t *wp, int n,
                                          float radio_m, float altura_max_m, int *indice_malo);
/* ¿Esta posición viola la geocerca? Radio CON el margen GEOCERCA_MARGEN_M; altura sin margen.
 * alt_m = altura sobre el home; NaN = sin dato (no se comprueba). */
geocerca_resultado_t geocerca_violada(const geocerca_punto_t *home, double lat, double lon, float alt_m,
                                      float radio_m, float altura_max_m);

/* ---- Vigilancia en vuelo (tarea_vuelo) ---- */
typedef struct {
    bool fix;                 /* GPS con posición válida (2D/3D) */
    double lat, lon;
    float alt_gps_m;          /* altitud del GPS (msnm); NaN = sin dato */
    bool baro_valido;
    float altura_baro_m;      /* barómetro, relativa al arranque/cero */
} geocerca_entrada_t;

typedef struct {
    geocerca_t g;
    bool home_fijado;
    geocerca_punto_t home;    /* home DEL PLAN (R2F-03); solo si no es válido, el primer fix */
    float home_alt_gps_m, home_alt_baro_m;   /* referencias de altura del DESPEGUE (al armar) */
    float sin_fix_s;
    float distancia_m;        /* última distancia al home (telemetría/logs) */
    float altura_m;           /* última altura sobre el home usada (NaN = sin dato) */
} geocerca_monitor_t;

/* Empieza a vigilar g. Centro = g->home (el del plan, R2F-03). alt_ref_* = barómetro y altitud
 * GPS tomados AL ARMAR (despegue); NaN = sin dato (se toma el primero que llegue). */
void geocerca_monitor_iniciar(geocerca_monitor_t *m, const geocerca_t *g, float alt_ref_baro_m, float alt_ref_gps_m);
/* Un paso (cada ~10 ms). Devuelve GEOCERCA_OK o la violación (FUERA, ALTURA, SIN_FIX). */
geocerca_resultado_t geocerca_monitor_paso(geocerca_monitor_t *m, const geocerca_entrada_t *e, float dt_s);

#ifdef __cplusplus
}
#endif
