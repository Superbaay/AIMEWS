/* geocerca.c — ver geocerca.h. */
#include "geocerca.h"

#include <math.h>
#include <string.h>

#define GRADOS_A_RAD 0.017453292519943295f

const char *geocerca_texto(geocerca_resultado_t r)
{
    switch (r) {
    case GEOCERCA_OK: return "dentro de la geocerca";
    case GEOCERCA_FUERA: return "failsafe: fuera de geocerca";
    case GEOCERCA_ALTURA: return "failsafe: sobre la altura maxima";
    case GEOCERCA_SIN_FIX: return "failsafe: sin fix GPS en mision";
    case GEOCERCA_PARAMETROS: return "geocerca: radio/altura invalidos";
    case GEOCERCA_HOME_INVALIDO: return "geocerca: home invalido";
    case GEOCERCA_PLAN_VACIO: return "geocerca: plan vacio o muy largo";
    case GEOCERCA_WAYPOINT_INVALIDO: return "geocerca: waypoint invalido";
    case GEOCERCA_WAYPOINT_LEJOS: return "geocerca: waypoint fuera del radio";
    case GEOCERCA_WAYPOINT_ALTO: return "geocerca: waypoint sobre la altura max";
    }
    return "geocerca: ?";
}

float geocerca_distancia_m(double lat1, double lon1, double lat2, double lon2)
{
    /* Las diferencias en double (unos metros son 1e-5 grados: en float se perderían); los
     * senos/cosenos en float. */
    float dlat = (float)(lat2 - lat1) * GRADOS_A_RAD;
    double ddlon = lon2 - lon1;
    if (ddlon > 180.0) ddlon -= 360.0;   /* cruzar el antimeridiano (en double: en float se pierden metros) */
    if (ddlon < -180.0) ddlon += 360.0;
    float dlon = (float)ddlon * GRADOS_A_RAD;
    float s1 = sinf(dlat * 0.5f), s2 = sinf(dlon * 0.5f);
    float a = s1 * s1 + cosf((float)lat1 * GRADOS_A_RAD) * cosf((float)lat2 * GRADOS_A_RAD) * s2 * s2;
    if (!(a >= 0.0f)) a = 0.0f;
    if (a > 1.0f) a = 1.0f;
    return 2.0f * GEOCERCA_R_TIERRA_M * asinf(sqrtf(a));
}

bool geocerca_coordenada_valida(double lat, double lon)
{
    if (!isfinite(lat) || !isfinite(lon)) return false;
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) return false;
    return !(lat == 0.0 && lon == 0.0);
}

bool geocerca_parametros_validos(float radio_m, float altura_max_m)
{
    return isfinite(radio_m) && radio_m > 0.0f && radio_m <= GEOCERCA_RADIO_MAX_M && isfinite(altura_max_m) &&
           altura_max_m > 0.0f && altura_max_m <= GEOCERCA_ALTURA_MAX_M;
}

geocerca_resultado_t geocerca_valida_plan(const geocerca_punto_t *home, const geocerca_punto_t *wp, int n,
                                          float radio_m, float altura_max_m, int *indice_malo)
{
    if (indice_malo) *indice_malo = -1;
    if (!geocerca_parametros_validos(radio_m, altura_max_m)) return GEOCERCA_PARAMETROS;
    if (!home || !geocerca_coordenada_valida(home->lat, home->lon)) return GEOCERCA_HOME_INVALIDO;
    if (!wp || n <= 0 || n > GEOCERCA_MAX_WAYPOINTS) return GEOCERCA_PLAN_VACIO;
    for (int i = 0; i < n; i++) {
        if (indice_malo) *indice_malo = i;
        if (!geocerca_coordenada_valida(wp[i].lat, wp[i].lon) || !isfinite(wp[i].alt_m) || wp[i].alt_m < 0.0f) {
            return GEOCERCA_WAYPOINT_INVALIDO;
        }
        if (wp[i].alt_m > altura_max_m) return GEOCERCA_WAYPOINT_ALTO;
        if (geocerca_distancia_m(home->lat, home->lon, wp[i].lat, wp[i].lon) > radio_m) return GEOCERCA_WAYPOINT_LEJOS;
    }
    if (indice_malo) *indice_malo = -1;
    return GEOCERCA_OK;
}

