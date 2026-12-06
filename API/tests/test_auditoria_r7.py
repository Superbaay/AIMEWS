"""Auditoría R7 (API): un test por hallazgo R7A de la API. Cada uno fallaba antes de la corrección.
Mongo caído se imita con base_caida (igual que test_mongo_caido.py); el resto, mongomock."""
import json
import logging
import threading
import time
import tracemalloc
from datetime import datetime, timedelta, timezone
from types import SimpleNamespace

from pymongo.errors import ServerSelectionTimeoutError
from starlette.websockets import WebSocketDisconnect

import main
from Library import db_bm, notificaciones_bm, security_bm, ws_bm
from Routers_BM import camera_rt, drone_ws_rt
from conftest import nombre_maquina, nombre_panel, pedir_token_maquina, token_usuario
from test_drone_ws import conectar_dron, conectar_panel


def auth(t):
    return {"Authorization": f"Bearer {t}"}


class base_caida:
    def __getattr__(self, nombre):
        raise ServerSelectionTimeoutError("localhost:27017: conexión rechazada (prueba)")

    def __getitem__(self, nombre):
        return self.__getattr__(nombre)


def leer(ws, segundos):
    """receive_json con plazo: un socket que la API abandona sin cerrar bloquea para siempre."""
    res = {}

    def hilo():
        try:
            res["m"] = ws.receive_json()
        except WebSocketDisconnect as cierre:
            res["m"] = f"CIERRE {cierre.code}"
        except Exception as e:  # noqa: BLE001
            res["m"] = repr(e)
    h = threading.Thread(target=hilo, daemon=True)
    h.start()
    h.join(segundos)
    return res.get("m", "SIN RESPUESTA")


def leer_comando(ws, segundos=2.0):
    for _ in range(20):
        m = leer(ws, segundos)
        if not isinstance(m, dict) or m.get("tipo") == "comando":
            return m
    return None


# ============================================================ R7A-01
def test_r7a01_paro_con_mongo_caido_llega_y_el_panel_sigue(cliente, monkeypatch):
    security_bm.limitador.reiniciar()
    t = pedir_token_maquina(cliente, nombre_maquina)
    with conectar_dron(cliente, t) as dron, conectar_panel(cliente, token_usuario()) as panel:
        monkeypatch.setattr(db_bm, "db", base_caida())
        panel.send_json({"tipo": "comando", "action": "paro_emergencia", "machine": nombre_maquina})
        al_dron = leer(dron, 2.0)
        assert isinstance(al_dron, dict) and al_dron.get("action") == "paro_emergencia", al_dron
        assert "Enviado" in leer_comando(panel)["api_response"]["message"]
        #Una acción que no es de seguridad responde el error sin cerrar el socket
        panel.send_json({"tipo": "comando", "action": "armar", "machine": nombre_maquina})
        assert leer_comando(panel)["api_response"]["message"] == "Base de datos no disponible"
        #Las palancas también llegan (para llevar el dron a un lugar seguro)
        for p in drone_ws_rt.manager.panels:
            p.role_checked = 0.0                    # fuerza la revisión de rol en este paquete
        panel.send_json({"tipo": "control", "action": "movimiento", "machine": nombre_maquina,
                         "ejes": {"potencia": 0.1, "guinada": 0, "cabeceo": 0, "alabeo": 0}})
        al_dron = leer(dron, 2.0)
        assert isinstance(al_dron, dict) and al_dron.get("tipo") == "control", al_dron
        monkeypatch.undo()                          # Mongo vuelve
        panel.send_json({"tipo": "comando", "action": "paro_emergencia", "machine": nombre_maquina})
        assert leer(dron, 2.0).get("action") == "paro_emergencia"


def test_r7a01_panel_se_conecta_con_mongo_caido(cliente, monkeypatch):
    security_bm.limitador.reiniciar()
    t = pedir_token_maquina(cliente, nombre_maquina)
    with conectar_dron(cliente, t) as dron:
        monkeypatch.setattr(db_bm, "db", base_caida())
        with conectar_panel(cliente, token_usuario()) as panel:
            panel.send_json({"tipo": "comando", "action": "aterrizar", "machine": nombre_maquina})
            assert leer(dron, 2.0).get("action") == "aterrizar"


