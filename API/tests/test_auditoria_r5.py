"""Pruebas de la auditoría R5 (arnés del auditor independiente). test_v_*: verificación de R4A (deben pasar).
test_r5a_*: cada fallo es un hallazgo R5A."""
import json
import time
from datetime import datetime, timedelta, timezone
from types import SimpleNamespace

import bcrypt
import pytest

from Library import misiones_bm, notificaciones_bm, security_bm
from Routers_BM import camera_rt, drone_ws_rt, ota_rt
from conftest import (token_usuario, pedir_token_maquina, nombre_maquina, nombre_maquina_2, clave_maquina)

CLAVE_O5 = "clave-panel-123"


def auth(t, **extra):
    return {"Authorization": f"Bearer {t}", **extra}


def crear_usuario(db, nombre, rol, password="clave-desconocida-9"):
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "date": "2026-11-17T00:00:00Z",
                        "password": security_bm.encode_password(password), "token_version": 7})


def tok(nombre, rol):
    return security_bm.create_token(SimpleNamespace(name=nombre, role=rol, type="user", token_version=7))


def restaurar_maquina_2(db):
    db.machine_rt.user.delete_many({"$or": [{"number": 2}, {"name": nombre_maquina_2}]})
    db.machine_rt.user.insert_one({
        "name": nombre_maquina_2, "number": 2, "role": "4", "model": "simulador",
        "password": security_bm.encode_password(clave_maquina),
        "date_creation": "2026-11-17T00:00:00Z", "type": "machine"})


# ------------------------------------------------------------------ verificación R4A
def test_v_r4a01_descarga_pide_password(cliente, db, tmp_path, monkeypatch):
    security_bm.limitador.reiniciar()
    monkeypatch.setattr(ota_rt, "upload_dir", tmp_path)
    datos = b"\xe9" + b"\0" * 40 + b"CONFIG_DRON_MACHINE_PASSWORD=clave-del-dron"
    nombre = "1" * 32 + ".bin"
    (tmp_path / nombre).write_bytes(datos)
    db.ota_firmware.delete_many({"number": 9951})
    db.ota_firmware.insert_one({"number": 9951, "version": "0.1.6", "size": len(datos),
                                "sha256": ota_rt.sha256_archivo(tmp_path / nombre), "disk_name": nombre})
    t = token_usuario()
    try:
        sin = cliente.get("/ota/firmware/9951", headers=auth(t))
        mala = cliente.get("/ota/firmware/9951", headers=auth(t, **{"X-Password-Actual": "otra"}))
        buena = cliente.get("/ota/firmware/9951", headers=auth(t, **{"X-Password-Actual": CLAVE_O5}))
        print("sin cabecera:", sin.status_code, "| mala:", mala.status_code, "| buena:", buena.status_code)
        assert (sin.status_code, mala.status_code, buena.status_code) == (422, 403, 200)
        # máquina sin permiso de deploy: 403 (sin cambios)
        tm = pedir_token_maquina(cliente, nombre_maquina)
        assert cliente.get("/ota/firmware/9951", headers=auth(tm)).status_code == 403
    finally:
        db.ota_firmware.delete_many({"number": 9951})
        security_bm.limitador.reiniciar()


def test_v_r4a02_renombrar_y_borrar_firmware(cliente, db):
    security_bm.limitador.reiniciar()
    t = token_usuario()
    viejo = pedir_token_maquina(cliente, nombre_maquina_2)
    try:
        sin = cliente.patch("/machine_rt/update_machine_rt", headers=auth(t),
                            json={"number": 2, "name": "r5_otro", "model": "simulador"})
        solo_modelo = cliente.patch("/machine_rt/update_machine_rt", headers=auth(t),
                                    json={"number": 2, "name": nombre_maquina_2, "model": "otro"})
        tv0 = db.machine_rt.user.find_one({"number": 2}).get("token_version") or 0
        con = cliente.patch("/machine_rt/update_machine_rt", headers=auth(t),
                            json={"number": 2, "name": "r5_otro", "model": "simulador", "password_actual": CLAVE_O5})
        tv1 = db.machine_rt.user.find_one({"number": 2}).get("token_version") or 0
        guardado = db.machine_rt.user.find_one({"number": 2})
        print("renombrar sin pw:", sin.status_code, "| solo modelo:", solo_modelo.status_code,
              "| con pw:", con.status_code, "| tv:", tv0, "->", tv1, "| password_actual guardado:",
              "password_actual" in guardado)
        assert sin.status_code == 422 and solo_modelo.status_code == 200 and con.status_code == 200
        assert tv1 == tv0 + 1 and "password_actual" not in guardado
        # el token emitido con el nombre viejo ya no entra
        with cliente.websocket_connect("/ws/machine") as ws:
            ws.send_text(json.dumps({"token": viejo}))
            assert ws.receive_json().get("tipo") == "error"
        r = cliente.request("DELETE", "/ota/number?number=424242", headers=auth(t))
        assert r.status_code == 422, r.text
    finally:
        restaurar_maquina_2(db)
        security_bm.limitador.reiniciar()