geocerca_resultado_t geocerca_violada(const geocerca_punto_t *home, double lat, double lon, float alt_m,
                                      float radio_m, float altura_max_m)
{
    if (!geocerca_parametros_validos(radio_m, altura_max_m)) return GEOCERCA_PARAMETROS;
    if (!home || !geocerca_coordenada_valida(home->lat, home->lon)) return GEOCERCA_HOME_INVALIDO;
    /* Una posición inválida con "fix" no se puede ubicar: se trata como fuera (lo seguro). */
    if (!geocerca_coordenada_valida(lat, lon)) return GEOCERCA_FUERA;
    if (geocerca_distancia_m(home->lat, home->lon, lat, lon) > radio_m + GEOCERCA_MARGEN_M) return GEOCERCA_FUERA;
    if (isfinite(alt_m) && alt_m > altura_max_m) return GEOCERCA_ALTURA;
    return GEOCERCA_OK;
}

void geocerca_monitor_iniciar(geocerca_monitor_t *m, const geocerca_t *g, float alt_ref_baro_m, float alt_ref_gps_m)
{
    memset(m, 0, sizeof(*m));
    if (g) m->g = *g;
    m->altura_m = NAN;
    /* R2F-03: el centro es el HOME DEL PLAN (el que validó la API y el enlace), no donde
     * esté el dron al empezar a vigilar; la altura se mide desde el DESPEGUE (referencia
     * tomada al armar), aunque la misión llegue ya en el aire. */
    if (g && geocerca_coordenada_valida(g->home.lat, g->home.lon)) {
        m->home = g->home;
        m->home_fijado = true;
    }
    m->home_alt_baro_m = alt_ref_baro_m;
    m->home_alt_gps_m = alt_ref_gps_m;
}

geocerca_resultado_t geocerca_monitor_paso(geocerca_monitor_t *m, const geocerca_entrada_t *e, float dt_s)
{
    if (!m->g.activa) return GEOCERCA_OK;
    if (!(dt_s > 0.0f) || dt_s > 1.0f) dt_s = 0.01f;
    bool fix = e->fix && geocerca_coordenada_valida(e->lat, e->lon);
    if (!fix) {
        m->sin_fix_s += dt_s;
        if (m->sin_fix_s > GEOCERCA_SIN_FIX_MAX_S) return GEOCERCA_SIN_FIX;
    } else {
        m->sin_fix_s = 0.0f;
        if (!m->home_fijado) {   /* plan sin home válido (no debería llegar): primer fix */
            m->home_fijado = true;
            m->home.lat = e->lat;
            m->home.lon = e->lon;
        }
        if (!isfinite(m->home_alt_gps_m)) m->home_alt_gps_m = e->alt_gps_m;
    }
    /* R3F-05: el barómetro no tenía dato al armar. Su cero NO puede ser el primer dato que llegue
     * (ya en el aire: a 40 m ese punto pasaría a ser "0 m"). Se deduce del GPS: el barómetro marca
     * ahora (altura GPS sobre el despegue) metros. Sin GPS que lo diga, se sigue sin barómetro. */
    if (!isfinite(m->home_alt_baro_m) && e->baro_valido && isfinite(e->altura_baro_m) && fix &&
        isfinite(e->alt_gps_m) && isfinite(m->home_alt_gps_m)) {
        m->home_alt_baro_m = e->altura_baro_m - (e->alt_gps_m - m->home_alt_gps_m);
    }
    /* Altura sobre el despegue: barómetro (referido a su valor al armar) si hay; si no, el GPS. */
    float alt = NAN;
    if (e->baro_valido && isfinite(e->altura_baro_m) && isfinite(m->home_alt_baro_m)) {
        alt = e->altura_baro_m - m->home_alt_baro_m;
    } else if (fix && isfinite(e->alt_gps_m) && isfinite(m->home_alt_gps_m)) {
        alt = e->alt_gps_m - m->home_alt_gps_m;
    }
    m->altura_m = alt;
    if (!m->home_fijado || !fix) {
        /* Sin posición: solo la altura se puede vigilar (y el tiempo sin fix, arriba). */
        return (isfinite(alt) && alt > m->g.altura_max_m) ? GEOCERCA_ALTURA : GEOCERCA_OK;
    }
    m->distancia_m = geocerca_distancia_m(m->home.lat, m->home.lon, e->lat, e->lon);
    return geocerca_violada(&m->home, e->lat, e->lon, alt, m->g.radio_m, m->g.altura_max_m);
}