def test_r7a01_sin_base_respeta_lo_ultimo_que_dijo_la_base():
    security_bm.recordar_rol("r7_revocado", {"token_version": 5, "role": "4"})
    security_bm.recordar_rol("r7_bajado", {"token_version": 1, "role": "1"})
    security_bm.recordar_rol("r7_borrado", None)
    exp = time.time() + 3600
    assert security_bm.rol_sin_base({"name": "r7_revocado", "role": "4", "tv": 4, "exp": exp}) is None
    assert security_bm.rol_sin_base({"name": "r7_bajado", "role": "O5-1", "tv": 1, "exp": exp}) == "1"
    assert security_bm.rol_sin_base({"name": "r7_borrado", "role": "4", "exp": exp}) is None
    assert security_bm.rol_sin_base({"name": "r7_nuevo", "role": "4", "exp": exp}) == "4"     # JWT validado
    assert security_bm.rol_sin_base({"name": "r7_nuevo", "role": "4", "exp": time.time() - 1}) is None


def test_r7a01_visor_de_camara_con_mongo_caido(cliente, monkeypatch):
    security_bm.limitador.reiniciar()
    t = pedir_token_maquina(cliente, nombre_maquina)
    with cliente.websocket_connect("/camera_rt/ws/machine") as cam:
        cam.send_text(json.dumps({"token": t}))
        assert cam.receive_json()["type"] == "auth_ok"
        monkeypatch.setattr(db_bm, "db", base_caida())
        monkeypatch.setattr(ws_bm, "db", base_caida())
        with cliente.websocket_connect("/camera_rt/ws/view") as visor:
            visor.send_text(json.dumps({"token": token_usuario(), "machine": nombre_maquina}))
            assert visor.receive_json()["type"] == "auth_ok"
            visor.send_text(json.dumps({"set": "quality", "value": 12}))
            assert visor.receive_json() == {"type": "error", "message": "Base de datos no disponible"}


# ============================================================ R7A-03
def test_r7a03_cuerpo_sin_token_401_antes_de_leer(cliente):
    r = cliente.post("/user", content=b"{no es json", headers={"Content-Type": "application/json"})
    assert r.status_code == 401
    cuerpo = b"[" + b"0," * (8_000_000 - 1) + b"0]"            # ~16 MB
    tracemalloc.start()
    r2 = cliente.post("/machine_telemetry_rt/mision", content=cuerpo, headers={"Content-Type": "application/json"})
    _, pico = tracemalloc.get_traced_memory()
    tracemalloc.stop()
    assert r2.status_code == 401 and pico < 4 * len(cuerpo), (r2.status_code, pico)
    #Token con firma mala: igual
    r3 = cliente.post("/user", content=b"{}", headers={"Content-Type": "application/json",
                                                         "Authorization": "Bearer a.b.c"})
    assert r3.status_code == 401


def test_r7a03_json_grande_con_token_413(cliente):
    grande = b'{"x": "' + b"a" * (main.max_cuerpo_bytes + 10) + b'"}'
    r = cliente.post("/mission_plans", content=grande,
                     headers={"Content-Type": "application/json", **auth(token_usuario())})
    assert r.status_code == 413
    #En trozos, sin Content-Length: también se corta

    def trozos():
        for _ in range(20):
            yield b"a" * 100_000
    r = cliente.post("/mission_plans", content=trozos(),
                     headers={"Content-Type": "application/json", **auth(token_usuario())})
    assert r.status_code == 413
    #Login (form) sin token sigue llegando a su ruta
    r = cliente.post("/token", data={"username": "nadie_r7", "password": "x"})
    assert r.status_code in (401, 429)


def test_r7a03_lanzador_limita_el_primer_mensaje_ws():
    from pathlib import Path
    texto = (Path(__file__).resolve().parents[2] / "lanzador_aimews" / "lanzador.pyw").read_text(encoding="utf-8")
    assert '"--ws-max-size", "300000"' in texto