def test_v_r4a06_rol_pide_password(cliente, db):
    security_bm.limitador.reiniciar()
    crear_usuario(db, "r5_alumno", "1")
    t = token_usuario()
    r = cliente.patch("/user/update_user_role", headers=auth(t), json={"name": "r5_alumno", "role": "2"})
    r2 = cliente.patch("/user/update_user_role", headers=auth(t),
                       json={"name": "r5_alumno", "role": "2", "password_actual": CLAVE_O5})
    print("rol sin pw:", r.status_code, "| con pw:", r2.status_code)
    db.user.delete_many({"name": "r5_alumno"})
    assert r.status_code == 422 and r2.status_code == 200


def _notif_falsa(monkeypatch, enviados):
    monkeypatch.setattr(notificaciones_bm, "canales_activos", lambda config=None: ["correo"])
    monkeypatch.setitem(notificaciones_bm.proveedores, "correo", lambda c, a, b: enviados.append(a))
    monkeypatch.setattr(notificaciones_bm, "cargar_config", lambda: notificaciones_bm._config_vacia())


def test_v_r4a08_ventana_de_reenvio(cliente, db, monkeypatch):
    enviados = []
    _notif_falsa(monkeypatch, enviados)
    db.alerts.delete_many({"number": 99501})
    db.alerts.insert_one({"number": 99501, "mission_number": 1, "machine": nombre_maquina, "indice": 0})
    t = token_usuario()
    try:
        a = cliente.post("/alerts/99501/notificar", headers=auth(t))
        b = cliente.post("/alerts/99501/notificar", headers=auth(t))
        # 6 min después (como lo guarda pymongo: con zona UTC)
        db.alerts.update_one({"number": 99501}, {"$set": {"notificacion.fecha":
                             datetime.now(timezone.utc) - timedelta(minutes=6)}})
        c = cliente.post("/alerts/99501/notificar", headers=auth(t))
        print("1º:", a.status_code, "| 2º:", b.status_code, b.headers.get("retry-after"), "| tras 6 min:", c.status_code,
              "| correos:", len(enviados))
        assert (a.status_code, b.status_code, c.status_code) == (200, 429, 200) and len(enviados) == 2
    finally:
        db.alerts.delete_many({"number": 99501})


def test_v_r4a09_frame_viejo_se_borra(cliente, db):
    security_bm.limitador.reiniciar()
    t = pedir_token_maquina(cliente, nombre_maquina)
    frame = b"\xff\xd8" + b"falso" * 10
    with cliente.websocket_connect("/camera_rt/ws/machine") as cam1:
        cam1.send_text(json.dumps({"token": t}))
        assert cam1.receive_json()["type"] == "auth_ok"
        cam1.send_bytes(frame)
        fin = time.time() + 2
        while camera_rt.channels[nombre_maquina].last_frame is None and time.time() < fin:
            time.sleep(0.01)
        antes = camera_rt.channels[nombre_maquina].last_frame
        with cliente.websocket_connect("/camera_rt/ws/machine") as cam2:
            cam2.send_text(json.dumps({"token": t}))
            assert cam2.receive_json()["type"] == "auth_ok"
            despues = camera_rt.channels[nombre_maquina].last_frame
    print("frame antes:", bool(antes), "| tras reemplazo:", despues)
    assert antes == frame and despues is None


# ------------------------------------------------------------------ hallazgos R5A
def _conectar_dron(cliente, token, acciones):
    from test_drone_ws import conectar_dron
    return conectar_dron(cliente, token, acciones=acciones)


