"""Auditoría R8 (API): un test por hallazgo R8A de la API. Cada uno fallaba antes de la corrección.
Mongo caído se imita con base_caida (igual que test_mongo_caido.py y test_auditoria_r7.py); el resto, mongomock.
Las revocaciones van por las rutas HTTP reales (las que usa el panel), no escribiendo en la base a mano."""
import asyncio
import threading
import tracemalloc

import pytest
from pymongo.errors import ServerSelectionTimeoutError
from starlette.websockets import WebSocketDisconnect

import main
from Library import db_bm, security_bm, ws_bm
from Routers_BM import engineer_log_rt, user_rt
from conftest import nombre_maquina, nombre_panel, pedir_token_maquina, token_usuario
from test_drone_ws import conectar_dron, conectar_panel

clave_o5 = "clave-panel-123"          # la de nombre_panel en conftest.py


def auth(t, **extra):
    return {"Authorization": f"Bearer {t}", **extra}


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


def leer_tipo(ws, tipo, segundos=1.0):
    for _ in range(20):
        m = leer(ws, segundos)
        if not isinstance(m, dict) or m.get("tipo") == tipo:
            return m
    return None


def crear_usuario(db, nombre, rol="4", tv=7):
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "token_version": tv,
                        "password": security_bm.encode_password("clave-usuario-123"), "date": "2026-11-17T00:00:00Z"})
    return security_bm.create_token(type("U", (), {"name": nombre, "role": rol, "type": "user", "token_version": tv})())


def panel_con_base_caida(cliente, token):
    """Primer mensaje después de mandar el token al /ws (la base ya está caída)."""
    with cliente.websocket_connect("/ws") as ws:
        ws.receive_json()
        ws.receive_json()
        ws.send_json({"token": token})
        return ws.receive_json()


# ============================================================ R8A-01 (usuarios)
@pytest.mark.parametrize("como", ["bajar_rol", "cambiar_clave", "borrar"])
def test_r8a01_revocado_por_http_no_entra_con_mongo_caido(cliente, db, monkeypatch, como):
    security_bm.limitador.reiniciar()
    nombre = f"r8_rev_{como}"
    tok = crear_usuario(db, nombre)
    o5 = token_usuario()
    #El usuario usa el panel: la caché de "Mongo caído" queda con (tv=7, rol 4)
    with conectar_panel(cliente, tok):
        pass
    assert security_bm.roles_confirmados[nombre][:2] == (7, "4")
    if como == "bajar_rol":
        r = cliente.patch("/user/update_user_role", headers=auth(o5),
                          json={"name": nombre, "role": "1", "password_actual": clave_o5})
    elif como == "cambiar_clave":
        r = cliente.patch("/user/update_user_password", headers=auth(o5),
                          json={"name": nombre, "password": "otra-clave-r8-456", "password_actual": clave_o5})
    else:
        r = cliente.delete(f"/user/by_name/{nombre}", headers=auth(o5, **{"X-Password-Actual": clave_o5}))
    assert r.status_code == 200, r.text
    #La caché ya sabe lo que se acaba de guardar
    assert security_bm.roles_confirmados[nombre][:2] == ((None, None) if como == "borrar" else
                                                         (8, "1" if como == "bajar_rol" else "4"))
    decodificado = security_bm.decodificar(tok)
    assert security_bm.rol_sin_base(decodificado) is None
    monkeypatch.setattr(db_bm, "db", base_caida())
    try:
        respuesta = panel_con_base_caida(cliente, tok)
    finally:
        monkeypatch.undo()
    assert respuesta == {"message": "Unauthorized"}


def test_r8a01_lectura_vieja_no_pisa_una_revocacion(db):
    """Una lectura de rol_efectivo que empezó ANTES de la revocación y termina después no deja el dato viejo."""
    nombre = "r8_carrera"
    crear_usuario(db, nombre)
    desde = security_bm.generacion_roles()              # rol_efectivo toma esto antes del find_one
    user_rt.invalidar_tokens(nombre, {"role": "1"})
    security_bm.recordar_rol(nombre, {"token_version": 7, "role": "4"}, desde)     # llega tarde, con lo de antes
    assert security_bm.roles_confirmados[nombre][:2] == (8, "1")
    #Una lectura que empezó después sí se guarda
    security_bm.recordar_rol(nombre, {"token_version": 9, "role": "2"}, security_bm.generacion_roles())
    assert security_bm.roles_confirmados[nombre][:2] == (9, "2")