# ============================================================ R7A-06..08, 10 (avisos)
def _notif_falsa(monkeypatch, enviados, retardo=0.0):
    monkeypatch.setattr(notificaciones_bm, "canales_activos", lambda config=None: ["correo"])

    def enviar(c, a, b):
        if retardo:
            time.sleep(retardo)
        enviados.append(a)
    monkeypatch.setitem(notificaciones_bm.proveedores, "correo", enviar)
    monkeypatch.setattr(notificaciones_bm, "cargar_config", lambda: notificaciones_bm._config_vacia())
    monkeypatch.setattr(notificaciones_bm, "dormir", lambda s: None)
    notificaciones_bm._reenvios.clear()


def _alertas(db, numeros, **extra):
    db.alerts.delete_many({"number": {"$in": list(numeros)}})
    for n in numeros:
        db.alerts.insert_one({"number": n, "mission_number": 1, "machine": nombre_maquina, "indice": n, **extra})


def test_r7a06_cupo_global_no_se_excede_en_paralelo(db, monkeypatch):
    enviados = []
    _notif_falsa(monkeypatch, enviados)
    nums = list(range(97100, 97140))
    _alertas(db, nums)
    real = notificaciones_bm.db

    class Col:
        def __init__(self, c):
            self.c = c

        def find_one_and_update(self, *a, **k):
            time.sleep(0.005)                       # Mongo lento: abre la ventana entre consultar y gastar
            return self.c.find_one_and_update(*a, **k)

        def __getattr__(self, n):
            return getattr(self.c, n)
    monkeypatch.setattr(notificaciones_bm, "db", SimpleNamespace(alerts=Col(real.alerts)))
    barrera = threading.Barrier(len(nums))
    res = []

    def uno(n):
        barrera.wait()
        res.append(notificaciones_bm.notificar(n, forzar=True)["estado"])
    hilos = [threading.Thread(target=uno, args=(n,)) for n in nums]
    [h.start() for h in hilos]
    [h.join() for h in hilos]
    assert len(enviados) <= notificaciones_bm.max_reenvios
    assert len(notificaciones_bm._reenvios) == len(enviados)
    assert res.count("limite") == len(nums) - len(enviados)


def test_r7a06_reclamo_fallido_devuelve_el_lugar(db, monkeypatch):
    enviados = []
    _notif_falsa(monkeypatch, enviados)

    class Rota:
        def find_one_and_update(self, *a, **k):
            raise ServerSelectionTimeoutError("prueba")
    monkeypatch.setattr(notificaciones_bm, "db", SimpleNamespace(alerts=Rota()))
    try:
        notificaciones_bm.notificar(1, forzar=True)
    except ServerSelectionTimeoutError:
        pass
    assert len(notificaciones_bm._reenvios) == 0


def test_r7a07_desalojo_no_borra_bloqueo_activo_de_nombre():
    lim = security_bm.limitador_login()
    ip_a = "203.0.113.7"
    for i in range(8):
        if lim.reservar(ip_a, "victima") == 0:
            lim.fallo(ip_a, "victima", f"clave{i}")
    assert lim.segundos_bloqueado(ip_a, "victima") > 0
    for k in range(700):
        ip = f"2001:db8::{k:x}"
        for j in range(30):
            if lim.reservar(ip, f"u{j}") == 0:
                lim.fallo(ip, f"u{j}", "x")
    lim.proxima_limpieza = 0.0
    lim.reservar("198.51.100.1", "otro")
    assert lim.segundos_bloqueado(ip_a, "victima") > 0
    assert len(lim.registro) <= lim.max_entradas


def test_r7a07_entradas_de_ip_viejas_si_se_desalojan():
    lim = security_bm.limitador_login()
    for k in range(21000):
        ip = f"2001:db8:1::{k:x}"
        lim.reservar(ip, "x")
        lim.fallo(ip, "x", "p")
    for i in range(6):
        if lim.reservar("203.0.113.9", "victima") == 0:
            lim.fallo("203.0.113.9", "victima", f"c{i}")
    lim.proxima_limpieza = 0.0
    lim.reservar("198.51.100.2", "otro")
    ips = sum(1 for c in lim.registro if c[1] is None)
    assert lim.segundos_bloqueado("203.0.113.9", "victima") > 0
    assert ips < 21000 and len(lim.registro) <= lim.max_entradas