def test_r5a_01_demostracion_se_marca_interrumpida(cliente, db, token_maquina, token_panel):
    """Firmware real (enlace_api.c:2052): en una demostración la geocerca queda INACTIVA a propósito
    (.activa = !m->demostracion) y responde "iniciada". El siguiente estado_dron trae
    geocerca {activa:false} con el MISMO arranque: la API la toma como "reinicio"."""
    from test_drone_ws import conectar_panel, esperar, recibir_hasta
    from test_auditoria_ws_misiones import pedir, vaciar_escritor
    db.missions.update_many({"machine": nombre_maquina, "estado": {"$in": list(misiones_bm.estados_activos)}},
                            {"$set": {"estado": "terminada"}})
    estado = {"tipo": "estado_dron", "version": "0.1.6", "maquina": nombre_maquina,
              "acciones": ["iniciar_mision", "abortar_mision"], "arranque": "3fa2c91d",
              "geocerca": {"activa": False}, "armado": False, "modo": "banco"}
    with _conectar_dron(cliente, token_maquina, ("iniciar_mision", "abortar_mision")) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        dron.send_json(estado)
        esperar(lambda: (drone_ws_rt.manager.drones[nombre_maquina].state or {}).get("arranque") == "3fa2c91d")
        assert pedir(panel, "iniciar_mision", mision={"demostracion": True}) == "Enviado a 1 dron(es)"
        numero = recibir_hasta(dron, "comando")["mision"]["mission_number"]
        dron.send_json({"tipo": "mision", "evento": "iniciada", "mission_number": numero, "mision": "seco"})
        vaciar_escritor(cliente)
        # el núcleo 1 cambia el motivo ("geocerca desactivada") -> estado_dron, mismo arranque, sin reinicio
        dron.send_json({**estado, "motivo": "geocerca desactivada"})
        vaciar_escritor(cliente)
        time.sleep(0.2)
        vaciar_escritor(cliente)
        doc = db.missions.find_one({"number": numero})
    print("demostración", numero, "->", doc["estado"], "| motivo:", doc.get("motivo"))
    assert doc["estado"] == "en_curso"


def test_r5a_02_aviso_pendiente_no_se_puede_reenviar(cliente, db, monkeypatch):
    """notificar_en_segundo_plano sin hilo libre deja notificacion={estado: pendiente, fecha: ahora} para
    'reenviar a mano'. El reenvío manual responde 429 durante 5 min: el aviso NUNCA enviado a
    Protección Civil queda bloqueado."""
    enviados = []
    _notif_falsa(monkeypatch, enviados)
    db.alerts.delete_many({"number": 99502})
    db.alerts.insert_one({"number": 99502, "mission_number": 1, "machine": nombre_maquina, "indice": 1})
    tomados = 0
    while notificaciones_bm._hilos.acquire(blocking=False):
        tomados += 1
    try:
        notificaciones_bm.notificar_en_segundo_plano({"number": 99502})
    finally:
        for _ in range(tomados):
            notificaciones_bm._hilos.release()
    marca = db.alerts.find_one({"number": 99502})["notificacion"]
    r = cliente.post("/alerts/99502/notificar", headers=auth(token_usuario()))
    print("marca:", marca["estado"], "| reenvío manual:", r.status_code, r.json().get("detail"), "| enviados:", len(enviados))
    db.alerts.delete_many({"number": 99502})
    assert r.status_code == 200


def test_r5a_03_fallida_tampoco_se_reintenta(cliente, db, monkeypatch):
    """Aviso que falló en los 3 intentos (SMTP caído un momento): el reintento manual da 429 5 min."""
    enviados = []
    _notif_falsa(monkeypatch, enviados)
    monkeypatch.setattr(notificaciones_bm, "dormir", lambda s: None)
    def falla(c, a, b):
        raise OSError("smtp caído")
    monkeypatch.setitem(notificaciones_bm.proveedores, "correo", falla)
    db.alerts.delete_many({"number": 99503})
    db.alerts.insert_one({"number": 99503, "mission_number": 1, "machine": nombre_maquina, "indice": 2})
    primero = notificaciones_bm.notificar(99503)
    monkeypatch.setitem(notificaciones_bm.proveedores, "correo", lambda c, a, b: enviados.append(a))
    r = cliente.post("/alerts/99503/notificar", headers=auth(token_usuario()))
    print("automático:", primero["estado"], "| reintento manual con SMTP ya bien:", r.status_code)
    db.alerts.delete_many({"number": 99503})
    assert r.status_code == 200


