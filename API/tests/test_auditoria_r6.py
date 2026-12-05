"""Pruebas de la auditoría R6 (arnés del auditor independiente, adaptado a las correcciones)."""
import json
import threading
import time
from types import SimpleNamespace

import bcrypt
from fastapi.testclient import TestClient  # noqa: F401

from Library import misiones_bm, notificaciones_bm, security_bm
from Routers_BM import camera_rt, drone_ws_rt
from conftest import token_usuario, pedir_token_maquina, nombre_maquina


def auth(t, **extra):
    return {"Authorization": f"Bearer {t}", **extra}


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


def _alertas(db, numeros):
    db.alerts.delete_many({"number": {"$in": list(numeros)}})
    for n in numeros:
        db.alerts.insert_one({"number": n, "mission_number": 1, "machine": nombre_maquina, "indice": n})


def _conectar_dron(cliente, token, acciones):
    from test_drone_ws import conectar_dron
    return conectar_dron(cliente, token, acciones=acciones)


# ======================================================================= verificación R5A
def test_v_r5a01_reinicio_real_en_demostracion_si_se_detecta(cliente, db, token_maquina, token_panel):
    """La demostración ya no se marca sola (R5A-01), pero un reinicio REAL (arranque nuevo en una
    conexión nueva) sí debe cerrarla."""
    from test_drone_ws import conectar_panel, esperar, recibir_hasta
    from test_auditoria_ws_misiones import pedir, vaciar_escritor
    db.missions.update_many({"machine": nombre_maquina, "estado": {"$in": list(misiones_bm.estados_activos)}},
                            {"$set": {"estado": "terminada"}})
    estado = {"tipo": "estado_dron", "version": "0.1.6", "acciones": ["iniciar_mision", "abortar_mision"],
              "arranque": "aaaa0001", "geocerca": {"activa": False}, "armado": True, "modo": "banco"}
    with conectar_panel(cliente, token_panel) as panel:
        with _conectar_dron(cliente, token_maquina, ("iniciar_mision", "abortar_mision")) as dron:
            dron.send_json(estado)
            esperar(lambda: (drone_ws_rt.manager.drones[nombre_maquina].state or {}).get("arranque") == "aaaa0001")
            assert pedir(panel, "iniciar_mision", mision={"demostracion": True}) == "Enviado a 1 dron(es)"
            numero = recibir_hasta(dron, "comando")["mision"]["mission_number"]
            dron.send_json({"tipo": "mision", "evento": "iniciada", "mission_number": numero, "mision": "seco"})
            vaciar_escritor(cliente)
            dron.send_json({**estado, "motivo": "geocerca desactivada"})
            vaciar_escritor(cliente)
            sigue = db.missions.find_one({"number": numero})["estado"]
        # reinicio: conexión nueva con otro arranque
        with _conectar_dron(cliente, token_maquina, ("iniciar_mision", "abortar_mision")) as dron2:
            dron2.send_json({**estado, "arranque": "bbbb0002"})
            esperar(lambda: (drone_ws_rt.manager.drones[nombre_maquina].state or {}).get("arranque") == "bbbb0002")
            vaciar_escritor(cliente)
            time.sleep(0.2)
            vaciar_escritor(cliente)
            doc = db.missions.find_one({"number": numero})
    print("demo sin reinicio:", sigue, "| tras reinicio real:", doc["estado"], doc.get("motivo"))
    assert sigue == "en_curso" and doc["estado"] == "interrumpida"


