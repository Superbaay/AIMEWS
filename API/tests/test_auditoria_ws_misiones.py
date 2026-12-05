"""
Pruebas de la corrección de la auditoría R1, lote L2 (WebSocket del dron y del panel, misiones,
alertas, mapa, telemetría y geocerca). Cada prueba falla con el código de antes de la corrección
(ver scratchpad/l2tests/test_l2.py del auditor, en el que se basan) y pasa con el de ahora.

Contrato de iniciar_mision con geocerca: docs/mapa/contratos_mapa.md, "Geocerca en iniciar_mision".
"""
import asyncio
import json
import time

import pytest
from starlette.websockets import WebSocketDisconnect

from conftest import nombre_maquina, nombre_maquina_2, nombre_panel, token_usuario
from Library import db_bm, escritor_bm, mapa_bm, misiones_bm
from Library.escritor_bm import escritor_global
from Routers_BM import camera_rt, drone_ws_rt
from test_drone_ws import (conectar_dron, conectar_panel, esperar, home_ejemplo, preparar_plan,
                           recibir_hasta, telemetria_con_fix, waypoints_ejemplo)


def auth(token=None):
    return {"Authorization": f"Bearer {token or token_usuario()}"}


def pedir(panel, accion, machine=nombre_maquina, **campos) -> str:
    panel.send_json({"tipo": "comando", "action": accion, "machine": machine, **campos})
    return recibir_hasta(panel, "comando")["api_response"]["message"]


def vaciar_escritor(cliente):
    cliente.portal.call(escritor_global.vaciar_todo)


def estricto(texto):
    def no(constante):
        raise ValueError("JSON no estándar: " + constante)
    return json.loads(texto, parse_constant=no)


@pytest.fixture(autouse=True)
def contadores_del_escritor():
    """Las pruebas de límites pueden sumar descartes: no deben ensuciar test_escritor_sin_errores."""
    nombres = ("descartados", "errores", "descartados_telemetria")
    antes = {nombre: getattr(escritor_global, nombre, 0) for nombre in nombres}
    yield
    for nombre, valor in antes.items():
        setattr(escritor_global, nombre, valor)


@pytest.fixture
def mision_en_curso(cliente, db, token_maquina):
    """iniciar(dron, panel, tipo) manda un plan válido y devuelve el mission_number.
    Antes cierra las misiones abiertas que dejaron otras pruebas (los eventos sin mission_number
    irían a ellas, que es lo correcto pero no lo que se prueba aquí)."""
    db.missions.update_many({"machine": nombre_maquina, "estado": {"$in": list(misiones_bm.estados_activos)}},
                            {"$set": {"estado": "terminada"}})

    def iniciar(dron, panel, tipo="seco"):
        plan = preparar_plan(cliente, dron)
        assert pedir(panel, "iniciar_mision", mision={"plan_number": plan, "tipo": tipo}) == "Enviado a 1 dron(es)"
        comando = recibir_hasta(dron, "comando")
        return comando["mision"]["mission_number"]
    return iniciar


# ---------------------------------------------------------------------------
# L2-01  NaN / Infinity
# ---------------------------------------------------------------------------
def test_L2_01a_nan_en_telemetria_no_rompe_sensor_data(cliente, db, token_maquina):
    filtro = {"machine_name": nombre_maquina, "fuente": "ws", "marca_l2_01": True}
    with conectar_dron(cliente, token_maquina) as dron:
        fin = time.monotonic() + 5
        while db.machine_telemetry_data.count_documents(filtro) == 0:
            assert time.monotonic() < fin
            dron.send_text('{"tipo": "telemetria", "datos": {"lidar_distance": {"distance": NaN},'
                           ' "barometer": {"altitude": Infinity, "pressure": 1e400}, "marca_l2_01": true}}')
            time.sleep(0.05)
            vaciar_escritor(cliente)
    guardado = db.machine_telemetry_data.find_one(filtro)
    assert guardado["lidar_distance"]["distance"] is None and guardado["barometer"]["pressure"] is None
    r = cliente.get("/machine_telemetry_rt/sensor_data", params={"machine_name": nombre_maquina, "limit": 5},
                    headers=auth())
    assert r.status_code == 200