def test_r5a_04_limitador_ip_permite_muchos_mas_intentos(monkeypatch):
    """R4A-05 cambió el contador por IP a 'nombres distintos'. Desde UNA IP, con reloj simulado de 1 h:
    el atacante prueba cada cuenta hasta su bloqueo por nombre y vuelve a ella cuando vence (30 cuentas).
    Antes de R4A-05 cada fallo sumaba a la IP: tras 30 fallos, 1 intento cada 15 min (4/h)."""
    reloj = {"t": 1000.0}
    monkeypatch.setattr(security_bm, "time", SimpleNamespace(monotonic=lambda: reloj["t"], time=time.time))
    lim = security_bm.limitador
    lim.reiniciar()
    req = SimpleNamespace(client=SimpleNamespace(host="198.51.100.7"), headers={})
    h = bcrypt.hashpw(b"la-buena", bcrypt.gensalt(4)).decode()
    probadas = 0
    primer_429 = None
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
                    if primer_429 is None:
                        primer_429 = probadas
                    break
        reloj["t"] += 5          # vuelve cada 5 s a ver qué cuenta ya se desbloqueó
    print("contraseñas probadas antes del primer 429:", primer_429, "| probadas en 1 h desde una IP:", probadas)
    lim.reiniciar()
    assert probadas <= 30 + 4 + 30      # orden de lo que permitía el contador por fallo (30 + ~4/h), con holgura


def test_r5a_05_renombrar_con_espacio_duplica_nombre(cliente, db):
    """update_machine_rt valida validar_nombre_nuevo(nombre) pero guarda el nombre SIN recortar."""
    security_bm.limitador.reiniciar()
    t = token_usuario()
    try:
        r = cliente.patch("/machine_rt/update_machine_rt", headers=auth(t),
                          json={"number": 2, "name": nombre_maquina + " ", "model": "simulador",
                                "password_actual": CLAVE_O5})
        nombres = sorted(repr(m["name"]) for m in db.machine_rt.user.find({}, {"name": 1}))
        print("renombrar 2 a 'sim_prueba ':", r.status_code, "| nombres:", nombres)
    finally:
        restaurar_maquina_2(db)
        security_bm.limitador.reiniciar()
    #Recortado choca con la máquina 1 (409) o es inválido (422); nunca se guarda con espacios
    assert r.status_code in (409, 422)
    assert not any(n != n.strip() for n in nombres if isinstance(n, str))


def test_r5a_06_estado_dron_sin_ritmo_llena_el_escritor(cliente, db, token_maquina, monkeypatch):
    """check_restart encola un trabajo (2 consultas a Mongo) por CADA estado_dron con arranque/geocerca,
    sin cubeta (los 'mision' sí tienen mission_bucket). Un dron con token filtrado o un bucle llena la
    cola del escritor (max_trabajos) y se descartan eventos de misión y alertas."""
    from test_drone_ws import esperar
    llamadas = []
    original = misiones_bm.revisar_reinicio
    monkeypatch.setattr(misiones_bm, "revisar_reinicio", lambda m, e: llamadas.append(1) or original(m, e))
    n = 600
    with _conectar_dron(cliente, token_maquina, ("iniciar_mision",)) as dron:
        for i in range(n):
            dron.send_json({"tipo": "estado_dron", "acciones": ["iniciar_mision"], "arranque": "abcd",
                            "geocerca": {"activa": False}, "i": i})
        esperar(lambda: (drone_ws_rt.manager.drones[nombre_maquina].state or {}).get("i") == n - 1, 10)
        from test_auditoria_ws_misiones import vaciar_escritor
        vaciar_escritor(cliente)
    print(f"estado_dron enviados: {n} | trabajos revisar_reinicio encolados: {len(llamadas)} "
          f"(los 'mision' se cortan en {drone_ws_rt.mission_event_burst} + {drone_ws_rt.mission_event_hz}/s)")
    assert len(llamadas) <= drone_ws_rt.mission_event_burst