def _cancelar_reintento():
    with notificaciones_bm._reintento_lock:
        t = notificaciones_bm._reintento["temporizador"]
        notificaciones_bm._reintento.update(temporizador=None, espera=0.0)
    if t is not None:
        t.cancel()


def _permisos_libres():
    libres = 0
    while notificaciones_bm._hilos.acquire(blocking=False):
        libres += 1
    for _ in range(libres):
        notificaciones_bm._hilos.release()
    return libres


def test_r7a08_reclamar_falla_sin_bucle_y_reintenta_con_espera(db, monkeypatch):
    enviados = []
    _notif_falsa(monkeypatch, enviados)
    _alertas(db, [97301])
    db.alerts.update_one({"number": 97301},
                         {"$set": {"notificacion": {"estado": "pendiente", "fecha": datetime.now(timezone.utc)}}})
    monkeypatch.setattr(notificaciones_bm, "espera_reintento_min_s", 0.3)
    original = notificaciones_bm._reclamar_pendiente
    vueltas = []
    rota = {"si": True}

    def reclamar():
        vueltas.append(1)
        if rota["si"]:
            raise RuntimeError("write error simulado")
        return original()
    monkeypatch.setattr(notificaciones_bm, "_reclamar_pendiente", reclamar)
    logging.getLogger("samati.notificaciones").disabled = True
    try:
        assert notificaciones_bm._hilos.acquire(blocking=False)
        threading.Thread(target=notificaciones_bm._hilo_pendientes, daemon=True).start()
        time.sleep(1.0)
        assert len(vueltas) < 10, len(vueltas)          # antes ~4000 hilos por segundo
        rota["si"] = False                              # la base vuelve: el reintento programado la envía
        for _ in range(100):
            if (db.alerts.find_one({"number": 97301})["notificacion"] or {}).get("estado") == "enviada":
                break
            time.sleep(0.05)
        assert db.alerts.find_one({"number": 97301})["notificacion"]["estado"] == "enviada"
    finally:
        _cancelar_reintento()
        logging.getLogger("samati.notificaciones").disabled = False
        time.sleep(0.2)
    assert _permisos_libres() == 4


def test_r7a10_al_arrancar_se_retoman_enviando_y_pendientes(db, monkeypatch):
    enviados = []
    _notif_falsa(monkeypatch, enviados)
    _alertas(db, [97501, 97502, 97503])
    arranque = datetime.now(timezone.utc)
    viejo = arranque - timedelta(minutes=1)
    db.alerts.update_one({"number": 97501}, {"$set": {"notificacion": {"estado": "enviando", "fecha": viejo}}})
    db.alerts.update_one({"number": 97502}, {"$set": {"notificacion": {"estado": "pendiente", "fecha": viejo}}})
    #Un envío que empezó DESPUÉS del arranque es de este proceso: no se toca
    db.alerts.update_one({"number": 97503}, {"$set": {"notificacion": {"estado": "enviando",
                                                                         "fecha": arranque + timedelta(seconds=5)}}})
    assert notificaciones_bm.retomar_al_arrancar(arranque) == 1
    for _ in range(100):
        estados = [db.alerts.find_one({"number": n})["notificacion"]["estado"] for n in (97501, 97502)]
        if estados == ["enviada", "enviada"]:
            break
        time.sleep(0.05)
    assert estados == ["enviada", "enviada"]
    assert db.alerts.find_one({"number": 97503})["notificacion"]["estado"] == "enviando"
    db.alerts.update_one({"number": 97503}, {"$set": {"notificacion.estado": "fallida"}})
    time.sleep(0.2)
    assert _permisos_libres() == 4


def test_r7a10_lifespan_llama_a_retomar():
    import inspect
    assert "retomar_al_arrancar" in inspect.getsource(main.preparar_base)