def test_v_r5a07_cubeta_vacia_no_pierde_la_revision(cliente, db, token_maquina):
    """Si la cubeta está vacía la revisión se salta pero restart_key no cambia: el mismo estado_dron
    repetido más tarde sí se revisa. Y estados iguales no encolan nada."""
    from test_drone_ws import esperar
    from test_auditoria_ws_misiones import vaciar_escritor
    llamadas = []
    original = misiones_bm.revisar_reinicio
    import pytest
    mp = pytest.MonkeyPatch()
    mp.setattr(misiones_bm, "revisar_reinicio", lambda m, e: llamadas.append(e.get("arranque")) or original(m, e))
    try:
        with _conectar_dron(cliente, token_maquina, ("iniciar_mision",)) as dron:
            dron.send_json({"tipo": "estado_dron", "acciones": ["iniciar_mision"], "arranque": "c1",
                            "geocerca": {"activa": False}, "i": 0})
            esperar(lambda: (drone_ws_rt.manager.drones[nombre_maquina].state or {}).get("i") == 0)
            conn = drone_ws_rt.manager.drones[nombre_maquina]
            for i in range(1, 50):
                dron.send_json({"tipo": "estado_dron", "acciones": ["iniciar_mision"], "arranque": "c1",
                                "geocerca": {"activa": False}, "i": i})
            esperar(lambda: (conn.state or {}).get("i") == 49)
            iguales = len(llamadas)
            conn.mission_bucket.tokens = 0.0
            conn.mission_bucket.rate = 0.0
            dron.send_json({"tipo": "estado_dron", "acciones": ["iniciar_mision"], "arranque": "c2",
                            "geocerca": {"activa": False}, "i": 50})
            esperar(lambda: (conn.state or {}).get("i") == 50)
            saltada = conn.restart_key
            conn.mission_bucket.tokens = 5.0
            dron.send_json({"tipo": "estado_dron", "acciones": ["iniciar_mision"], "arranque": "c2",
                            "geocerca": {"activa": False}, "i": 51})
            esperar(lambda: (conn.state or {}).get("i") == 51)
            vaciar_escritor(cliente)
    finally:
        mp.undo()
    print("50 estados iguales ->", iguales, "revisión(es) | key tras salto:", saltada, "| revisiones:", llamadas)
    assert iguales == 1 and saltada[0] == "c1" and llamadas == ["c1", "c2"]


def test_v_r5a02_hilos_siguen_con_pendientes_sin_duplicar(cliente, db, monkeypatch):
    """Ráfaga de 30 alertas con 4 hilos y un canal lento: todas se envían UNA vez y los 4 permisos
    vuelven (ningún hilo colgado)."""
    enviados = []
    _notif_falsa(monkeypatch, enviados, retardo=0.02)
    nums = list(range(99600, 99630))
    _alertas(db, nums)
    try:
        for n in nums:
            notificaciones_bm.notificar_en_segundo_plano({"number": n})
        fin = time.time() + 20
        while time.time() < fin and db.alerts.count_documents(
                {"number": {"$in": nums}, "notificacion.estado": {"$ne": "enviada"}}):
            time.sleep(0.05)
        time.sleep(0.2)
        libres = 0
        while notificaciones_bm._hilos.acquire(blocking=False):
            libres += 1
        for _ in range(libres):
            notificaciones_bm._hilos.release()
        estados = sorted({d["notificacion"]["estado"] for d in db.alerts.find({"number": {"$in": nums}})})
    finally:
        db.alerts.delete_many({"number": {"$in": nums}})
    print("enviados:", len(enviados), "distintos:", len(set(enviados)), "| estados:", estados, "| hilos libres:", libres)
    assert len(enviados) == 30 == len(set(enviados)) and estados == ["enviada"] and libres == notificaciones_bm.max_hilos


def test_v_r5a03_limitador(monkeypatch):
    """Reparto entre 30 cuentas desde una IP vuelve al orden del contador por fallo; el dron con la clave
    vieja (misma contraseña repetida) suma 1 a la IP."""
    reloj = {"t": 1000.0}
    monkeypatch.setattr(security_bm, "time", SimpleNamespace(monotonic=lambda: reloj["t"], time=time.time))
    lim = security_bm.limitador
    lim.reiniciar()
    req = SimpleNamespace(client=SimpleNamespace(host="198.51.100.9"), headers={})
    h = bcrypt.hashpw(b"la-buena", bcrypt.gensalt(4)).decode()
    probadas = 0
    nombres = [f"usuario{i:02d}" for i in range(30)]
    fin = reloj["t"] + 3600
    while reloj["t"] < fin:
        for n in nombres:
            while True:
                try:
                    security_bm.autenticar_login(req, n, f"comun{probadas}", h)
                except Exception as e:
                    if getattr(e, "status_code", None) == 401:
                        probadas += 1
                        continue
                    break
        reloj["t"] += 5
    lim.reiniciar()
    # dron con clave vieja: 60 reintentos, uno por minuto
    req2 = SimpleNamespace(client=SimpleNamespace(host="198.51.100.10"), headers={})
    for _ in range(60):
        try:
            security_bm.autenticar_login(req2, "machine:dron1", "clave-vieja", h)
        except Exception:  # noqa: S110
            pass
        reloj["t"] += 60
    ip = lim.registro.get(("198.51.100.10", None))
    lim.reiniciar()
    print("reparto 30 cuentas, 1 h:", probadas, "| dron clave vieja, fallos en la IP:", ip[0] if ip else None)
    assert probadas <= 64 and ip[0] == 1