def test_r5a_04_referencia_contador_por_fallo(monkeypatch):
    """Referencia (no es hallazgo): el mismo ataque con el _resolver de antes de R4A-05 (cada fallo suma a la IP)."""
    def resolver_viejo(self, ip, nombre, fallo):
        ahora = security_bm.time.monotonic()
        for clave, libres in self._claves(ip, nombre):
            entrada = self.registro.get(clave)
            if entrada is None:
                if not fallo:
                    continue
                entrada = self._entrada(clave, ahora)
            entrada[3] = max(0, entrada[3] - 1)
            if fallo:
                entrada[0] += 1
                entrada[2] = ahora
                espera = self._espera(entrada[0], libres)
                if espera:
                    entrada[1] = ahora + espera
    monkeypatch.setattr(security_bm.limitador_login, "_resolver", resolver_viejo)
    reloj = {"t": 1000.0}
    monkeypatch.setattr(security_bm, "time", SimpleNamespace(monotonic=lambda: reloj["t"], time=time.time))
    lim = security_bm.limitador
    lim.reiniciar()
    req = SimpleNamespace(client=SimpleNamespace(host="198.51.100.8"), headers={})
    h = bcrypt.hashpw(b"la-buena", bcrypt.gensalt(4)).decode()
    probadas = 0
    nombres = [f"usuario{i:02d}" for i in range(30)]
    fin = reloj["t"] + 3600
    while reloj["t"] < fin:
        for n in nombres:
            while True:
                try:
                    security_bm.autenticar_login(req, n, "x", h)
                except Exception as e:
                    if getattr(e, "status_code", None) == 401:
                        probadas += 1
                        continue
                    break
        reloj["t"] += 5
    print("REFERENCIA contador por fallo: probadas en 1 h desde una IP:", probadas)
    lim.reiniciar()


def test_r5a_07_camara_reemplazada_sigue_poniendo_frames(cliente, db):
    """camera_rt.recibir no revisa que la conexión siga siendo channel.source (el dron sí, R4A-04): una
    cámara reemplazada (credencial filtrada) que manda frames antes de procesar su cierre 4000 vuelve a
    llenar last_frame tras el borrado de R4A-09, y ese frame va a la siguiente alerta del dron."""
    security_bm.limitador.reiniciar()
    t = pedir_token_maquina(cliente, nombre_maquina)
    falso = b"\xff\xd8" + b"ATACANTE" * 4
    with cliente.websocket_connect("/camera_rt/ws/machine") as cam1:
        cam1.send_text(json.dumps({"token": t}))
        assert cam1.receive_json()["type"] == "auth_ok"
        with cliente.websocket_connect("/camera_rt/ws/machine") as cam2:
            cam2.send_text(json.dumps({"token": t}))
            assert cam2.receive_json()["type"] == "auth_ok"
            canal = camera_rt.channels[nombre_maquina]
            assert canal.source is not None and canal.last_frame is None
            try:
                cam1.send_bytes(falso)       # la reemplazada manda un frame
            except Exception:  # noqa: S110
                pass
            fin = time.time() + 1.5
            while canal.last_frame is None and time.time() < fin:
                time.sleep(0.02)
            foto = drone_ws_rt.alert_photo(nombre_maquina)
    print("frame de la cámara reemplazada en last_frame:", canal.last_frame == falso if canal.last_frame else None,
          "| alert_photo usaría:", foto[:12] if foto else None)
    assert foto != falso



def test_r5a_05_distancia_desde_el_despegue():
    """R5A-05: con posición GPS del dron se mide desde ahí (como el simulador), no desde el home."""
    home = {"latitude": 21.16, "longitude": -86.85}
    despegue = {"latitude": 21.16 - 0.0063, "longitude": -86.85}          # ~700 m al sur del home
    puntos = [{"latitude": 21.16 + 0.0063 * 0.7, "longitude": -86.85}]    # ~1.2 km del despegue, ~490 m del home
    with pytest.raises(ValueError, match="from the drone"):
        drone_ws_rt.check_distances("sim", home, puntos, 1000.0, despegue)
    drone_ws_rt.check_distances("sim", home, [{"latitude": 21.16 - 0.002, "longitude": -86.85}], 1000.0, despegue)