# ============================================================ R7A-16
def test_r7a16_estado_de_camara_con_nan_no_rompe_auth_ok(cliente):
    security_bm.limitador.reiniciar()
    t = pedir_token_maquina(cliente, nombre_maquina)
    with cliente.websocket_connect("/camera_rt/ws/machine") as cam:
        cam.send_text(json.dumps({"token": t}))
        assert cam.receive_json()["type"] == "auth_ok"
        cam.send_text('{"quality": NaN, "framesize": 13}')
        canal = camera_rt.channels[nombre_maquina]
        fin = time.time() + 2
        while (canal.last_status or {}).get("framesize") != 13 and time.time() < fin:
            time.sleep(0.02)
        with cliente.websocket_connect("/camera_rt/ws/view") as visor:
            visor.send_text(json.dumps({"token": token_usuario(), "machine": nombre_maquina}))
            texto = visor.receive_text()
    assert "NaN" not in texto
    assert json.loads(texto)["status"] == {"quality": None, "framesize": 13}


# ============================================================ R7A-17
def test_r7a17_usuario_con_nombre_de_maquina_no_publica_como_ella(cliente, db):
    db.user.insert_one({"name": nombre_maquina, "role": "4", "type": "user", "token_version": 7,
                        "password": security_bm.encode_password("clave-usuario-123"),
                        "date": "2026-11-17T00:00:00Z"})
    try:
        tok = security_bm.create_token(SimpleNamespace(name=nombre_maquina, role="4", type="user", token_version=7))
        datos = {"acelerometer_gyroscope": {k: 0.0 for k in ("pitch_angle", "roll_angle", "yaw_angle",
                                                              "pitch_velocity", "roll_velocity", "yaw_velocity")},
                 "magnetometer": {"x": 0, "y": 0, "z": 0},
                 "barometer": {"pressure": 1, "temperature": 1, "altitude": 997},
                 "gps": {"latitude": 1.0, "longitude": 1.0, "fix": True},
                 "lidar_distance": {"distance": 1},
                 "batery": {"voltage": 1, "current": 1, "temperature": 1,
                            "c1": 1, "c2": 1, "c3": 1, "c4": 1, "c5": 1, "c6": 1}}
        r = cliente.post("/machine_telemetry_rt/sensor_data", json=datos, headers=auth(tok))
        assert r.status_code == 200
        doc = db.machine_telemetry_data.find_one({"barometer.altitude": 997})
        assert doc["machine_name"] is None and doc["fuente"] == "usuario" and doc["usuario"] == nombre_maquina
    finally:
        db.user.delete_one({"name": nombre_maquina})
        db.machine_telemetry_data.delete_many({"barometer.altitude": 997})


def test_r7a17_usuarios_y_maquinas_no_comparten_nombre(cliente, db):
    r = cliente.post("/user", headers=auth(token_usuario()),
                     json={"name": nombre_maquina, "password": "clave-segura-1", "role": "1",
                           "password_actual": "clave-panel-123"})
    assert r.status_code == 409 and r.json()["detail"] == "Name in use by a machine"
    r = cliente.post("/machine_rt/new_machine_rt", headers=auth(token_usuario()),
                     json={"password_actual": "clave-panel-123", "name": nombre_panel,
                           "password": "clave-123-abc", "model": "x"})
    assert r.status_code == 409 and r.json()["detail"] == "Name in use by a user"