def test_r8a01_palancas_sin_base_solo_con_rol_confirmado(cliente, db, monkeypatch):
    """El JWT que la base nunca confirmó sirve para el PARO, no para mover el dron."""
    security_bm.limitador.reiniciar()
    nunca_leido = token_usuario(nombre="r8_nunca_leido", rol="O5-1")
    security_bm.roles_confirmados.pop("r8_nunca_leido", None)
    t = pedir_token_maquina(cliente, nombre_maquina)
    with conectar_dron(cliente, t) as dron:
        monkeypatch.setattr(db_bm, "db", base_caida())
        try:
            with conectar_panel(cliente, nunca_leido) as panel:
                panel.send_json({"tipo": "comando", "action": "paro_emergencia", "machine": nombre_maquina})
                al_dron = leer_tipo(dron, "comando")
                assert isinstance(al_dron, dict) and al_dron.get("action") == "paro_emergencia", al_dron
                panel.send_json({"tipo": "control", "action": "movimiento", "machine": nombre_maquina,
                                 "ejes": {"potencia": 1.0, "guinada": 0, "cabeceo": 1.0, "alabeo": 0}})
                aviso = leer_tipo(panel, "control")
                assert isinstance(aviso, dict) and aviso["api_response"]["message"] == "Role insuficiente", aviso
                assert leer_tipo(dron, "control", 0.5) in (None, "SIN RESPUESTA")
        finally:
            monkeypatch.undo()


def test_r8a01_palancas_sin_base_con_rol_confirmado_siguen(cliente, db, monkeypatch):
    """Control: con el rol confirmado antes (mismo token_version) las palancas siguen llegando (R7A-01)."""
    security_bm.limitador.reiniciar()
    tok = crear_usuario(db, "r8_confirmado", rol="4", tv=3)
    t = pedir_token_maquina(cliente, nombre_maquina)
    with conectar_dron(cliente, t) as dron, conectar_panel(cliente, tok) as panel:
        monkeypatch.setattr(db_bm, "db", base_caida())
        try:
            panel.send_json({"tipo": "control", "action": "movimiento", "machine": nombre_maquina,
                             "ejes": {"potencia": 0.2, "guinada": 0, "cabeceo": 0, "alabeo": 0}})
            al_dron = leer_tipo(dron, "control")
            assert isinstance(al_dron, dict) and al_dron.get("tipo") == "control", al_dron
        finally:
            monkeypatch.undo()