def test_L2_01b_nan_en_alerta_no_rompe_el_mapa(cliente, db, token_maquina):
    with conectar_dron(cliente, token_maquina) as dron:
        dron.send_text('{"tipo": "mision", "evento": "alerta", "mision": "inundado", "indice": 1, '
                       '"latitud": 19.401, "longitud": -99.1, "profundidad_m": NaN, "umbral_m": -Infinity}')
        esperar(lambda: db.alerts.find_one({"latitud": 19.401}) is not None)
    #Defensa en profundidad: una alerta vieja guardada con NaN (antes de la corrección)
    db.alerts.insert_one({"number": 990001, "estado": "pendiente", "latitud": 19.402, "longitud": -99.1,
                          "profundidad_m": float("nan"), "umbral_m": float("inf")})
    try:
        assert db.alerts.find_one({"latitud": 19.401})["profundidad_m"] is None
        r = cliente.get("/mapa/zonas", headers=auth())
        assert r.status_code == 200
        props = [f["properties"] for f in r.json()["features"] if f["properties"]["latitude"] in (19.401, 19.402)]
        assert len(props) == 2 and all(p["profundidad_m"] is None for p in props)
        assert cliente.get("/alerts", headers=auth()).status_code == 200
    finally:
        db.alerts.update_many({"latitud": {"$in": [19.401, 19.402]}}, {"$set": {"estado": "descartada"}})


def test_L2_01c_el_panel_recibe_json_estandar(cliente, token_maquina, token_panel):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_text('{"tipo": "autoprueba", "resultado": {"lidar": NaN, "baro": -Infinity}}')
        for _ in range(40):
            texto = panel.receive_text()
            if '"autoprueba"' in texto:
                assert estricto(texto)["resultado"] == {"lidar": None, "baro": None}
                return
        pytest.fail("no llegó la autoprueba")


def test_L2_01d_single_writer_no_manda_nan():
    assert drone_ws_rt.ws_bm.dumps_strict({"x": float("nan")}) is None
    enviados = []

    class socket_falso:
        async def send_text(self, texto):
            enviados.append(texto)
    escritor = drone_ws_rt.ws_bm.single_writer(socket_falso(), "p")
    asyncio.run(escritor.flush([{"a": float("inf")}, {"a": 1}]))
    assert enviados == ['{"a": 1}'] and escritor.dropped == 1


def test_L2_01e_nan_por_http_da_422(cliente, token_maquina):
    assert cliente.post("/machine_telemetry_rt/mision", json={"name": "legacy_l2_01"},
                        headers=auth(token_maquina)).status_code == 200
    r = cliente.post("/machine_telemetry_rt/mision_new_cordenates", params={"name": "legacy_l2_01"},
                     content='{"latitude": NaN, "longitude": 1e400}',
                     headers={**auth(token_maquina), "Content-Type": "application/json"})
    assert r.status_code == 422


# ---------------------------------------------------------------------------
# L2-02  iniciar_mision con geocerca (P1)
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("campos", [
    {"mision": {"tipo": "seco", "coordinates_list": [{"latitude": 19.43, "longitude": -99.13},
                                                     {"latitude": 25.0, "longitude": -105.0},
                                                     {"latitude": 19.44, "longitude": -99.13}]}},
    {"mision": {"tipo": "seco", "coordinates_list": [{"latitude": 19.43, "longitude": -99.13, "altitude": 5000}] * 3}},
    {"mision": {"tipo": "seco", "coordinates_list": []}},
    {"mision": {"tipo": "seco"}},
    {"mision": {"demostracion": True, "coordinates_list": []}},
    {"mision": {"plan_number": 0}},
    {"mision": {"plan_number": "1"}},
    {"mision": {"plan_number": 1, "demostracion": True}},
    {"mision": {"plan_number": 1, "tipo": "mojado"}},
    {},
])
def test_L2_02_iniciar_mision_sin_plan_valido(cliente, token_maquina, token_panel, campos):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        assert pedir(panel, "iniciar_mision", **campos).startswith("Invalid fields"), campos
        assert pedir(panel, "armar") == "Enviado a 1 dron(es)"
        assert dron.receive_json()["action"] == "armar"      # lo inválido no llegó