# ============================================================ R7A-05/18/19 (lo que manda el simulador)
def test_r7a05_alerta_provisional_y_resultados_tras_abortar_se_guardan(db):
    from Library import misiones_bm
    m = misiones_bm.crear_mision(nombre_maquina, {"tipo": "inundado"}, "piloto", estado="en_curso")
    n = m["number"]
    alerta = misiones_bm.registrar_evento(nombre_maquina, {
        "tipo": "mision", "evento": "alerta", "mission_number": n, "mision": "inundado", "indice": 1,
        "profundidad_m": 0.44, "umbral_m": 0.15, "provisional": True, "sin_control_final": True,
        "mensaje": "ALERTA PROVISIONAL"})
    assert alerta["provisional"] is True and alerta["sin_control_final"] is True
    misiones_bm.registrar_evento(nombre_maquina, {"tipo": "mision", "evento": "abortada", "mission_number": n,
                                                  "mision": "inundado", "motivo": "bateria baja"})
    filas = [{"indice": 0, "profundidad_m": 0.0, "es_control": True}, {"indice": 1, "profundidad_m": 0.44,
                                                                       "alerta": True, "provisional": True}]
    misiones_bm.registrar_evento(nombre_maquina, {"tipo": "mision", "evento": "resultados", "mission_number": n,
                                                  "provisional": True, "resultados": filas[:1], "parte": 1})
    misiones_bm.registrar_evento(nombre_maquina, {"tipo": "mision", "evento": "resultados", "mission_number": n,
                                                  "provisional": True, "resultados": filas[1:], "parte": 2})
    guardada = db.missions.find_one({"number": n})
    assert guardada["estado"] == "abortada" and guardada["resultados_provisionales"] is True
    assert [f["indice"] for f in guardada["resultados"]] == [0, 1] and guardada["resultados"][1]["provisional"]
    #Un "resultados" sin misión conocida no crea misiones nuevas
    antes = db.missions.count_documents({})
    misiones_bm.registrar_evento("otra_maquina_r7", {"tipo": "mision", "evento": "resultados", "resultados": filas})
    assert db.missions.count_documents({}) == antes


def test_r7a18_r7a19_banderas_del_fin_se_guardan(db):
    from Library import misiones_bm
    m = misiones_bm.crear_mision(nombre_maquina, {"tipo": "inundado"}, "piloto", estado="en_curso")
    misiones_bm.registrar_evento(nombre_maquina, {
        "tipo": "mision", "evento": "fin", "mission_number": m["number"], "mision": "inundado",
        "control_dudoso": True, "sin_linea_base": False, "profundidad_minima_m": -0.37, "indice_minimo": 2,
        "resultados": [{"indice": 0, "profundidad_m": 0.45, "control_dudoso": True}]})
    guardada = db.missions.find_one({"number": m["number"]})
    assert guardada["control_dudoso"] is True and guardada["sin_linea_base"] is False
    assert guardada["profundidad_minima_m"] == -0.37 and guardada["indice_minimo"] == 2
    assert guardada["resultados"][0]["control_dudoso"] is True


# ============================================================ R7A-09
def test_r7a09_api_y_simulador_miden_igual_distancia_max():
    """El simulador (SAMATI_simulador junto a AIMEWS) mide distancia_max_m con el mismo haversine que la API:
    en el borde de 1 km, lo que la API acepta el simulador no lo rechaza, y al revés."""
    import math
    import sys
    from pathlib import Path

    import pytest

    from Library import mapa_bm
    raiz_sim = Path(__file__).resolve().parents[3] / "SAMATI_simulador"
    if not (raiz_sim / "simulador" / "enlace_api.py").is_file():
        pytest.skip("SAMATI_simulador no está junto a AIMEWS")
    sys.path.insert(0, str(raiz_sim))
    try:
        enlace = pytest.importorskip("simulador.enlace_api")
    finally:
        sys.path.remove(str(raiz_sim))
    lat0, lon0 = 21.1619, -86.8515
    origen = {"latitude": lat0, "longitude": lon0}
    for metros in (999.0, 999.9, 1000.1, 1001.0):
        for rumbo in (0, 45, 90, 180, 270):
            d = metros / 6_371_000.0
            lat = math.degrees(math.asin(math.sin(math.radians(lat0)) * math.cos(d) + math.cos(math.radians(lat0))
                                         * math.sin(d) * math.cos(math.radians(rumbo))))
            lon = lon0 + math.degrees(math.atan2(math.sin(math.radians(rumbo)) * math.sin(d) * math.cos(math.radians(lat0)),
                                                 math.cos(d) - math.sin(math.radians(lat0)) * math.sin(math.radians(lat))))
            punto = {"latitude": lat, "longitude": lon}
            api = mapa_bm.distancia_m(origen, punto)
            sim = enlace.distancia_m(lat0, lon0, lat, lon)
            assert abs(api - sim) < 1e-6, (metros, rumbo, api, sim)
            try:
                drone_ws_rt.check_distances("sim", origen, [punto], 1000.0, origen)
                acepta_api = True
            except ValueError:
                acepta_api = False
            assert acepta_api == (sim <= 1000.0), (metros, rumbo)
