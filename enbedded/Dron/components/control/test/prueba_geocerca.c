/* prueba_geocerca.c — geocerca de misión a bordo (contratos_mapa.md §7, pendiente P1). */
#include <math.h>
#include <stdio.h>

#include "geocerca.h"

static int fallos = 0, comprobaciones = 0;
#define COMPROBAR(c)                                                   \
    do {                                                               \
        comprobaciones++;                                              \
        if (!(c)) {                                                    \
            fallos++;                                                  \
            printf("  FALLO %s:%d: %s\n", __FILE__, __LINE__, #c);     \
        }                                                              \
    } while (0)

#define M_POR_GRADO 111194.93   /* R * pi / 180 */
static const geocerca_punto_t HOME = {21.16, -86.85, 0.0f};

static double norte(double m) { return HOME.lat + m / M_POR_GRADO; }

static void prueba_distancia(void)
{
    COMPROBAR(fabsf(geocerca_distancia_m(0.0, 10.0, 1.0, 10.0) - 111194.9f) < 50.0f);
    COMPROBAR(fabsf(geocerca_distancia_m(HOME.lat, HOME.lon, norte(100.0), HOME.lon) - 100.0f) < 0.5f);
    COMPROBAR(fabsf(geocerca_distancia_m(HOME.lat, HOME.lon, norte(1.0), HOME.lon) - 1.0f) < 0.1f);
    COMPROBAR(fabsf(geocerca_distancia_m(HOME.lat, HOME.lon, norte(8000.0), HOME.lon) - 8000.0f) < 5.0f);
    /* Este-oeste en Cancún: el coseno de la latitud acorta el grado de longitud. */
    double dlon = 1000.0 / (M_POR_GRADO * cos(HOME.lat * 3.14159265358979 / 180.0));
    COMPROBAR(fabsf(geocerca_distancia_m(HOME.lat, HOME.lon, HOME.lat, HOME.lon + dlon) - 1000.0f) < 2.0f);
    /* Antimeridiano: 0.001 grados, no 359.999. */
    COMPROBAR(fabsf(geocerca_distancia_m(1.0, 179.9995, 1.0, -179.9995) - 111.2f) < 1.0f);
    COMPROBAR(geocerca_distancia_m(HOME.lat, HOME.lon, HOME.lat, HOME.lon) == 0.0f);
}

static void prueba_coordenadas(void)
{
    COMPROBAR(geocerca_coordenada_valida(HOME.lat, HOME.lon));
    COMPROBAR(!geocerca_coordenada_valida(0.0, 0.0));
    COMPROBAR(!geocerca_coordenada_valida(NAN, HOME.lon));
    COMPROBAR(!geocerca_coordenada_valida(HOME.lat, INFINITY));
    COMPROBAR(!geocerca_coordenada_valida(91.0, 0.5));
    COMPROBAR(!geocerca_coordenada_valida(10.0, 180.5));
}

static void prueba_plan(void)
{
    geocerca_punto_t wp[GEOCERCA_MAX_WAYPOINTS + 1];
    for (int i = 0; i <= GEOCERCA_MAX_WAYPOINTS; i++) {
        wp[i] = (geocerca_punto_t){norte(100.0 * i), HOME.lon, 12.0f};
    }
    int malo = 99;
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 8000.0f, 122.0f, &malo) == GEOCERCA_OK && malo == -1);
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 50, 8000.0f, 122.0f, NULL) == GEOCERCA_OK);
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 51, 8000.0f, 122.0f, NULL) == GEOCERCA_PLAN_VACIO);
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 0, 8000.0f, 122.0f, NULL) == GEOCERCA_PLAN_VACIO);
    COMPROBAR(geocerca_valida_plan(&HOME, NULL, 3, 8000.0f, 122.0f, NULL) == GEOCERCA_PLAN_VACIO);
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 0.0f, 122.0f, NULL) == GEOCERCA_PARAMETROS);
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 9000.0f, 122.0f, NULL) == GEOCERCA_PARAMETROS);
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, NAN, 122.0f, NULL) == GEOCERCA_PARAMETROS);
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 8000.0f, 200.0f, NULL) == GEOCERCA_PARAMETROS);
    geocerca_punto_t cero = {0.0, 0.0, 0.0f};
    COMPROBAR(geocerca_valida_plan(&cero, wp, 3, 8000.0f, 122.0f, NULL) == GEOCERCA_HOME_INVALIDO);

    wp[1].lat = norte(8001.0);
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 8000.0f, 122.0f, &malo) == GEOCERCA_WAYPOINT_LEJOS && malo == 1);
    wp[1].lat = norte(100.0);
    wp[2].alt_m = 130.0f;
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 8000.0f, 122.0f, &malo) == GEOCERCA_WAYPOINT_ALTO && malo == 2);
    wp[2].alt_m = NAN;
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 8000.0f, 122.0f, &malo) == GEOCERCA_WAYPOINT_INVALIDO && malo == 2);
    wp[2].alt_m = -1.0f;
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 8000.0f, 122.0f, NULL) == GEOCERCA_WAYPOINT_INVALIDO);
    wp[2].alt_m = 12.0f;
    wp[0].lon = 200.0;
    COMPROBAR(geocerca_valida_plan(&HOME, wp, 3, 8000.0f, 122.0f, &malo) == GEOCERCA_WAYPOINT_INVALIDO && malo == 0);
}