# ============================================================ R8A-01 (máquinas)
def test_r8a01_maquina_rotada_renombrada_o_borrada_no_entra_con_mongo_caido(cliente, db, monkeypatch):
    security_bm.limitador.reiniciar()
    o5 = token_usuario()
    db.machine_rt.user.delete_many({"name": {"$in": ["r8_maq", "r8_maq_b"]}})
    r = cliente.post("/machine_rt/new_machine_rt", headers=auth(o5),
                     json={"name": "r8_maq", "password": "clave-maq-r8-123", "model": "sim", "password_actual": clave_o5})
    assert r.status_code == 200, r.text
    numero = r.json()["number"]
    t_viejo = cliente.post("/machine_rt/token_machine",
                           data={"username": "r8_maq", "password": "clave-maq-r8-123"}).json()["token"]
    with cliente.websocket_connect("/ws/machine") as ws:     # la API lo lee: caché con su tv
        ws.send_json({"token": t_viejo})
        assert ws.receive_json().get("tipo") == "auth_ok"
    r = cliente.patch("/machine_rt/update_machine_password", headers=auth(o5),
                      json={"number": numero, "password": "clave-maq-r8-456", "password_actual": clave_o5})
    assert r.status_code == 200, r.text
    assert not ws_bm.machine_token_sin_base(security_bm.decodificar(t_viejo))
    monkeypatch.setattr(db_bm, "db", base_caida())
    monkeypatch.setattr(ws_bm, "db", base_caida())
    try:
        with cliente.websocket_connect("/ws/machine") as ws:
            ws.send_json({"token": t_viejo})
            respuesta = ws.receive_json()
    finally:
        monkeypatch.undo()
    assert respuesta.get("tipo") != "auth_ok", respuesta
    #Renombrar: el token con el nombre viejo tampoco entra sin base
    t_nuevo = cliente.post("/machine_rt/token_machine",
                           data={"username": "r8_maq", "password": "clave-maq-r8-456"}).json()["token"]
    assert ws_bm.machine_token_current(security_bm.decodificar(t_nuevo))
    r = cliente.patch("/machine_rt/update_machine_rt", headers=auth(o5),
                      json={"number": numero, "name": "r8_maq_b", "model": "sim", "password_actual": clave_o5})
    assert r.status_code == 200, r.text
    assert not ws_bm.machine_token_sin_base(security_bm.decodificar(t_nuevo))
    #Borrar: el token del nombre nuevo tampoco
    t_b = cliente.post("/machine_rt/token_machine",
                       data={"username": "r8_maq_b", "password": "clave-maq-r8-456"}).json()["token"]
    assert ws_bm.machine_token_current(security_bm.decodificar(t_b))
    r = cliente.delete(f"/machine_rt/by_number/{numero}", headers=auth(o5, **{"X-Password-Actual": clave_o5}))
    assert r.status_code == 200, r.text
    assert not ws_bm.machine_token_sin_base(security_bm.decodificar(t_b))


# ============================================================ R8A-02 / R8A-03 (cuerpos)
def llamar(scope, total, trozo=65536, prefijo=b"", sufijo=b""):
    """Llama a main.app directo con un cuerpo que se genera a demanda; cuenta cuántos bytes pidió la app."""
    estado = {"leido": 0, "status": None}
    cuerpo_restante = [prefijo] if prefijo else []

    async def receive():
        if cuerpo_restante:
            pre = cuerpo_restante.pop()
            estado["leido"] += len(pre)
            return {"type": "http.request", "body": pre, "more_body": True}
        if estado["leido"] < total:
            n = min(trozo, total - estado["leido"])
            estado["leido"] += n
            return {"type": "http.request", "body": b"A" * n, "more_body": True}
        if not estado.get("fin"):
            estado["fin"] = True
            estado["leido"] += len(sufijo)
            return {"type": "http.request", "body": sufijo, "more_body": False}
        await asyncio.sleep(3600)

    async def send(m):
        if m["type"] == "http.response.start":
            estado["status"] = m["status"]

    async def correr():
        await asyncio.wait_for(main.app(scope, receive, send), 60)
    tracemalloc.start()
    asyncio.run(correr())
    estado["pico_MB"] = round(tracemalloc.get_traced_memory()[1] / 1e6, 1)
    tracemalloc.stop()
    return estado


def un_scope(ruta, cabeceras, query=b""):
    return {"type": "http", "asgi": {"version": "3.0"}, "http_version": "1.1", "method": "POST", "scheme": "http",
            "path": ruta, "raw_path": ruta.encode(), "query_string": query, "root_path": "",
            "headers": [(k.lower().encode(), v.encode()) for k, v in cabeceras.items()],
            "client": ("203.0.113.9", 5555), "server": ("127.0.0.1", 8001)}


tam = 5_000_000


@pytest.mark.parametrize("ruta", ["/machine_telemetry_rt/mision", "/user", "/mission_plans"])
@pytest.mark.parametrize("con_largo", [True, False])
def test_r8a02_multipart_en_ruta_json_con_tope(cliente, ruta, con_largo):
    tok = token_usuario(nombre="r8_no_existe", rol="1")        # solo la firma vale: el usuario no existe
    cab = {"content-type": "multipart/form-data; boundary=x", "authorization": f"Bearer {tok}"}
    cab.update({"content-length": str(tam)} if con_largo else {"transfer-encoding": "chunked"})
    s = llamar(un_scope(ruta, cab), tam)
    assert s["status"] == 413, s
    assert s["leido"] <= main.max_cuerpo_bytes + 65536, s
    if con_largo:
        assert s["leido"] == 0, s


