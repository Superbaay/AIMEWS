"""Auditoría R9 (API): un test por hallazgo R9A de la API (R9A-02 reabrir alertas, R9A-03 vigilantes con Mongo
caído, R9A-04 acciones sin rol confirmado, R9A-09 "pid" del dron). Cada uno fallaba antes de la corrección (salvo
los de regresión, marcados). Mongo caído se imita con base_caida; el resto, mongomock (nunca la base "SAMATI")."""
import json
import threading
import time
from types import SimpleNamespace

import pytest
from pymongo.errors import ServerSelectionTimeoutError
from starlette.websockets import WebSocketDisconnect

from Library import db_bm, security_bm, ws_bm
from Routers_BM import camera_rt, drone_ws_rt, user_rt
from conftest import nombre_maquina, pedir_token_maquina
from test_drone_ws import conectar_dron, esperar, pid_ejemplo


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


def leer_hasta(ws, pred, segundos=1.0, n=20):
    """Primer mensaje que cumple pred, un cierre ("CIERRE ...") o None si no llega."""
    for _ in range(n):
        m = leer(ws, segundos)
        if not isinstance(m, dict):
            return None if m == "SIN RESPUESTA" else m
        if pred(m):
            return m
    return None


def crear_usuario(db, nombre, rol="4", tv=7):
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "token_version": tv,
                        "password": security_bm.encode_password("clave-usuario-123"), "date": "2026-11-17T00:00:00Z"})
    return security_bm.create_token(SimpleNamespace(name=nombre, role=rol, type="user", token_version=tv))


def abrir_panel(cliente, tok):
    ws = cliente.websocket_connect("/ws").__enter__()
    ws.receive_json()
    ws.receive_json()
    ws.send_json({"token": tok})
    assert ws.receive_json() == {"message": "Password received"}
    return ws


def cerrar(ws):
    try:
        ws.__exit__(None, None, None)
    except Exception:  # noqa: BLE001, S110 - la API ya lo cerró
        pass


# ============================================================ R9A-03: vigilantes con Mongo caído
@pytest.mark.parametrize("como", ["bajar_rol", "cambiar_clave", "borrar"])
def test_r9a03_panel_revocado_se_cierra_con_mongo_caido(cliente, db, monkeypatch, como):
    nombre = f"r9_vigilado_{como}"
    tok = crear_usuario(db, nombre, "4", 5)
    monkeypatch.setattr(drone_ws_rt, "panel_watch_s", 0.2)
    t = pedir_token_maquina(cliente, nombre_maquina)
    with conectar_dron(cliente, t) as dron:
        ws = abrir_panel(cliente, tok)
        if como == "bajar_rol":
            user_rt.invalidar_tokens(nombre, {"role": "1"})
        elif como == "cambiar_clave":
            user_rt.invalidar_tokens(nombre, {"password": "x"})
        else:
            db.user.delete_one({"name": nombre})
            security_bm.recordar_rol(nombre, None)          # lo que hace borrar_usuario
        monkeypatch.setattr(db_bm, "db", base_caida())
        try:
            aviso = leer_hasta(ws, lambda m: "message" in m, 1.0, 10)
            #Tras el aviso el vigilante cierra el socket (1008): ya no queda nada que reciba telemetría
            dron.send_json({"tipo": "telemetria", "datos": {"lat": 19.4}})
            despues = leer_hasta(ws, lambda m: False, 1.0, 10)
        finally:
            monkeypatch.setattr(db_bm, "db", db)
            cerrar(ws)
    print(f"\n[{como}] aviso: {aviso} | después: {despues}")
    assert isinstance(aviso, dict) and aviso["message"] in ("Unauthorized", "Role insuficiente")
    assert despues == "CIERRE 1008"


def test_r9a03_regresion_panel_confirmado_sigue_abierto_con_mongo_caido(cliente, db, monkeypatch):
    """La caída sola no expulsa a nadie (R7A-01): un panel confirmado y no revocado sigue recibiendo."""
    nombre = "r9_sigue"
    tok = crear_usuario(db, nombre, "4", 2)
    monkeypatch.setattr(drone_ws_rt, "panel_watch_s", 0.2)
    t = pedir_token_maquina(cliente, nombre_maquina)
    with conectar_dron(cliente, t) as dron:
        ws = abrir_panel(cliente, tok)
        monkeypatch.setattr(db_bm, "db", base_caida())
        try:
            time.sleep(0.7)                                    # varias vueltas del vigilante
            dron.send_json({"tipo": "telemetria", "datos": {"lat": 19.4}})
            m = leer_hasta(ws, lambda m: m.get("tipo") == "telemetria" or "message" in m, 1.0, 10)
        finally:
            monkeypatch.setattr(db_bm, "db", db)
            cerrar(ws)
    assert isinstance(m, dict) and m.get("tipo") == "telemetria", m


