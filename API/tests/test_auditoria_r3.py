"""Pruebas de la auditoría R3 (R3A-01..05), tomadas del arnés del auditor independiente."""
import json
import time
from types import SimpleNamespace
import bcrypt
from Library import security_bm
from Routers_BM import drone_ws_rt
from conftest import token_usuario, pedir_token_maquina, nombre_maquina, clave_maquina

def auth(t):
    return {"Authorization": f"Bearer {t}"}

def crear_usuario(db, nombre, rol, password="clave-segura-1"):
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "date": "2026-11-17T00:00:00Z",
                        "password": security_bm.encode_password(password)})


# R3A-03: tras 30 fallos de una IP (bloqueo vencido), un login CORRECTO vuelve a bloquear la IP 60 s:
# reservar() cuenta el fallo provisional y fija bloqueado_hasta; exito() resta 1 al contador pero no
# deshace bloqueado_hasta mientras el contador siga >= 30. Antes de R2 un login correcto no tocaba la IP.
def test_r3a_03_login_correcto_no_bloquea_la_ip():
    lim = security_bm.limitador
    lim.reiniciar()
    hashed = bcrypt.hashpw(b"la-buena-123", bcrypt.gensalt(4)).decode()
    req = SimpleNamespace(client=SimpleNamespace(host="198.51.100.9"), headers={})
    ip = "198.51.100.9"
    for i in range(30):                 # 30 fallos con nombres distintos (typos, otro usuario del mismo NAT...)
        lim.fallo(ip, f"nombre{i}")
    lim.registro[(ip, None)][1] = 0.0   # el bloqueo de la IP ya venció
    assert lim.segundos_bloqueado(ip, "operador") == 0
    security_bm.autenticar_login(req, "operador", "la-buena-123", hashed)   # login correcto
    resto = lim.segundos_bloqueado(ip, "otro_operador")
    print("bloqueo de la IP tras un login correcto:", round(resto, 1), "s; contador IP:", lim.registro[(ip, None)][0])
    lim.reiniciar()
    assert resto == 0


# R3A-01: rotar la clave de la máquina no corta su /ws/machine abierto, y esa sesión vieja (viva)
# impide que el dron legítimo con la clave nueva se conecte ("Already connected", L2-08)
def test_r3a_01_rotar_clave_corta_ws_viejo(cliente, db):
    security_bm.limitador.reiniciar()
    viejo = pedir_token_maquina(cliente, nombre_maquina)
    o5 = token_usuario()
    try:
        with cliente.websocket_connect("/ws/machine") as ws_viejo:
            ws_viejo.send_text(json.dumps({"token": viejo}))
            assert ws_viejo.receive_json()["tipo"] == "auth_ok"
            r = cliente.patch("/machine_rt/update_machine_password", headers=auth(o5),
                              json={"password_actual": "clave-panel-123", "number": 1, "password": "clave-rotada-123"})
            assert r.status_code == 200, r.text
            ws_viejo.send_text(json.dumps({"tipo": "telemetria", "datos": {}}))   # sigue "vivo"
            time.sleep(0.2)
            sigue = nombre_maquina in drone_ws_rt.manager.drones
            nuevo = cliente.post("/machine_rt/token_machine",
                                 data={"username": nombre_maquina, "password": "clave-rotada-123"}).json()["token"]
            with cliente.websocket_connect("/ws/machine") as ws_nuevo:
                ws_nuevo.send_text(json.dumps({"token": nuevo}))
                resp = ws_nuevo.receive_json()
            print("sesión con token viejo sigue registrada:", sigue, "| dron con clave nueva recibe:", resp)
    finally:
        db.machine_rt.user.update_one({"number": 1}, {"$set": {
            "password": security_bm.encode_password(clave_maquina), "token_version": 0}})
        security_bm.limitador.reiniciar()
    assert resp.get("tipo") == "auth_ok"


# R3A-02: con un token O5-1 robado (sin contraseña) se fabrican credenciales que sobreviven a las 24 h:
# máquinas nuevas o clave de una máquina existente, sin password_actual (R2A-01 solo cubrió usuarios)
def test_r3a_02_token_o5_robado_crea_credencial_de_maquina(cliente, db):
    security_bm.limitador.reiniciar()
    crear_usuario(db, "r3_o5", "O5-1")
    robado = token_usuario("r3_o5", "O5-1")
    db.machine_rt.user.delete_many({"name": "r3_intrusa"})
    alta = cliente.post("/machine_rt/new_machine_rt", headers=auth(robado),
                        json={"name": "r3_intrusa", "password": "clave-intrusa-1", "model": "esp32"})
    rot = cliente.patch("/machine_rt/update_machine_password", headers=auth(robado),
                        json={"number": 2, "password": "clave-intrusa-2"})
    login = cliente.post("/machine_rt/token_machine", data={"username": "r3_intrusa", "password": "clave-intrusa-1"})
    print("alta de máquina:", alta.status_code, "| rotar clave de máquina 2:", rot.status_code,
          "| login como la máquina nueva:", login.status_code)
    db.machine_rt.user.delete_many({"name": "r3_intrusa"})
    db.machine_rt.user.update_one({"number": 2}, {"$set": {
        "password": security_bm.encode_password(clave_maquina), "token_version": 0}})
    assert alta.status_code in (403, 422) and rot.status_code in (403, 422)


