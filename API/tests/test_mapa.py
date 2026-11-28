"""
Pruebas del mapa (contrato docs/mapa/contratos_mapa.md §2): /mapa/zonas, /mission_plans y el
montaje estático /mapas (Range -> 206 y CORS). Usan el conftest (mongomock, clave temporal).
"""
import math
import os
from datetime import datetime

import pytest

import main
from conftest import token_usuario
from Library import mapa_bm, segurity_bm
from Library.db_bm import siguiente_numero

origen_sitio = "http://127.0.0.1:5500"
home = {"latitude": 21.1619, "longitude": -86.8515}     # centro de Cancún del contrato


def auth(token):
    return {"Authorization": f"Bearer {token}"}


@pytest.fixture(scope="module")
def tokens(db):
    #rol_efectivo vuelve a leer el rol en la base: los usuarios tienen que existir.
    #Con password, como un usuario real (otras pruebas listan a todos los usuarios)
    clave = segurity_bm.encode_password("clave-mapa-123")
    for nombre, rol in (("mapa_rol3", "3"), ("mapa_rol4", "4")):
        db.user.update_one({"name": nombre}, {"$set": {"name": nombre, "role": rol, "type": "user", "password": clave,
                                                        "date": "2026-11-28T00:00:00Z"}}, upsert=True)
    return {"3": token_usuario(nombre="mapa_rol3", rol="3"), "4": token_usuario(nombre="mapa_rol4", rol="4")}


def desplazado(metros_norte=0.0, metros_este=0.0, altitude=None):
    """Punto a cierta distancia del home (aproximación local, suficiente para estas pruebas)."""
    punto = {"latitude": home["latitude"] + metros_norte / 111320,
             "longitude": home["longitude"] + metros_este / (111320 * math.cos(math.radians(home["latitude"])))}
    if altitude is not None:
        punto["altitude"] = altitude
    return punto


def plan_valido(**cambios):
    plan = {"nombre": "Av. Kabah seco", "home": dict(home),
            "coordinates_list": [desplazado(100, 0, 12), desplazado(0, 150, 12), desplazado(-200, -100)]}
    plan.update(cambios)
    return plan


def crear(cliente, token, plan):
    return cliente.post("/mission_plans", json=plan, headers=auth(token))


def errores_de(respuesta, campo):
    assert respuesta.status_code == 422, respuesta.text
    return [e for e in respuesta.json()["detail"] if e.get("campo") == campo]


# ---------------------------------------------------------------------------
# Planes de misión
# ---------------------------------------------------------------------------
def test_plan_dentro_de_la_geocerca_se_guarda(cliente, tokens):
    r = crear(cliente, tokens["4"], plan_valido(nombre="  Av. Kabah seco  "))
    assert r.status_code == 201, r.text
    plan = r.json()
    assert "_id" not in plan
    assert plan["nombre"] == "Av. Kabah seco"
    assert plan["creado_por"] == "mapa_rol4"
    assert isinstance(plan["number"], int) and plan["date"].endswith("+00:00")
    assert len(plan["coordinates_list"]) == 3
    #altitude es opcional: el tercer waypoint no la trae y no se inventa
    assert "altitude" not in plan["coordinates_list"][2]
    assert plan["coordinates_list"][0]["altitude"] == 12


def test_waypoint_fuera_de_la_geocerca(cliente, tokens):
    puntos = [desplazado(100), desplazado(200), desplazado(0, 300), desplazado(50), desplazado(8200)]
    r = crear(cliente, tokens["4"], plan_valido(coordinates_list=puntos))
    errores = errores_de(r, "distancia")
    assert [e["indice"] for e in errores] == [4]
    assert 8190 < errores[0]["valor"] < 8210
    assert "8000" in errores[0]["mensaje"] and "waypoint 5" in errores[0]["mensaje"]
    assert set(errores[0]) == {"indice", "campo", "mensaje", "valor"}


def test_altitude_mayor_a_122(cliente, tokens):
    puntos = [desplazado(100, 0, 12), desplazado(0, 100, 122.5), desplazado(-100, 0, 122)]
    errores = errores_de(crear(cliente, tokens["4"], plan_valido(coordinates_list=puntos)), "altitude")
    assert [e["indice"] for e in errores] == [1]
    assert errores[0]["valor"] == 122.5


@pytest.mark.parametrize("altitude", [0, -5])
def test_altitude_cero_o_negativa(cliente, tokens, altitude):
    puntos = [desplazado(100, 0, altitude), desplazado(0, 100, 12), desplazado(-100, 0, 12)]
    errores = errores_de(crear(cliente, tokens["4"], plan_valido(coordinates_list=puntos)), "altitude")
    assert [e["indice"] for e in errores] == [0]