def test_L2_02b_plan_inexistente_o_invalido_en_la_base(cliente, db, token_maquina, token_panel):
    numero = db_bm.siguiente_numero("mission_plans", db.mission_plans)
    #Un plan que no pasa la geocerca (alguien lo escribió directo en Mongo o cambió la constante)
    db.mission_plans.insert_one({"number": numero, "nombre": "malo", "home": home_ejemplo,
                                 "coordinates_list": [{"latitude": 21.16, "longitude": -86.85},
                                                      {"latitude": 21.40, "longitude": -86.85},
                                                      {"latitude": 21.16, "longitude": -86.86, "altitude": 500}]})
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_json(telemetria_con_fix())
        esperar(lambda: drone_ws_rt.manager.drones[nombre_maquina].last_telemetry is not None)
        assert pedir(panel, "iniciar_mision", mision={"plan_number": 10 ** 9}) == \
            "Invalid fields: mission plan 1000000000 not found"
        respuesta = pedir(panel, "iniciar_mision", mision={"plan_number": numero})
        assert respuesta.startswith(f"Invalid fields: mission plan {numero} is not valid: ") and "(+1 more)" in respuesta


@pytest.mark.parametrize("caso, motivo", [
    ("sin_telemetria", "no recent telemetry"),
    ("telemetria_vieja", "no recent telemetry"),
    ("sin_fix", "has no GPS fix"),
    ("lejos", "m from the plan home (max 8000 m)"),
])
def test_L2_02c_posicion_del_dron(cliente, token_maquina, token_panel, caso, motivo):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        plan = preparar_plan(cliente, dron)
        conexion = drone_ws_rt.manager.drones[nombre_maquina]
        if caso == "sin_telemetria":
            conexion.last_telemetry = conexion.last_telemetry_t = None
        elif caso == "telemetria_vieja":
            conexion.last_telemetry_t -= drone_ws_rt.telemetry_max_age_s + 1
        else:
            antes = conexion.last_telemetry
            dron.send_json(telemetria_con_fix(fix=False) if caso == "sin_fix"
                           else telemetria_con_fix(latitude=21.30))      # ~15.6 km al norte
            esperar(lambda: conexion.last_telemetry is not antes)
        respuesta = pedir(panel, "iniciar_mision", mision={"plan_number": plan})
        assert respuesta.startswith("Invalid fields: ") and motivo in respuesta, respuesta


def test_L2_02d_mision_valida_lleva_el_plan_guardado(cliente, db, token_maquina, token_panel):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        plan = preparar_plan(cliente, dron, posicion={"latitude": 21.17, "longitude": -86.85})   # ~1.1 km
        #"accion" (sinónimo) y tipo_mision junto a mision; los waypoints del cliente se ignoran
        panel.send_json({"tipo": "comando", "accion": "iniciar_mision", "machine": nombre_maquina,
                         "tipo_mision": "inundado",
                         "mision": {"plan_number": plan, "coordinates_list": [{"latitude": 0, "longitude": 0}]}})
        assert recibir_hasta(panel, "comando")["api_response"]["message"] == "Enviado a 1 dron(es)"
        mision = recibir_hasta(dron, "comando")["mision"]
    assert mision["coordinates_list"] == waypoints_ejemplo and mision["home"] == home_ejemplo
    assert mision["tipo"] == "inundado" and mision["plan_number"] == plan
    assert (mision["geocerca_m"], mision["altura_max_m"]) == (mapa_bm.geocerca_radio_m, mapa_bm.altura_max_m)
    guardada = db.missions.find_one({"number": mision["mission_number"]})
    assert guardada["estado"] == "enviada" and guardada["plan_number"] == plan
    assert guardada["waypoints"] == waypoints_ejemplo and guardada["creada_por"] == nombre_panel


# ---------------------------------------------------------------------------
# L2-03  máquina de estados idempotente
# ---------------------------------------------------------------------------
def test_L2_03a_fin_repetido_no_crea_mision(cliente, db, token_maquina, token_panel, mision_en_curso):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        numero = mision_en_curso(dron, panel)
        dron.send_json({"tipo": "mision", "evento": "fin", "mision": "seco", "mission_number": numero})
        dron.send_json({"tipo": "mision", "evento": "fin", "mision": "seco"})       # reenvío tras reconexión
        dron.send_json({"tipo": "mision", "evento": "abortada", "mision": "seco"})  # tardío
        esperar(lambda: db.missions.find_one({"number": numero})["estado"] == "terminada")
        time.sleep(0.2)
        vaciar_escritor(cliente)
    assert db.missions.find_one({"machine": nombre_maquina}, sort=[("number", -1)])["number"] == numero
    assert db.missions.find_one({"number": numero})["estado"] == "terminada"