# R3A-05 (BAJO): el /ws del panel no vuelve a mirar "exp": una sesión abierta con un token que vence
# sigue mandando comandos indefinidamente (panel_watchdog solo revisa rol y token_version)
def test_r3a_05_ws_panel_con_token_vencido(cliente, db):
    from jose import jwt
    from datetime import datetime, timedelta, timezone
    ahora = datetime.now(timezone.utc)
    corto = jwt.encode({"name": "piloto_prueba", "role": "O5-1", "type": "user", "tv": 0, "iat": ahora,
                        "exp": ahora + timedelta(seconds=2)}, security_bm.secret_key, security_bm.algoticmo)
    with cliente.websocket_connect("/ws") as ws:
        ws.receive_json(); ws.receive_json()
        ws.send_text(json.dumps({"token": corto}))
        assert ws.receive_json()["message"] == "Password received"
        time.sleep(drone_ws_rt.panel_watch_s + 2.5)          # el token ya venció y pasó una vuelta del watchdog
        ws.send_text(json.dumps({"action": "pid_leer", "machine": "nadie"}))
        resp = ws.receive_json()
    print("comando con token vencido hace", drone_ws_rt.panel_watch_s, "s ->", resp)
    assert resp.get("message") in ("Unauthorized",) or "api_response" not in resp


# R3A-04 (BAJO): un O5 con token robado borra cuentas que no son O5 y cambia el perfil de otro O5 sin contraseña
def test_r3a_04_o5_robado_borra_y_edita_perfil(cliente, db):
    security_bm.limitador.reiniciar()
    crear_usuario(db, "r3_o5b", "O5-1")
    crear_usuario(db, "r3_o5c", "O5-1")
    crear_usuario(db, "r3_rol4", "4")
    robado = token_usuario("r3_o5b", "O5-1")
    perfil = cliente.patch("/user/update_user", headers=auth(robado),
                           json={"name": "r3_o5c", "email": "atacante@example.com"})
    borrar = cliente.delete("/user/by_name/r3_rol4", headers=auth(robado))
    print("editar perfil de otro O5:", perfil.status_code, "| borrar rol 4:", borrar.status_code)
    assert perfil.status_code in (403, 422) or borrar.status_code in (403, 422)


# R3A-07: el dron declara en estado_dron el rango de altitud de waypoint que acepta y la API rechaza el plan
# antes de crear la misión (antes la creaba, la mandaba y el simulador la rechazaba: 3–11 m frente a 0–122 m)
def test_r3a_07_rango_de_altitud_declarado(cliente, token_maquina, token_panel):
    from test_drone_ws import conectar_dron, conectar_panel, esperar, preparar_plan
    from test_auditoria_ws_misiones import pedir
    from conftest import nombre_maquina
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_json({"tipo": "estado_dron", "version": "SIM", "maquina": nombre_maquina,
                        "acciones": ["iniciar_mision"], "altitud_waypoint_m": [3, 11], "simulado": True})
        esperar(lambda: drone_ws_rt.manager.drones[nombre_maquina].altitude_range == (3.0, 11.0))
        plan = preparar_plan(cliente, dron)          # su primer waypoint va a 12 m
        respuesta = pedir(panel, "iniciar_mision", mision={"plan_number": plan})
        assert respuesta.startswith("Invalid fields: waypoint 1 altitude 12 m is outside the 3-11 m"), respuesta
        #Un rango sin sentido se ignora (como si no lo declarara)
        dron.send_json({"tipo": "estado_dron", "version": "SIM", "maquina": nombre_maquina,
                        "acciones": ["iniciar_mision"], "altitud_waypoint_m": [11, 3], "simulado": True})
        esperar(lambda: drone_ws_rt.manager.drones[nombre_maquina].altitude_range is None)
        assert pedir(panel, "iniciar_mision", mision={"plan_number": plan}) == "Enviado a 1 dron(es)"