def test_menos_de_3_waypoints(cliente, tokens):
    r = crear(cliente, tokens["4"], plan_valido(coordinates_list=[desplazado(10), desplazado(20)]))
    errores = errores_de(r, "cantidad")
    assert errores == [{"indice": None, "campo": "cantidad", "mensaje": errores[0]["mensaje"], "valor": 2}]


def test_mas_de_50_waypoints(cliente, tokens):
    puntos = [desplazado(i * 5) for i in range(51)]
    errores = errores_de(crear(cliente, tokens["4"], plan_valido(coordinates_list=puntos)), "cantidad")
    assert len(errores) == 1 and errores[0]["valor"] == 51 and errores[0]["indice"] is None
    #50 justos sí pasan
    assert crear(cliente, tokens["4"], plan_valido(coordinates_list=puntos[:50])).status_code == 201


@pytest.mark.parametrize("nombre", ["", "   ", "x" * 81])
def test_nombre_vacio_o_largo(cliente, tokens, nombre):
    errores = errores_de(crear(cliente, tokens["4"], plan_valido(nombre=nombre)), "nombre")
    assert len(errores) == 1 and errores[0]["indice"] is None


def test_coordenada_fuera_de_rango(cliente, tokens):
    puntos = [desplazado(100), {"latitude": 95, "longitude": -86.85}, desplazado(-100)]
    errores = errores_de(crear(cliente, tokens["4"], plan_valido(coordinates_list=puntos)), "coordenada")
    assert [e["indice"] for e in errores] == [1]
    r = crear(cliente, tokens["4"], plan_valido(home={"latitude": 21.16, "longitude": -190}))
    assert [e["indice"] for e in errores_de(r, "coordenada")] == [None]


def test_get_lista_uno_y_404(cliente, tokens):
    primero = crear(cliente, tokens["4"], plan_valido(nombre="plan A")).json()
    segundo = crear(cliente, tokens["4"], plan_valido(nombre="plan B")).json()
    #El rol 3 sí lee
    lista = cliente.get("/mission_plans", headers=auth(tokens["3"]))
    assert lista.status_code == 200
    numeros = [p["number"] for p in lista.json()]
    assert numeros == sorted(numeros, reverse=True)
    assert numeros[0] == segundo["number"] and primero["number"] in numeros
    assert all("_id" not in p for p in lista.json())
    assert len(cliente.get("/mission_plans?limit=1", headers=auth(tokens["3"])).json()) == 1
    assert cliente.get("/mission_plans?limit=0", headers=auth(tokens["3"])).status_code == 422
    uno = cliente.get(f"/mission_plans/{primero['number']}", headers=auth(tokens["3"]))
    assert uno.status_code == 200 and uno.json()["nombre"] == "plan A" and "_id" not in uno.json()
    assert cliente.get("/mission_plans/999999", headers=auth(tokens["3"])).status_code == 404


def test_delete_204_y_404(cliente, tokens):
    numero = crear(cliente, tokens["4"], plan_valido(nombre="para borrar")).json()["number"]
    r = cliente.delete(f"/mission_plans/{numero}", headers=auth(tokens["4"]))
    assert r.status_code == 204 and r.content == b""
    assert cliente.get(f"/mission_plans/{numero}", headers=auth(tokens["3"])).status_code == 404
    assert cliente.delete(f"/mission_plans/{numero}", headers=auth(tokens["4"])).status_code == 404
    #El número borrado no se reutiliza
    assert crear(cliente, tokens["4"], plan_valido()).json()["number"] > numero


def test_roles_de_mission_plans(cliente, tokens):
    numero = crear(cliente, tokens["4"], plan_valido(nombre="roles")).json()["number"]
    assert crear(cliente, tokens["3"], plan_valido()).status_code == 403
    assert cliente.delete(f"/mission_plans/{numero}", headers=auth(tokens["3"])).status_code == 403
    assert cliente.get(f"/mission_plans/{numero}", headers=auth(tokens["3"])).status_code == 200
    assert cliente.get("/mission_plans").status_code == 401
    assert cliente.post("/mission_plans", json=plan_valido()).status_code == 401
    assert cliente.delete(f"/mission_plans/{numero}").status_code == 401
    assert cliente.get("/mapa/zonas").status_code == 401
    assert cliente.get("/mapa/zonas", headers=auth(token_usuario(nombre="dani_mapa", rol="1"))).status_code in (401, 403)


def test_indice_unico_de_mission_plans():
    from Library import db_bm
    assert ("mission_plans", [("number", 1)], True) in db_bm.indices