def test_L2_03b_rechazo_no_desvincula_la_mision_en_curso(cliente, db, token_maquina, token_panel, mision_en_curso):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        primera = mision_en_curso(dron, panel)
        dron.send_json({"tipo": "mision", "evento": "waypoint", "indice": 0, "total": 3})
        esperar(lambda: db.missions.find_one({"number": primera})["estado"] == "en_curso")
        segunda = mision_en_curso(dron, panel)                         # segundo envío por error
        assert db.missions.find_one({"number": primera})["estado"] == "en_curso"
        dron.send_json({"tipo": "mision", "evento": "rechazada", "motivo": "ocupado"})
        dron.send_json({"tipo": "mision", "evento": "medicion", "mision": "seco", "indice": 1, "valida": True})
        esperar(lambda: db.readings.find_one({"mission_number": primera, "indice": 1}) is not None)
    assert db.missions.find_one({"number": segunda})["estado"] == "rechazada"
    assert db.missions.find_one({"number": primera})["estado"] == "en_curso"


def test_L2_03c_mission_number_del_evento_manda(cliente, db, token_maquina, token_panel, mision_en_curso):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        primera = mision_en_curso(dron, panel)
        segunda = mision_en_curso(dron, panel)
        dron.send_json({"tipo": "mision", "evento": "iniciada", "mission_number": segunda})
        dron.send_json({"tipo": "mision", "evento": "medicion", "indice": 0, "mission_number": segunda})
        esperar(lambda: db.readings.find_one({"mission_number": segunda}) is not None)
    assert db.missions.find_one({"number": segunda})["estado"] == "en_curso"
    assert db.missions.find_one({"number": primera})["estado"] == "interrumpida"


def test_L2_03d_medicion_tardia_va_a_la_mision_recien_cerrada(cliente, db, token_maquina, token_panel, mision_en_curso):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        numero = mision_en_curso(dron, panel)
        dron.send_json({"tipo": "mision", "evento": "fin"})
        dron.send_json({"tipo": "mision", "evento": "medicion", "indice": 2, "valida": False})
        esperar(lambda: db.readings.find_one({"mission_number": numero, "indice": 2}) is not None)
    assert db.missions.find_one({"machine": nombre_maquina}, sort=[("number", -1)])["number"] == numero
    assert db.missions.find_one({"number": numero})["estado"] == "terminada"


def test_L2_03e_comando_que_no_llega_queda_no_entregada(db):
    mision = misiones_bm.crear_mision(nombre_maquina, {"tipo": "seco"}, nombre_panel)
    misiones_bm.marcar_no_entregada(mision["number"])
    assert db.missions.find_one({"number": mision["number"]})["estado"] == "no_entregada"


# ---------------------------------------------------------------------------
# L2-04  eventos del dron validados antes de Mongo
# ---------------------------------------------------------------------------
def test_L2_04a_comparacion_con_resultados_raros(cliente, db, token_maquina, token_panel, mision_en_curso):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        numero = mision_en_curso(dron, panel, tipo="inundado")
        dron.send_json({"tipo": "mision", "evento": "medicion", "indice": 0, "valida": True,
                        "nivel_superficie_m": "1.2", "mensaje": "x" * 5000})
        dron.send_json({"tipo": "mision", "evento": "fin", "resultados": [1, "x", {"indice": 0, "profundidad_m": "a"}]})
        esperar(lambda: db.missions.find_one({"number": numero})["estado"] == "terminada")
        vaciar_escritor(cliente)
    lectura = db.readings.find_one({"mission_number": numero})
    assert "nivel_superficie_m" not in lectura and len(lectura["mensaje"]) == misiones_bm.max_texto
    assert db.missions.find_one({"number": numero})["resultados"] == [{"indice": 0}]
    #Un documento viejo con resultados raros tampoco da 500
    db.missions.update_one({"number": numero}, {"$set": {"resultados": [1, "x"], "referencia_number": "y"}})
    r = cliente.get(f"/missions/{numero}/comparacion", headers=auth())
    assert r.status_code == 200 and r.json()["filas"][0]["profundidad_m"] is None


