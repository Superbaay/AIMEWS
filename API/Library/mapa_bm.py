"""
Funciones del mapa: zonas de alerta en GeoJSON y validación de planes de misión
(contrato: docs/mapa/contratos_mapa.md §2).

GeoJSON siempre va en [lon, lat]. Las APIs del proyecto usan latitude/longitude con nombre; la
ÚNICA conversión en Python es a_geojson(). Las alertas guardan el centro como latitud/longitud
(ver Library/misiones_bm.py).

Distancia: haversine con R = 6 371 000 m, la misma fórmula que distancia_m() de
sitio_web/panel_control/mapa_samati.js, para que el panel y la API den el mismo resultado.
"""
import logging
import math
import os
from datetime import datetime, timezone

from Library.db_bm import db

log = logging.getLogger("samati.mapa")

radio_tierra_m = 6_371_000
metros_por_grado = 111_320          # metros por grado de latitud (aproximación local)

#Constantes del contrato §2
radio_zona_defecto_m = 40
geocerca_radio_m = 8000             # 8 km, decisión de Baay (28-nov-2026; antes 457 m de la NOM-107)
altura_max_m = 122                  # NOM-107
min_waypoints = 3                   # meta del Anexo
max_waypoints = 50                  # tope razonable para el dron (decisión del coordinador)
max_nombre = 80


def leer_radio_zona() -> float:
    """Radio de cada zona de alerta en metros: MAPA_RADIO_ZONA_M (API/.env) o 40.

    Es una suposición de diseño: el LiDAR mide un punto, no el área inundada.
    Un valor que no sea un número positivo se ignora (con aviso) y queda el de por defecto.
    """
    texto = os.environ.get("MAPA_RADIO_ZONA_M")
    if not texto:
        return radio_zona_defecto_m
    try:
        valor = float(texto)
    except ValueError:
        valor = float("nan")
    if not math.isfinite(valor) or valor <= 0:
        log.warning("MAPA_RADIO_ZONA_M=%r no es un número positivo: se usa %s m", texto, radio_zona_defecto_m)
        return radio_zona_defecto_m
    return valor


#Se lee una vez al importar; las pruebas pueden cambiar mapa_bm.radio_zona_m directamente
radio_zona_m = leer_radio_zona()


# ---------------------------------------------------------------------------
# Geometría
# ---------------------------------------------------------------------------
def a_geojson(latitude: float, longitude: float) -> list[float]:
    """Única conversión de latitude/longitude a una posición GeoJSON: [lon, lat]."""
    return [longitude, latitude]


def es_numero(valor) -> bool:
    #bool es subclase de int en Python: True no es una coordenada
    if isinstance(valor, int) and not isinstance(valor, bool):
        return abs(valor) < 2**63      # R10A-08: un entero gigante hacía OverflowError en math.isfinite
    return isinstance(valor, float) and math.isfinite(valor)


def coordenada_valida(latitude, longitude) -> bool:
    return es_numero(latitude) and es_numero(longitude) and -90 <= latitude <= 90 and -180 <= longitude <= 180


def distancia_m(a: dict, b: dict) -> float:
    """Distancia haversine en metros entre dos puntos {"latitude", "longitude"}."""
    lat1, lat2 = math.radians(a["latitude"]), math.radians(b["latitude"])
    dlat = lat2 - lat1
    dlon = math.radians(b["longitude"] - a["longitude"])
    h = math.sin(dlat / 2) ** 2 + math.cos(lat1) * math.cos(lat2) * math.sin(dlon / 2) ** 2
    return 2 * radio_tierra_m * math.asin(min(1.0, math.sqrt(h)))


def circulo_geojson(lat: float, lon: float, radio_m: float, lados: int = 16) -> dict:
    """Polígono GeoJSON que aproxima un círculo: anillo CERRADO de lados + 1 posiciones [lon, lat].

    Aproximación local de metros a grados: dlat = r/111320, dlon = r/(111320·cos(lat)).
    Sirve para radios pequeños (decenas o cientos de metros), que es el caso de las zonas.
    """
    grados_lat = radio_m / metros_por_grado
    grados_lon = radio_m / (metros_por_grado * math.cos(math.radians(lat)))
    anillo = []
    for k in range(lados):
        angulo = 2 * math.pi * k / lados        # 0 = norte, en sentido horario
        anillo.append(a_geojson(round(lat + grados_lat * math.cos(angulo), 7),
                                round(lon + grados_lon * math.sin(angulo), 7)))
    #GeoJSON pide que la última posición sea igual a la primera
    anillo.append(list(anillo[0]))
    return {"type": "Polygon", "coordinates": [anillo]}


def fecha_iso(valor):
    """datetime -> texto ISO 8601 con zona. pymongo devuelve las fechas sin zona (en UTC)."""
    if isinstance(valor, datetime):
        if valor.tzinfo is None:
            valor = valor.replace(tzinfo=timezone.utc)
        return valor.isoformat()
    return valor