def test_v_r5a08_camara_reemplazada_no_escribe(cliente, db):
    security_bm.limitador.reiniciar()
    t = pedir_token_maquina(cliente, nombre_maquina)
    falso = b"\xff\xd8" + b"ATACANTE" * 4
    with cliente.websocket_connect("/camera_rt/ws/machine") as cam1:
        cam1.send_text(json.dumps({"token": t}))
        assert cam1.receive_json()["type"] == "auth_ok"
        cam1.send_text(json.dumps({"modelo": "estado-atacante"}))
        canal = camera_rt.channels[nombre_maquina]
        fin = time.time() + 2
        while canal.last_status is None and time.time() < fin:
            time.sleep(0.02)
        with cliente.websocket_connect("/camera_rt/ws/machine") as cam2:
            cam2.send_text(json.dumps({"token": t}))
            assert cam2.receive_json()["type"] == "auth_ok"
            try:
                cam1.send_bytes(falso)
            except Exception:  # noqa: S110
                pass
            time.sleep(0.5)
            frame = canal.last_frame
    print("last_frame tras reemplazo:", frame)
    assert frame is None


# ======================================================================= hallazgos R6A
def test_r6a_01_cupo_global_lo_gastan_los_429(cliente, db, monkeypatch):
    """El cupo global (10 / 10 min) se toma ANTES de saber si se va a enviar algo: 9 reintentos sobre una
    alerta recién avisada (cada uno 429 "reciente", nada enviado) dejan a TODOS sin reenvío 10 min, aunque
    otra alerta esté "fallida" (nunca llegó a Protección Civil)."""
    enviados = []
    _notif_falsa(monkeypatch, enviados)
    _alertas(db, [99701, 99702])
    db.alerts.update_one({"number": 99702}, {"$set": {"notificacion": {"estado": "fallida",
                                                                         "fecha": misiones_bm.ahora()}}})
    t = token_usuario()
    try:
        codigos = [cliente.post("/alerts/99701/notificar", headers=auth(t)).status_code for _ in range(10)]
        r = cliente.post("/alerts/99702/notificar", headers=auth(t))
    finally:
        db.alerts.delete_many({"number": {"$in": [99701, 99702]}})
        notificaciones_bm._reenvios.clear()
    print("10 POST a la alerta recién avisada:", codigos, "| correos:", len(enviados),
          "| reenvío de la FALLIDA:", r.status_code, r.json().get("detail"), "Retry-After", r.headers.get("retry-after"))
    assert r.status_code == 200


def test_r6a_02_registro_del_limitador_crece_con_ip_bloqueada(monkeypatch):
    """reservar() crea la entrada (ip, nombre) ANTES de mirar el bloqueo: una IP ya bloqueada (429, sin
    bcrypt, barato) sigue agregando una entrada por cada nombre nuevo, que vive 1 h. Pasadas 20 000,
    _limpiar() recorre TODO el registro, bajo el candado global, en cada intento de login de cualquiera."""
    lim = security_bm.limitador
    lim.reiniciar()
    req = SimpleNamespace(client=SimpleNamespace(host="203.0.113.50"), headers={})
    h = bcrypt.hashpw(b"la-buena", bcrypt.gensalt(4)).decode()
    for i in range(60):        # la IP queda bloqueada
        try:
            security_bm.autenticar_login(req, f"u{i}", "x", h)
        except Exception:  # noqa: S110
            pass
    assert lim.segundos_bloqueado("203.0.113.50", "otro") > 0
    n = 30000
    largo = "N" * 200
    t0 = time.perf_counter()
    for i in range(n):
        try:
            security_bm.autenticar_login(req, f"{largo}{i}", "x", h)
        except Exception as e:
            assert getattr(e, "status_code", None) == 429
    t1 = time.perf_counter()
    entradas = len(lim.registro)
    # costo para un usuario legítimo de otra IP con el registro así
    req_ok = SimpleNamespace(client=SimpleNamespace(host="192.0.2.1"), headers={})
    t2 = time.perf_counter()
    for _ in range(200):
        lim.reservar("192.0.2.1", "operador")
        lim.exito("192.0.2.1", "operador")
    t3 = time.perf_counter()
    lim.reiniciar()
    print(f"IP bloqueada: {n} peticiones 429 en {t1 - t0:.1f} s -> entradas en el registro: {entradas} "
          f"(max_entradas={lim.max_entradas}) | reservar() de otra IP: {(t3 - t2) / 200 * 1000:.2f} ms cada uno")
    _ = req_ok
    assert entradas <= lim.max_entradas + 100