def test_L2_04b_tipo_de_mision_raro_se_descarta(db):
    db.missions.update_many({"machine": nombre_maquina_2}, {"$set": {"estado": "terminada", "fin": None}})
    antes = db.missions.count_documents({"machine": nombre_maquina_2})
    assert misiones_bm.registrar_evento(nombre_maquina_2, {"evento": "medicion", "mision": {"$gt": ""}, "indice": 0}) is None
    assert misiones_bm.registrar_evento(nombre_maquina_2, {"evento": "alerta", "indice": True}) is None
    assert misiones_bm.registrar_evento(nombre_maquina_2, {"evento": "medicion", "indice": 10 ** 30}) is None
    assert db.missions.count_documents({"machine": nombre_maquina_2}) == antes
    assert db.missions.count_documents({"tipo": {"$nin": ["seco", "inundado", None]}}) == 0


# ---------------------------------------------------------------------------
# L2-05  foto solo de la cámara de ese dron
# ---------------------------------------------------------------------------
def test_L2_05_foto_de_otra_camara(monkeypatch):
    canal = camera_rt.camera_channel("dron_ajeno_cam")
    canal.source, canal.last_frame = object(), b"\xff\xd8ajeno"
    monkeypatch.setitem(camera_rt.channels, "dron_ajeno_cam", canal)
    assert drone_ws_rt.alert_photo(nombre_maquina) is None
    propia = camera_rt.camera_channel(f"{nombre_maquina}_cam")
    propia.source, propia.last_frame = object(), b"\xff\xd8propia"
    monkeypatch.setitem(camera_rt.channels, f"{nombre_maquina}_cam", propia)
    assert drone_ws_rt.alert_photo(nombre_maquina) == b"\xff\xd8propia"


# ---------------------------------------------------------------------------
# L2-06  limit con tope
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("ruta, limite", [
    ("/machine_telemetry_rt/sensor_data", 0), ("/machine_telemetry_rt/sensor_data", -1),
    ("/machine_telemetry_rt/sensor_data", 5001), ("/machine_telemetry_rt/tests", 0),
    ("/machine_telemetry_rt/mision_list", 0),
])
def test_L2_06_limit_fuera_de_rango_da_422(cliente, ruta, limite):
    assert cliente.get(ruta, params={"limit": limite}, headers=auth()).status_code == 422


def test_L2_06b_limit_respeta_el_tope(cliente, db):
    db.machine_telemetry_data.insert_many([{"machine_name": "relleno_l2", "date": i} for i in range(30)])
    try:
        r = cliente.get("/machine_telemetry_rt/sensor_data", params={"machine_name": "relleno_l2", "limit": 7},
                        headers=auth())
        assert len(r.json()["data"]) == 7
    finally:
        db.machine_telemetry_data.delete_many({"machine_name": "relleno_l2"})


# ---------------------------------------------------------------------------
# L2-07  ritmo de eventos y alertas por dron
# ---------------------------------------------------------------------------
def test_L2_07_rafaga_de_alertas_limitada(cliente, db, token_maquina, monkeypatch):
    canal = camera_rt.camera_channel(nombre_maquina)
    canal.source, canal.last_frame = object(), b"\xff\xd8" + b"0" * 20000
    monkeypatch.setitem(camera_rt.channels, nombre_maquina, canal)
    antes_alertas = db.alerts.count_documents({})
    antes_fotos = len(list(misiones_bm.carpeta_fotos.glob("alerta_*.jpg")))
    with conectar_dron(cliente, token_maquina) as dron:
        for i in range(300):
            dron.send_json({"tipo": "mision", "evento": "alerta", "indice": i % misiones_bm.max_indice})
        esperar(lambda: drone_ws_rt.manager.drones[nombre_maquina].dropped >= 300 - drone_ws_rt.mission_event_burst)
        descartados = drone_ws_rt.manager.drones[nombre_maquina].dropped
    vaciar_escritor(cliente)
    nuevas = db.alerts.count_documents({}) - antes_alertas
    fotos = len(list(misiones_bm.carpeta_fotos.glob("alerta_*.jpg"))) - antes_fotos
    #Ráfaga legítima: una alerta por waypoint al terminar la misión (alert_burst = max_waypoints)
    assert nuevas <= drone_ws_rt.alert_burst + 2 and fotos <= nuevas
    assert descartados >= 300 - drone_ws_rt.alert_burst - 2


def test_L2_07b_alerta_repetida_no_duplica(db):
    db.missions.update_many({"machine": "dron_dup"}, {"$set": {"estado": "terminada"}})
    evento = {"evento": "alerta", "mision": "inundado", "indice": 4, "profundidad_m": 0.4}
    primera = misiones_bm.registrar_evento("dron_dup", dict(evento))
    assert primera is not None
    assert misiones_bm.registrar_evento("dron_dup", dict(evento)) is None
    assert db.alerts.count_documents({"mission_number": primera["mission_number"], "indice": 4}) == 1