# ---------------------------------------------------------------------------
# Geometría
# ---------------------------------------------------------------------------
def test_circulo_cerrado_de_17_posiciones():
    anillo = mapa_bm.circulo_geojson(21.16, -86.85, 40)["coordinates"][0]
    assert len(anillo) == 17
    assert anillo[0] == anillo[-1]
    assert len({tuple(p) for p in anillo}) == 16


def test_orden_lon_lat():
    assert mapa_bm.a_geojson(21.0, -86.0) == [-86.0, 21.0]
    geometria = mapa_bm.circulo_geojson(21.0, -86.0, 40)
    assert geometria["type"] == "Polygon"
    for lon, lat in geometria["coordinates"][0]:
        assert abs(lon - (-86.0)) < 0.01 and abs(lat - 21.0) < 0.01


@pytest.mark.parametrize("radio", [40, 457, 8000])
def test_radio_aproximado(radio):
    centro = {"latitude": 21.1619, "longitude": -86.8515}
    for lon, lat in mapa_bm.circulo_geojson(centro["latitude"], centro["longitude"], radio)["coordinates"][0]:
        distancia = mapa_bm.distancia_m(centro, {"latitude": lat, "longitude": lon})
        assert abs(distancia - radio) <= radio * 0.02


def test_distancia_haversine_conocida():
    #1 grado de latitud con R = 6 371 000 m = 111 194.9 m (mismo valor que debe dar mapa_samati.js)
    assert mapa_bm.distancia_m({"latitude": 0, "longitude": 0}, {"latitude": 1, "longitude": 0}) == pytest.approx(111194.93, abs=0.1)


# ---------------------------------------------------------------------------
# Zonas de alerta
# ---------------------------------------------------------------------------
@pytest.fixture
def alertas_prueba(db):
    """Alertas propias (números del contador, para no chocar con otras pruebas); se borran al final."""
    creadas = []

    def crear_alerta(**campos):
        alerta = {"number": siguiente_numero("alerts", db.alerts), "mission_number": 7, "machine": "sim_mapa",
                  "indice": 0, "latitud": 21.16, "longitud": -86.85, "profundidad_m": 0.34, "umbral_m": 0.2,
                  "foto": None, "estado": "pendiente", "date": datetime(2026, 11, 28, 15, 0, 0),
                  "atendida_por": None, "fecha_atencion": None}
        alerta.update(campos)
        db.alerts.insert_one(alerta)
        creadas.append(alerta["number"])
        return alerta["number"]

    yield crear_alerta
    db.alerts.delete_many({"number": {"$in": creadas}})


def zonas_por_alerta(cliente, token):
    r = cliente.get("/mapa/zonas", headers=auth(token))
    assert r.status_code == 200, r.text
    datos = r.json()
    assert datos["type"] == "FeatureCollection"
    return {f["properties"]["alerta"]: f for f in datos["features"]}


def test_zonas_solo_pendientes_con_coordenadas(cliente, tokens, alertas_prueba):
    pendiente = alertas_prueba(foto="alerta_x.jpg")
    atendida = alertas_prueba(estado="atendida")
    descartada = alertas_prueba(estado="descartada")
    sin_coordenadas = alertas_prueba(latitud=None)
    texto = alertas_prueba(longitud="-86.85")
    zonas = zonas_por_alerta(cliente, tokens["3"])
    assert pendiente in zonas
    assert not {atendida, descartada, sin_coordenadas, texto} & set(zonas)
    zona = zonas[pendiente]
    assert zona["type"] == "Feature" and zona["geometry"]["type"] == "Polygon"
    propiedades = zona["properties"]
    assert propiedades["alerta"] == pendiente and propiedades["profundidad_m"] == 0.34
    assert propiedades["umbral_m"] == 0.2 and propiedades["machine"] == "sim_mapa"
    assert propiedades["mission_number"] == 7 and propiedades["tiene_foto"] is True
    assert propiedades["latitude"] == 21.16 and propiedades["longitude"] == -86.85
    assert propiedades["date"] == "2026-11-28T15:00:00+00:00"
    assert propiedades["radio_m"] == mapa_bm.radio_zona_m
    #[lon, lat]: el primer valor de cada posición es la longitud (cerca de -86.85)
    assert all(abs(lon + 86.85) < 0.01 for lon, lat in zona["geometry"]["coordinates"][0])


def test_zona_desaparece_al_atenderla(cliente, tokens, alertas_prueba):
    numero = alertas_prueba()
    assert numero in zonas_por_alerta(cliente, tokens["3"])
    r = cliente.patch(f"/alerts/{numero}", json={"estado": "atendida"}, headers=auth(tokens["4"]))
    assert r.status_code == 200
    assert numero not in zonas_por_alerta(cliente, tokens["3"])