def test_r9a03_visor_revocado_se_cierra_con_mongo_caido(cliente, db, monkeypatch):
    nombre = "r9_visor"
    tok = crear_usuario(db, nombre, "4", 3)
    monkeypatch.setattr(camera_rt, "role_check_s", 0.2)
    with cliente.websocket_connect("/camera_rt/ws/view") as visor:
        visor.send_text(json.dumps({"token": tok, "machine": nombre_maquina}))
        primero = visor.receive_json()
        assert primero.get("type") != "error", primero
        user_rt.invalidar_tokens(nombre, {"role": "1"})        # bajado de rol por HTTP: la caché lo sabe
        monkeypatch.setattr(db_bm, "db", base_caida())
        try:
            fin = leer_hasta(visor, lambda m: m.get("type") == "error", 1.0, 10)
        finally:
            monkeypatch.setattr(db_bm, "db", db)
    print("\nvisor revocado con Mongo caído:", fin)
    assert fin is not None and (fin == "CIERRE 1008" or fin.get("message") == "Role insuficiente")


def test_r9a03_dron_con_clave_rotada_se_corta_con_mongo_caido(cliente, db, monkeypatch):
    t = pedir_token_maquina(cliente, nombre_maquina)
    tv = security_bm.decodificar(t).get("tv") or 0
    monkeypatch.setattr(ws_bm, "machine_watch_s", 0.2)
    real = ws_bm.db
    try:
        with conectar_dron(cliente, t) as dron:
            #Rotación por HTTP justo antes de la caída: update_machine_password deja esto en la caché
            ws_bm.recordar_maquina(nombre_maquina, {"token_version": tv + 1})
            monkeypatch.setattr(ws_bm, "db", base_caida())
            fin = leer_hasta(dron, lambda m: False, 1.0, 5)
            monkeypatch.setattr(ws_bm, "db", real)
    finally:
        monkeypatch.setattr(ws_bm, "db", real)
        ws_bm.recordar_maquina(nombre_maquina, db.machine_rt.user.find_one({"name": nombre_maquina}))
    print("\ndron con la clave rotada, Mongo caído:", fin)
    assert fin == "CIERRE 1008"
    esperar(lambda: drone_ws_rt.manager.drones.get(nombre_maquina) is None)


# ============================================================ R9A-04: sin base, JWT nunca confirmado
@pytest.mark.parametrize("accion", ["regresar_casa", "mantener_posicion", "abortar_mision"])
def test_r9a04_jwt_nunca_confirmado_no_mueve_el_dron(cliente, db, monkeypatch, accion):
    nombre = f"r9_nunca_{accion}"
    tok = crear_usuario(db, nombre, "4", 3)
    security_bm.roles_confirmados.pop(nombre, None)        # API recién arrancada durante la caída
    t = pedir_token_maquina(cliente, nombre_maquina)
    with conectar_dron(cliente, t) as dron:
        monkeypatch.setattr(db_bm, "db", base_caida())
        try:
            ws = cliente.websocket_connect("/ws").__enter__()
            ws.receive_json()
            ws.receive_json()
            ws.send_json({"token": tok})
            assert ws.receive_json() == {"message": "Password received"}
            ws.send_json({"tipo": "comando", "action": accion, "machine": nombre_maquina})
            resp = leer_hasta(ws, lambda m: m.get("tipo") == "comando")
            #El PARO, desarmar y aterrizar sí llegan con el mismo token. Si la acción de arriba hubiera llegado al
            #dron, sería el primer comando que lee (sin lecturas con plazo vencido que se coman mensajes)
            llegan = []
            for segura in ("paro_emergencia", "desarmar", "aterrizar"):
                ws.send_json({"tipo": "comando", "action": segura, "machine": nombre_maquina})
                llegan.append(leer_hasta(dron, lambda m: m.get("tipo") == "comando"))
        finally:
            monkeypatch.setattr(db_bm, "db", db)
            cerrar(ws)
    print(f"\n{accion}: panel={resp} | seguras={[m and m.get('action') for m in llegan]}")
    assert resp["api_response"]["message"] == "Role insuficiente"
    assert accion not in [m and m.get("action") for m in llegan]
    assert [m and m.get("action") for m in llegan] == ["paro_emergencia", "desarmar", "aterrizar"]


def test_r9a04_regresion_rol_confirmado_si_manda_regresar_casa(cliente, db, monkeypatch):
    nombre = "r9_confirmado_rtl"
    tok = crear_usuario(db, nombre, "4", 3)
    t = pedir_token_maquina(cliente, nombre_maquina)
    with conectar_dron(cliente, t) as dron:
        ws = abrir_panel(cliente, tok)                     # Mongo arriba: la base confirma el rol
        monkeypatch.setattr(db_bm, "db", base_caida())
        try:
            ws.send_json({"tipo": "comando", "action": "regresar_casa", "machine": nombre_maquina})
            al_dron = leer_hasta(dron, lambda m: m.get("tipo") == "comando")
        finally:
            monkeypatch.setattr(db_bm, "db", db)
            cerrar(ws)
    assert al_dron and al_dron.get("action") == "regresar_casa"