def test_L2_07c_fotos_pendientes_con_tope(monkeypatch):
    nuevo = escritor_bm.escritor()
    monkeypatch.setattr(escritor_bm, "max_bytes_pendientes", 100)
    assert nuevo.encolar(print, peso=60) and not nuevo.encolar(print, peso=60)
    assert nuevo.descartados == 1 and nuevo.bytes_pendientes == 60


# ---------------------------------------------------------------------------
# L2-08  segunda conexión del mismo dron
# ---------------------------------------------------------------------------
def test_L2_08_segunda_conexion_no_expulsa_al_vivo(cliente, token_maquina, token_panel):
    with conectar_dron(cliente, token_maquina, acciones=None) as real, \
            conectar_panel(cliente, token_panel) as panel:
        vigente = drone_ws_rt.manager.drones[nombre_maquina]
        with cliente.websocket_connect("/ws/machine") as intruso:
            intruso.send_json({"token": token_maquina})
            assert intruso.receive_json() == {"tipo": "error", "message": "Already connected"}
            with pytest.raises(WebSocketDisconnect) as cierre:
                intruso.receive_json()
            assert cierre.value.code == 1008
        assert drone_ws_rt.manager.drones[nombre_maquina] is vigente
        assert "segunda conexión" in recibir_hasta(panel, "error")["detalle"]
        assert pedir(panel, "cero_altura") == "Enviado a 1 dron(es)"
        assert real.receive_json()["action"] == "cero_altura"


def test_L2_08b_acciones_inventadas_no_cuentan(cliente, token_maquina):
    with conectar_dron(cliente, token_maquina, acciones=None) as dron:
        dron.send_json({"tipo": "estado_dron", "acciones": ["armar", "autodestruccion", "ota"]})
        esperar(lambda: drone_ws_rt.manager.drones[nombre_maquina].actions == frozenset({"armar", "ota"}))


# ---------------------------------------------------------------------------
# L2-09  envío con timeout
# ---------------------------------------------------------------------------
def test_L2_09_dron_colgado_no_bloquea_al_panel(monkeypatch):
    monkeypatch.setattr(drone_ws_rt, "send_timeout_s", 0.3)

    class socket_colgado:
        async def send_text(self, texto):
            await asyncio.sleep(3600)

    async def caso():
        conexion = drone_ws_rt.drone_conn(socket_colgado(), "colgado")
        conexion.actions = frozenset(drone_ws_rt.drone_actions)
        drone_ws_rt.manager.drones["colgado"] = conexion
        try:
            usuario = {"name": nombre_panel, "role": "O5-1", "type": "user"}
            inicio = time.monotonic()
            respuesta = await asyncio.wait_for(drone_ws_rt.panel_command(usuario, {"machine": "colgado"}, "aterrizar"), 3)
            return respuesta, time.monotonic() - inicio, "colgado" in drone_ws_rt.manager.drones
        finally:
            drone_ws_rt.manager.drones.pop("colgado", None)
    respuesta, tardo, sigue = asyncio.run(caso())
    assert respuesta == "Ningún dron conectado" and tardo < 2 and not sigue


# ---------------------------------------------------------------------------
# L2-10  telemetría con esquema
# ---------------------------------------------------------------------------
def test_L2_10_telemetria_sin_id_ni_basura(cliente, db, token_maquina):
    filtro = {"machine_name": nombre_maquina, "marca_l2_10": 1}
    with conectar_dron(cliente, token_maquina) as dron:
        fin = time.monotonic() + 5
        while db.machine_telemetry_data.count_documents(filtro) == 0:
            assert time.monotonic() < fin
            dron.send_json({"tipo": "telemetria", "datos": {
                "_id": "fijo", "cualquier": "x" * 6000, "$set": 1, "a.b": 2, "machine_name": "otro",
                "marca_l2_10": 1, "gps": {"latitude": 1.5, "fix": True, "profundo": {"x": {"y": {"z": 1}}}}}})
            time.sleep(0.05)
            vaciar_escritor(cliente)
    guardado = db.machine_telemetry_data.find_one(filtro)
    assert guardado["_id"] != "fijo" and guardado["machine_name"] == nombre_maquina
    assert not {"cualquier", "$set", "a.b"} & set(guardado)
    #telemetry_max_depth = 3: datos > gps > profundo; lo que esté más hondo se quita
    assert guardado["gps"] == {"latitude": 1.5, "fix": True, "profundo": {}}