def test_r6a_03_alerta_pendiente_varada(cliente, db, monkeypatch):
    """Ventana entre el último _reclamar_pendiente() (None) de un hilo y su _hilos.release(): una alerta
    que llega justo ahí no encuentra permiso, queda "pendiente" y nadie la toma (hasta otra alerta o un
    reenvío a mano, que el panel no tiene)."""
    enviados = []
    _notif_falsa(monkeypatch, enviados)
    _alertas(db, [99801, 99802])
    original = notificaciones_bm._reclamar_pendiente
    estado = {"hecho": False}

    def reclamar():
        alerta = original()
        if alerta is None and not estado["hecho"]:
            estado["hecho"] = True
            #Otra alerta guardada por el escritor en este instante (los 4 permisos siguen tomados)
            notificaciones_bm.notificar_en_segundo_plano({"number": 99802})
        return alerta
    monkeypatch.setattr(notificaciones_bm, "_reclamar_pendiente", reclamar)
    tomados = 0
    while tomados < notificaciones_bm.max_hilos - 1 and notificaciones_bm._hilos.acquire(blocking=False):
        tomados += 1
    try:
        notificaciones_bm.notificar_en_segundo_plano({"number": 99801})
        fin = time.time() + 3
        while not estado["hecho"] and time.time() < fin:
            time.sleep(0.01)
        time.sleep(0.3)
    finally:
        for _ in range(tomados):
            notificaciones_bm._hilos.release()
    time.sleep(0.5)
    b = db.alerts.find_one({"number": 99802})["notificacion"]
    db.alerts.delete_many({"number": {"$in": [99801, 99802]}})
    print("alerta 99801 enviada:", len(enviados) >= 1, "| alerta 99802 (llegó en la ventana):", b["estado"],
          "| enviados:", enviados, "| hilos activos:", [t.name for t in threading.enumerate() if t.name.startswith("aviso")])
    assert b["estado"] != "pendiente"


def test_r6a_04_distancia_con_el_dron_en_vuelo():
    """R5A-05 mide desde la posición GPS ACTUAL. El simulador mide siempre desde su despegue (0,0). Tras
    'abortar_mision' el simulador se queda flotando donde estaba (bucle.abortar_mision -> mantener_posicion)
    y acepta otra misión en vuelo (bucle.iniciar_mision: volando -> arranca ya); check_drone_position solo
    exige estar a <= 8 km del home. Con el dron a 700 m del despegue los dos vuelven a diferir."""
    from Library import mapa_bm
    lat0, lon0 = 19.4326, -99.1332

    def ll(x, y):          # aproximación local (como xy_desde_latlon del simulador)
        import math
        return {"latitude": lat0 + y / 111_320.0, "longitude": lon0 + x / (111_320.0 * math.cos(math.radians(lat0)))}
    dron = ll(700, 0)
    casos = {}
    for nombre, wx in (("waypoints a 1500 m del despegue (800 m del dron)", 1500),
                       ("waypoints a -900 m del despegue (1600 m del dron)", -900)):
        pts = [ll(wx, dy) for dy in (0, 5)]
        #R6A-04: el simulador declara origen_distancia (su despegue fijo); la API mide desde ahí aunque el
        #dron esté en otro lado
        falso = SimpleNamespace(distance_origin=drone_ws_rt.declared_distance_origin(ll(0, 0)),
                                last_telemetry={"datos": {"gps": {"fix": True, **dron}}})
        try:
            drone_ws_rt.check_distances("sim_01", ll(700, 0), pts, 1000.0, drone_ws_rt.distance_reference(falso))
            api = "acepta"
        except ValueError:
            api = "rechaza"
        sim = "rechaza" if max(mapa_bm.distancia_m(ll(0, 0), p) for p in pts) > 1000 else "acepta"
        casos[nombre] = (api, sim)
    print(json.dumps(casos, ensure_ascii=False))
    assert all(a == s for a, s in casos.values())