# ============================================================ R9A-09: "pid" del dron
#El primer caso (alabeo válido + "__proto__") ya no se tira entero desde R10A-03: se reenvía solo alabeo
#(test_auditoria_r10.py::test_r10a_03_eje_desconocido_se_quita_y_el_resto_llega)
@pytest.mark.parametrize("pid", [
    '{"constructor":{"kp":1,"ki":0,"kd":0}}',
    '{"prototype":{"kp":1,"ki":0,"kd":0}}',
    '{"eje_raro":{"kp":1,"ki":0,"kd":0}}',
    '{"alabeo":{"kp":NaN,"ki":0,"kd":0}}',
    '{"alabeo":{"kp":1e999,"ki":0,"kd":0}}',
    '{"alabeo":{"kp":true,"ki":0,"kd":0}}',
    '{"alabeo":{"kp":1,"ki":0,"kd":0,"__proto__":{"x":1}}}',
    '{}',
    '[1,2]',
])
def test_r9a09_pid_invalido_del_dron_no_llega_al_panel(cliente, db, token_maquina, token_panel, pid):
    from test_drone_ws import conectar_panel
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_text('{"tipo":"pid","pid":' + pid + ',"guardado":true}')
        dron.send_json({"tipo": "pid", "pid": {"alabeo": {"kp": 2, "ki": 0, "kd": 0}}})   # marcador válido
        m = leer_hasta(panel, lambda m: m.get("tipo") == "pid")
    print("\nprimer pid que recibe el panel:", m)
    assert m["pid"] == {"alabeo": {"kp": 2, "ki": 0, "kd": 0}}


def test_r9a09_regresion_pid_valido_v1m_llega_limpio(cliente, db, token_maquina, token_panel):
    from test_drone_ws import conectar_panel
    pid = {"alabeo": {"kp": 0.002, "ki": 0, "kd": 0}, "nivel_alabeo": {"kp": 3, "ki": 0, "kd": 0},
           "nivel_cabeceo": {"kp": 3, "ki": 0, "kd": 0}}
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_json({"tipo": "pid", "pid": pid, "guardado": True})
        m = leer_hasta(panel, lambda m: m.get("tipo") == "pid")
    assert m == {"tipo": "pid", "pid": pid, "guardado": True, "machine": nombre_maquina}


def test_r9a09_comando_pid_del_panel_con_eje_fuera_de_lista(cliente, db, token_maquina, token_panel):
    from test_drone_ws import comando, conectar_panel
    with conectar_dron(cliente, token_maquina), conectar_panel(cliente, token_panel) as panel:
        malo = comando(panel, "pid", pid={"__proto__": {"kp": 1, "ki": 0, "kd": 0}})
        bueno = comando(panel, "pid", pid=pid_ejemplo)
    assert malo["api_response"]["message"].startswith("Invalid fields")
    assert bueno["api_response"]["message"].startswith("Enviado")
    assert drone_ws_rt.pid_axes >= set(pid_ejemplo)


# ============================================================ R9A-02: reabrir una alerta
def test_r9a02_reabrir_alerta_con_rol_4_y_no_con_rol_3(cliente, db):
    numero = 990001
    db.alerts.delete_many({"number": numero})
    db.alerts.insert_one({"number": numero, "estado": "descartada", "atendida_por": "alguien",
                          "fecha_atencion": "2026-12-01T00:00:00Z", "machine": nombre_maquina, "mission_number": 1})
    t3 = crear_usuario(db, "r9_rol3", "3", 1)
    t4 = crear_usuario(db, "r9_rol4", "4", 1)
    try:
        r3 = cliente.patch(f"/alerts/{numero}", headers={"Authorization": "Bearer " + t3}, json={"estado": "pendiente"})
        assert r3.status_code == 403
        assert db.alerts.find_one({"number": numero})["estado"] == "descartada"
        r4 = cliente.patch(f"/alerts/{numero}", headers={"Authorization": "Bearer " + t4}, json={"estado": "pendiente"})
        assert r4.status_code == 200, r4.text
        doc = db.alerts.find_one({"number": numero})
        assert doc["estado"] == "pendiente" and doc["atendida_por"] is None and doc["fecha_atencion"] is None
        pendientes = cliente.get("/alerts?estado=pendiente", headers={"Authorization": "Bearer " + t4}).json()
        assert numero in [a["number"] for a in pendientes]
    finally:
        db.alerts.delete_many({"number": numero})