# ---------------------------------------------------------------------------
# L2-11  rutas legacy: cada máquina lo suyo
# ---------------------------------------------------------------------------
def test_L2_11_tests_de_otra_maquina(cliente, token_maquina, token_maquina_2):
    cuerpo = {k: True for k in ("microcontroller", "acelerometer_gyroscope", "magnetometer", "barometer",
                                "gps", "lidar_distance", "servo_motor", "camera", "esc_motor")}
    assert cliente.post("/machine_telemetry_rt/test", json=cuerpo, headers=auth(token_maquina_2)).status_code == 200
    assert cliente.post("/machine_telemetry_rt/test", json=cuerpo, headers=auth(token_maquina)).status_code == 200
    datos = cliente.get("/machine_telemetry_rt/tests", headers=auth(token_maquina)).json()["data"]
    assert datos and {d.get("name") for d in datos} == {nombre_maquina}


def test_L2_11b_mision_legacy_de_otra_maquina(cliente, token_maquina, token_maquina_2):
    assert cliente.post("/machine_telemetry_rt/mision", json={"name": "legacy_l2_11"},
                        headers=auth(token_maquina)).status_code == 200
    punto = {"latitude": 21.1, "longitude": -86.8}
    ajena = cliente.post("/machine_telemetry_rt/mision_new_cordenates", params={"name": "legacy_l2_11"},
                         json=punto, headers=auth(token_maquina_2))
    assert ajena.status_code == 404
    assert cliente.get("/machine_telemetry_rt/mision_coordinates", params={"name": "legacy_l2_11"},
                       headers=auth(token_maquina_2)).status_code == 404
    assert "legacy_l2_11" not in cliente.get("/machine_telemetry_rt/mision_list", headers=auth(token_maquina_2)).json()["missions"]
    propia = cliente.post("/machine_telemetry_rt/mision_new_cordenates", params={"name": "legacy_l2_11"},
                          json=punto, headers=auth(token_maquina))
    assert propia.status_code == 200 and propia.json()["coordinates"] == [{**punto, "altitude": None}]


# ---------------------------------------------------------------------------
# L2-12  la misión cabe en lo que lee el firmware
# ---------------------------------------------------------------------------
def test_L2_12_mision_mas_grande_que_el_firmware(cliente, token_maquina, token_panel):
    puntos = [{"latitude": 21.16 + i * 0.0001234, "longitude": -86.85 - i * 0.0001234, "altitude": 12.5}
              for i in range(20)]
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        plan = preparar_plan(cliente, dron, puntos=puntos)
        respuesta = pedir(panel, "iniciar_mision", mision={"plan_number": plan})
        assert respuesta.startswith("Invalid fields: mission too large for") and "> 1024 B" in respuesta
        #Un firmware que declara leer 4096 B sí la recibe
        dron.send_json({"tipo": "estado_dron", "acciones": sorted(drone_ws_rt.drone_actions), "max_mensaje": 4096})
        esperar(lambda: drone_ws_rt.manager.drones[nombre_maquina].max_message == 4096)
        dron.send_json(telemetria_con_fix())
        assert pedir(panel, "iniciar_mision", mision={"plan_number": plan}) == "Enviado a 1 dron(es)"
        texto = dron.receive_text()
        while '"iniciar_mision"' not in texto:
            texto = dron.receive_text()
        assert 1024 < len(texto.encode()) <= 4096


# ---------------------------------------------------------------------------
# L2-13  escritor: descartes contados y apagado acotado
# ---------------------------------------------------------------------------
def test_L2_13a_telemetria_descartada_se_cuenta(monkeypatch):
    nuevo = escritor_bm.escritor()
    nuevo.telemetria = escritor_bm.deque(maxlen=3)
    for i in range(5):
        nuevo.telemetria_recibida(f"dron_{i}", {"x": i})
    assert nuevo.descartados_telemetria == 2 and nuevo.estado()["descartados_telemetria"] == 2