def test_radio_zona_configurable(cliente, tokens, alertas_prueba, monkeypatch):
    numero = alertas_prueba(latitud=21.0, longitud=-86.0)
    monkeypatch.setattr(mapa_bm, "radio_zona_m", 100)
    zona = zonas_por_alerta(cliente, tokens["3"])[numero]
    assert zona["properties"]["radio_m"] == 100
    centro = {"latitude": 21.0, "longitude": -86.0}
    for lon, lat in zona["geometry"]["coordinates"][0]:
        assert mapa_bm.distancia_m(centro, {"latitude": lat, "longitude": lon}) == pytest.approx(100, rel=0.02)


def test_radio_zona_desde_variable_de_entorno(monkeypatch):
    monkeypatch.setenv("MAPA_RADIO_ZONA_M", "25")
    assert mapa_bm.leer_radio_zona() == 25
    monkeypatch.setenv("MAPA_RADIO_ZONA_M", "abc")
    assert mapa_bm.leer_radio_zona() == 40
    monkeypatch.setenv("MAPA_RADIO_ZONA_M", "-3")
    assert mapa_bm.leer_radio_zona() == 40
    monkeypatch.delenv("MAPA_RADIO_ZONA_M")
    assert mapa_bm.leer_radio_zona() == 40


# ---------------------------------------------------------------------------
# /mapas estático (Range y CORS)
# ---------------------------------------------------------------------------
@pytest.fixture
def carpeta_mapas(tmp_path, monkeypatch):
    """Apunta el StaticFiles de /mapas a una carpeta temporal: no se toca sitio_web/mapas."""
    montaje = next(ruta for ruta in main.app.routes if getattr(ruta, "path", None) == "/mapas")
    archivos = montaje.app
    monkeypatch.setattr(archivos, "directory", tmp_path)
    monkeypatch.setattr(archivos, "all_directories", [tmp_path])
    monkeypatch.setattr(archivos, "config_checked", False)
    return tmp_path


def test_mapas_responde_range_206_con_cors(cliente, carpeta_mapas):
    contenido = bytes(range(256)) * 4
    (carpeta_mapas / "prueba_range.pmtiles").write_bytes(contenido)
    r = cliente.get("/mapas/prueba_range.pmtiles", headers={"Range": "bytes=0-9", "Origin": origen_sitio})
    assert r.status_code == 206
    assert r.content == contenido[:10] and len(r.content) == 10
    assert r.headers["content-range"] == f"bytes 0-9/{len(contenido)}"
    assert r.headers["access-control-allow-origin"] == origen_sitio
    #Sin token: son datos públicos de OSM
    completo = cliente.get("/mapas/prueba_range.pmtiles")
    assert completo.status_code == 200 and completo.content == contenido


def test_mapas_sin_carpeta_da_404(cliente, carpeta_mapas, monkeypatch):
    montaje = next(ruta for ruta in main.app.routes if getattr(ruta, "path", None) == "/mapas")
    falta = carpeta_mapas / "no_existe"
    monkeypatch.setattr(montaje.app, "directory", falta)
    monkeypatch.setattr(montaje.app, "all_directories", [falta])
    r = cliente.get("/mapas/samati.pmtiles", headers={"Origin": origen_sitio})
    assert r.status_code == 404
    assert r.headers["access-control-allow-origin"] == origen_sitio


def test_ruta_del_montaje():
    montaje = next(ruta for ruta in main.app.routes if getattr(ruta, "path", None) == "/mapas")
    esperado = os.path.join(str(main.Path(main.__file__).resolve().parent.parent), "sitio_web", "mapas")
    assert str(montaje.app.directory) == esperado


def test_nan_o_infinity_en_coordenadas_da_422_y_no_500(cliente, tokens):
    """Revisión fase 1 (M1): NaN/Infinity llegan como float no finito; el 422 debe poder serializarse."""
    cuerpo = '{"nombre": "nan", "home": {"latitude": NaN, "longitude": -86.85}, ' \
             '"coordinates_list": [{"latitude": Infinity, "longitude": -86.85}, ' \
             '{"latitude": 21.16, "longitude": -86.85}, {"latitude": 21.161, "longitude": -86.85}]}'
    r = cliente.post("/mission_plans", content=cuerpo,
                     headers={**auth(tokens["4"]), "Content-Type": "application/json"})
    assert r.status_code == 422, r.text
    assert all(not isinstance(e, dict) or e.get("valor") is None or e.get("campo") != "coordenada"
               or None in e["valor"] for e in r.json()["detail"])