static void prueba_violada(void)
{
    COMPROBAR(geocerca_violada(&HOME, norte(8010.0), HOME.lon, 50.0f, 8000.0f, 122.0f) == GEOCERCA_OK);   /* margen 20 m */
    COMPROBAR(geocerca_violada(&HOME, norte(8030.0), HOME.lon, 50.0f, 8000.0f, 122.0f) == GEOCERCA_FUERA);
    COMPROBAR(geocerca_violada(&HOME, norte(10.0), HOME.lon, 123.0f, 8000.0f, 122.0f) == GEOCERCA_ALTURA);
    COMPROBAR(geocerca_violada(&HOME, norte(10.0), HOME.lon, NAN, 8000.0f, 122.0f) == GEOCERCA_OK);
    COMPROBAR(geocerca_violada(&HOME, NAN, HOME.lon, 10.0f, 8000.0f, 122.0f) == GEOCERCA_FUERA);
    /* Geocerca chica de prueba (50 m). */
    COMPROBAR(geocerca_violada(&HOME, norte(65.0), HOME.lon, 5.0f, 50.0f, 30.0f) == GEOCERCA_OK);
    COMPROBAR(geocerca_violada(&HOME, norte(75.0), HOME.lon, 5.0f, 50.0f, 30.0f) == GEOCERCA_FUERA);
}

static geocerca_entrada_t en(bool fix, double norte_m, float baro)
{
    return (geocerca_entrada_t){fix, norte(norte_m), HOME.lon, 30.0f, isfinite(baro), baro};
}