# ---------------------------------------------------------------------------
# Zonas de alerta
# ---------------------------------------------------------------------------
def zonas_activas() -> dict:
    """FeatureCollection con una zona por alerta pendiente que tenga latitud/longitud numéricas.

    Bloquea (pymongo): se llama desde rutas def, que FastAPI corre en un hilo aparte.
    """
    filtro = {"estado": "pendiente",
              "latitud": {"$type": "number"}, "longitud": {"$type": "number"}}
    features = []
    for alerta in db.alerts.find(filtro, {"_id": 0}).sort("number", 1):
        lat, lon = alerta.get("latitud"), alerta.get("longitud")
        if not coordenada_valida(lat, lon):
            continue
        features.append({
            "type": "Feature",
            "geometry": circulo_geojson(lat, lon, radio_zona_m),
            "properties": {
                "alerta": alerta.get("number"),
                #valor_json: una alerta vieja con NaN no debe tumbar el mapa de todos (L2-01)
                "profundidad_m": valor_json(alerta.get("profundidad_m")),
                "umbral_m": valor_json(alerta.get("umbral_m")),
                "radio_m": radio_zona_m,
                "date": fecha_iso(alerta.get("date")),
                "machine": alerta.get("machine"),
                "mission_number": alerta.get("mission_number"),
                "tiene_foto": bool(alerta.get("foto")),
                "latitude": lat,
                "longitude": lon,
            },
        })
    return {"type": "FeatureCollection", "features": features}


# ---------------------------------------------------------------------------
# Validación de planes de misión (422 con la forma del contrato §2.2)
# ---------------------------------------------------------------------------
def valor_json(valor):
    """NaN e Infinity no existen en JSON estricto: si llegan en el cuerpo, la respuesta 422 no se podría
    serializar (500). Se cambian por None, también dentro de listas como [lat, lon]."""
    if isinstance(valor, float) and not math.isfinite(valor):
        return None
    if isinstance(valor, (list, tuple)):
        return [valor_json(v) for v in valor]
    return valor


def limpiar_json(valor):
    """Copia de valor sin NaN ni Infinity (pasan a None), recorriendo dicts y listas.

    Defensa en profundidad para lo que ya esté guardado de antes (L2-01): Starlette serializa con
    allow_nan=False, así que un solo NaN en un documento convertiría la respuesta en un 500.
    """
    if isinstance(valor, float):
        return valor if math.isfinite(valor) else None
    if isinstance(valor, dict):
        return {clave: limpiar_json(v) for clave, v in valor.items()}
    if isinstance(valor, (list, tuple)):
        return [limpiar_json(v) for v in valor]
    return valor


def error(indice, campo: str, mensaje: str, valor) -> dict:
    return {"indice": indice, "campo": campo, "mensaje": mensaje, "valor": valor_json(valor)}


def validar_nombre(nombre) -> list[dict]:
    """nombre: 1–80 caracteres tras quitar espacios."""
    limpio = nombre.strip() if isinstance(nombre, str) else ""
    if not 1 <= len(limpio) <= max_nombre:
        return [error(None, "nombre", f"El nombre debe tener de 1 a {max_nombre} caracteres", limpio)]
    return []


def validar_plan(home: dict, coordinates_list: list[dict]) -> list[dict]:
    """Errores de la geocerca, la altura, las coordenadas y la cantidad de waypoints ([] = plan válido).

    home y cada waypoint son dicts {"latitude", "longitude"} (los waypoints con "altitude" opcional).
    indice = posición 0-based en coordinates_list, o None si el error es del plan entero.
    """
    errores = []
    cantidad = len(coordinates_list)
    if cantidad < min_waypoints:
        errores.append(error(None, "cantidad", f"El plan necesita al menos {min_waypoints} waypoints (tiene {cantidad})", cantidad))
    elif cantidad > max_waypoints:
        errores.append(error(None, "cantidad", f"El plan admite como máximo {max_waypoints} waypoints (tiene {cantidad})", cantidad))

    home_valido = coordenada_valida(home.get("latitude"), home.get("longitude"))
    if not home_valido:
        errores.append(error(None, "coordenada", "El home tiene una coordenada fuera de rango",
                             [home.get("latitude"), home.get("longitude")]))

    for indice, punto in enumerate(coordinates_list):
        lat, lon = punto.get("latitude"), punto.get("longitude")
        if not coordenada_valida(lat, lon):
            errores.append(error(indice, "coordenada",
                                 f"El waypoint {indice + 1} tiene una coordenada fuera de rango", [lat, lon]))
        elif home_valido:
            distancia = distancia_m(home, punto)
            if distancia > geocerca_radio_m:
                errores.append(error(indice, "distancia",
                                     f"El waypoint {indice + 1} está a {distancia:.0f} m del home (máx. {geocerca_radio_m} m)",
                                     round(distancia, 1)))
        altitude = punto.get("altitude")
        if altitude is not None and not (es_numero(altitude) and 0 < altitude <= altura_max_m):
            errores.append(error(indice, "altitude",
                                 f"El waypoint {indice + 1} tiene altitude {altitude} m (debe ser > 0 y ≤ {altura_max_m} m)",
                                 altitude if es_numero(altitude) else None))
    return errores