def test_L2_13b_vuelta_acotada_y_apagado_con_mongo_caido(monkeypatch):
    nuevo = escritor_bm.escritor()
    hechos = []
    for i in range(5):
        nuevo.encolar(hechos.append, i)
    asyncio.run(nuevo.vaciar_trabajos(2))
    assert hechos == [0, 1] and len(nuevo.trabajos) == 3
    monkeypatch.setattr(db_bm, "mongo_responde", lambda: False)
    inicio = time.monotonic()
    asyncio.run(nuevo.detener())
    assert time.monotonic() - inicio < 1 and hechos == [0, 1]
    assert nuevo.descartados == 3 and not nuevo.trabajos


# ---------------------------------------------------------------------------
# Integración con B1a: token_version (auditoría L1-06 / L1-08) en los WebSockets
# ---------------------------------------------------------------------------
from conftest import pedir_token_maquina   # noqa: E402


def crear_piloto(db, nombre, rol="O5-1", version=5):
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "password": "x",
                        "date": "2026-12-04", "token_version": version})
    return token_usuario_tv(nombre=nombre, rol=rol, version=version)


def token_usuario_tv(nombre, rol, version):
    from types import SimpleNamespace
    from Library import security_bm
    return security_bm.create_token(SimpleNamespace(name=nombre, role=rol, type="user", token_version=version))


def cierre_al_conectar(cliente, token):
    with cliente.websocket_connect("/ws") as ws:
        ws.receive_json(), ws.receive_json()
        ws.send_json({"token": token})
        assert ws.receive_json() == {"message": "Unauthorized"}
        with pytest.raises(WebSocketDisconnect) as cierre:
            ws.receive_json()
    return cierre.value


def test_tv_panel_con_token_revocado_no_conecta(cliente, db):
    crear_piloto(db, "piloto_tv", version=5)
    viejo = token_usuario_tv("piloto_tv", "O5-1", 4)          # emitido antes de cambiar la contraseña
    cierre = cierre_al_conectar(cliente, viejo)
    assert (cierre.code, cierre.reason) == (1008, "Unauthorized")


def test_tv_panel_rol_insuficiente_cierra_con_motivo(cliente, db):
    token = crear_piloto(db, "piloto_rol3", rol="3", version=2)
    cierre = cierre_al_conectar(cliente, token)
    assert (cierre.code, cierre.reason) == (1008, "Role insuficiente")


@pytest.mark.parametrize("cambio, motivo", [
    ({"$inc": {"token_version": 1}}, "Unauthorized"),      # contraseña cambiada en otra sesión
    ({"$set": {"role": "3"}}, "Role insuficiente"),          # bajado de rol
])
def test_tv_panel_conectado_se_cierra_al_revocar(cliente, db, monkeypatch, cambio, motivo):
    monkeypatch.setattr(drone_ws_rt, "panel_watch_s", 0.1)
    token = crear_piloto(db, "piloto_vigilado", version=9)
    with cliente.websocket_connect("/ws") as ws:
        ws.receive_json(), ws.receive_json()
        ws.send_json({"token": token})
        assert ws.receive_json() == {"message": "Password received"}
        db.user.update_one({"name": "piloto_vigilado"}, cambio)
        with pytest.raises(WebSocketDisconnect) as cierre:
            for _ in range(50):
                mensaje = ws.receive_json()
                if "message" in mensaje:
                    assert mensaje == {"message": motivo}
    assert (cierre.value.code, cierre.value.reason) == (1008, motivo)


def test_tv_maquina_con_clave_rotada_no_conecta(cliente, db, token_maquina):
    actual = db.machine_rt.user.find_one({"name": nombre_maquina}).get("token_version") or 0
    db.machine_rt.user.update_one({"name": nombre_maquina}, {"$set": {"token_version": actual + 1}})
    try:
        for ruta, clave in (("/ws/machine", "tipo"), ("/camera_rt/ws/machine", "type")):
            with cliente.websocket_connect(ruta) as ws:
                ws.send_json({"token": token_maquina})           # emitido con la versión anterior
                assert ws.receive_json() == {clave: "error", "message": "Unauthorized"}
                with pytest.raises(WebSocketDisconnect) as cierre:
                    ws.receive_json()
                assert cierre.value.code == 1008
        #Un token pedido con la clave (y versión) nueva sí entra
        nuevo = pedir_token_maquina(cliente, nombre_maquina)
        with conectar_dron(cliente, nuevo, acciones=None):
            assert nombre_maquina in drone_ws_rt.manager.drones
    finally:
        db.machine_rt.user.update_one({"name": nombre_maquina}, {"$set": {"token_version": actual}})