static void prueba_monitor(void)
{
    geocerca_monitor_t m;
    geocerca_t g = {.activa = true, .mission_number = 41, .home = HOME, .radio_m = 100.0f, .altura_max_m = 30.0f};
    geocerca_entrada_t e;

    /* Inactiva: nada se vigila (vuelo manual, modo banco, demostración). */
    geocerca_t apagada = g;
    apagada.activa = false;
    geocerca_monitor_iniciar(&m, &apagada, 0.0f, 30.0f);
    e = en(false, 0.0, NAN);
    for (int i = 0; i < 1000; i++) COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK);

    /* Sin fix: 5 s de gracia, luego SIN_FIX. */
    geocerca_monitor_iniciar(&m, &g, 0.0f, 30.0f);
    geocerca_resultado_t r = GEOCERCA_OK;
    int pasos = 0;
    while (r == GEOCERCA_OK && pasos < 1000) {
        r = geocerca_monitor_paso(&m, &e, 0.01f);
        pasos++;
    }
    COMPROBAR(r == GEOCERCA_SIN_FIX && pasos >= 500 && pasos <= 502);

    /* R2F-03: el centro es el home DEL PLAN aunque el dron arme a 90 m de él. */
    geocerca_monitor_iniciar(&m, &g, 2.0f, 30.0f);   /* baro al armar: 2 m */
    COMPROBAR(m.home_fijado && m.home.lat == HOME.lat);
    e = en(true, 90.0, 2.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK);
    e = en(true, 110.0, 7.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK);   /* 110 < 100 + 20 */
    COMPROBAR(fabsf(m.distancia_m - 110.0f) < 0.5f && fabsf(m.altura_m - 5.0f) < 1e-3f);
    e = en(true, 125.0, 7.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_FUERA);   /* antes: 35 m del punto de armado = OK */
    e = en(true, 200.0, 7.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_FUERA);
    /* Altura relativa al barómetro AL ARMAR (2 m): 31 m -> 29 m sobre el despegue: bien. */
    e = en(true, 0.0, 31.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK);
    e = en(true, 0.0, 32.5f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_ALTURA);
    /* R2F-03 (altura): la misión llega con el dron YA a 100 m; la referencia sigue siendo el
     * despegue (0 m), no la altura actual: a 100 m con techo 30 m -> ALTURA. */
    geocerca_monitor_iniciar(&m, &g, 0.0f, 30.0f);
    e = en(true, 0.0, 100.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_ALTURA);
    /* Sin barómetro: altura del GPS respecto a la del despegue (30 m). */
    geocerca_monitor_iniciar(&m, &g, NAN, 30.0f);
    e = en(true, 0.0, NAN);
    e.alt_gps_m = 30.0f + 31.0f;
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_ALTURA);
    e.alt_gps_m = 30.0f + 29.0f;
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK);
    /* Pérdidas cortas de fix (< 5 s) no disparan; el contador vuelve a 0 con el fix. */
    geocerca_monitor_iniciar(&m, &g, 2.0f, 30.0f);
    e = en(false, 0.0, 2.0f);
    for (int i = 0; i < 450; i++) COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK);
    e = en(true, 0.0, 2.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK && m.sin_fix_s == 0.0f);
    e = en(false, 0.0, 2.0f);
    for (int i = 0; i < 450; i++) COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK);
    for (int i = 0; i < 60; i++) r = geocerca_monitor_paso(&m, &e, 0.01f);
    COMPROBAR(r == GEOCERCA_SIN_FIX);
    /* Sin fix pero subiendo: la altura se vigila igual. */
    geocerca_monitor_iniciar(&m, &g, 0.0f, 30.0f);
    e = en(false, 0.0, 40.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_ALTURA);
    /* "fix" con coordenada basura: cuenta como sin fix. */
    geocerca_monitor_iniciar(&m, &g, 0.0f, 30.0f);
    e = (geocerca_entrada_t){true, 0.0, 0.0, 30.0f, true, 0.0f};
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK && m.sin_fix_s > 0.0f);
    /* Plan sin home válido (no debería llegar): centro = primer fix; referencias NaN = primer dato. */
    geocerca_t sin_home = g;
    sin_home.home.lat = NAN;
    geocerca_monitor_iniciar(&m, &sin_home, NAN, NAN);
    COMPROBAR(!m.home_fijado);
    e = en(true, 500.0, 3.0f);
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_OK && m.home_fijado && m.home_alt_baro_m == 3.0f);
    COMPROBAR(geocerca_texto(GEOCERCA_FUERA)[0] == 'f');

    /* R3F-05: baro sin dato al armar (ref NaN), GPS 2240 m. El baro vuelve a 40 m (GPS 2280):
     * su cero sale del GPS (40 - 40 = 0), no del primer dato. A 80 m (techo 30): ALTURA. */
    geocerca_monitor_iniciar(&m, &g, NAN, 2240.0f);
    e = en(true, 0.0, 40.0f);
    e.alt_gps_m = 2280.0f;
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_ALTURA);
    COMPROBAR(fabsf(m.home_alt_baro_m) < 1e-3f && fabsf(m.altura_m - 40.0f) < 1e-3f);
    e = en(true, 0.0, 80.0f);
    e.alt_gps_m = 2320.0f;
    COMPROBAR(geocerca_monitor_paso(&m, &e, 0.01f) == GEOCERCA_ALTURA && fabsf(m.altura_m - 80.0f) < 1e-3f);
    /* Sin GPS que lo diga (sin fix), el baro tardío NO fija el cero: la altura queda sin dato. */
    geocerca_monitor_iniciar(&m, &g, NAN, 2240.0f);
    e = en(false, 0.0, 40.0f);
    geocerca_monitor_paso(&m, &e, 0.01f);
    COMPROBAR(!isfinite(m.home_alt_baro_m));
}

int main(void)
{
    prueba_distancia();
    prueba_coordenadas();
    prueba_plan();
    prueba_violada();
    prueba_monitor();
    printf("geocerca: %d comprobaciones, %d fallos\n", comprobaciones, fallos);
    return fallos ? 1 : 0;
}