@pytest.mark.parametrize("ruta", ["/token", "/machine_rt/token_machine"])
@pytest.mark.parametrize("con_largo", [True, False])
def test_r8a03_login_sin_token_no_lee_cuerpos_grandes(cliente, ruta, con_largo):
    b = "r8frontera"
    pre = (f"--{b}\r\nContent-Disposition: form-data; name=\"username\"\r\n\r\nnadie_r8\r\n"
           f"--{b}\r\nContent-Disposition: form-data; name=\"password\"\r\n\r\nx\r\n"
           f"--{b}\r\nContent-Disposition: form-data; name=\"f\"; filename=\"a.bin\"\r\n"
           f"Content-Type: application/octet-stream\r\n\r\n").encode()
    suf = f"\r\n--{b}--\r\n".encode()
    cab = {"content-type": f"multipart/form-data; boundary={b}"}
    cab.update({"content-length": str(len(pre) + tam + len(suf))} if con_largo else {"transfer-encoding": "chunked"})
    s = llamar(un_scope(ruta, cab), tam + len(pre), prefijo=pre, sufijo=suf)
    assert s["status"] == 413, s
    assert s["leido"] <= main.max_login_bytes + len(pre) + 65536, s
    if con_largo:
        assert s["leido"] == 0, s


def test_r8a03_login_normal_sigue(cliente):
    security_bm.limitador.reiniciar()
    assert cliente.post("/token", data={"username": nombre_panel, "password": clave_o5}).status_code == 200
    r = cliente.post("/machine_rt/token_machine", data={"username": nombre_maquina, "password": "clave-de-prueba-123"})
    assert r.status_code == 200, r.text


def test_r8a02_evidencia_corta_en_stream_un_content_length_falso(cliente, db, monkeypatch):
    """La subida de evidencia conserva su tope propio, y un Content-Length menor que el cuerpo real se corta
    al pasar ese tope (antes el middleware dejaba pasar el multipart sin contar)."""
    security_bm.limitador.reiniciar()
    monkeypatch.setattr(engineer_log_rt, "max_size", 200_000)
    monkeypatch.setattr(engineer_log_rt, "margen_multipart", 1000)
    db.engineer_log.delete_many({"number": 880})
    db.engineer_log.insert_one({"number": 880, "name": "r8", "evidence": []})
    b = "r8e"
    pre = (f"--{b}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"a.png\"\r\n"
           f"Content-Type: image/png\r\n\r\n").encode()
    cab = {"content-type": f"multipart/form-data; boundary={b}", "content-length": "1000",
           "authorization": f"Bearer {token_usuario()}"}
    s = llamar(un_scope("/engineer_log/evidence", cab, query=b"number=880"), 3_000_000, prefijo=pre)
    assert s["status"] == 413, s
    assert s["leido"] <= 201_000 + 65536 + len(pre), s
    #Declarado por encima del tope: 413 sin leer nada
    cab["content-length"] = str(10_000_000)
    s = llamar(un_scope("/engineer_log/evidence", cab, query=b"number=880"), 3_000_000, prefijo=pre)
    assert s["status"] == 413 and s["leido"] == 0, s
    db.engineer_log.delete_many({"number": 880})


def test_r8a02_ota_conserva_su_tope_mayor(cliente):
    """El firmware OTA (hasta 4 MB) no queda con el tope de 1 MB: el middleware lo deja pasar a la ruta."""
    from Routers_BM import ota_rt
    assert main.rutas_multipart["/ota/upload"]() == ota_rt.max_size + ota_rt.margen_multipart > main.max_cuerpo_bytes
    lim, en_stream = main.limitar_cuerpo(None).tope("/ota/upload", b"multipart/form-data")
    assert en_stream and lim > main.max_cuerpo_bytes
    #Cualquier otra ruta con multipart: el tope general
    assert main.limitar_cuerpo(None).tope("/user", b"multipart/form-data") == (main.max_cuerpo_bytes, False)
    assert main.limitar_cuerpo(None).tope("/token", b"multipart/form-data") == (main.max_login_bytes, False)
