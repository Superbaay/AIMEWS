"""Arnés R4 (auditor independiente). Cada prueba que falla es un hallazgo R4A."""
import json
import threading
import time
from types import SimpleNamespace
import bcrypt
from Library import security_bm, ws_bm
from Routers_BM import drone_ws_rt, ota_rt
from conftest import token_usuario, pedir_token_maquina, nombre_maquina, nombre_maquina_2, clave_maquina

CLAVE_O5 = "clave-panel-123"


def auth(t):
    return {"Authorization": f"Bearer {t}"}


def crear_usuario(db, nombre, rol, password="clave-desconocida-9"):
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "date": "2026-11-17T00:00:00Z",
                        "password": security_bm.encode_password(password)})


def restaurar_maquina_2(db):
    db.machine_rt.user.delete_many({"$or": [{"number": 2}, {"name": nombre_maquina_2}]})
    db.machine_rt.user.insert_one({
        "name": nombre_maquina_2, "number": 2, "role": "4", "model": "simulador",
        "password": security_bm.encode_password(clave_maquina),
        "date_creation": "2026-11-17T00:00:00Z", "type": "machine"})


# R4A-01: con un token O5-1 robado (sin contraseña) se baja cualquier .bin subido: el firmware
# actual compila CONFIG_DRON_MACHINE_PASSWORD (y la del WiFi) en el .bin -> credencial del dron en claro.
def test_r4a_01_o5_robado_descarga_bin(cliente, db, tmp_path, monkeypatch):
    security_bm.limitador.reiniciar()
    monkeypatch.setattr(ota_rt, "upload_dir", tmp_path)
    secreto = b"\xe9" + b"\0" * 40 + b"CONFIG_DRON_MACHINE_PASSWORD=clave-del-dron"
    nombre = "0" * 32 + ".bin"
    (tmp_path / nombre).write_bytes(secreto)
    db.ota_firmware.delete_many({"number": 9901})
    db.ota_firmware.insert_one({"number": 9901, "version": "0.1.6", "size": len(secreto),
                                "sha256": ota_rt.sha256_archivo(tmp_path / nombre), "disk_name": nombre})
    crear_usuario(db, "r4_o5", "O5-1")
    robado = token_usuario("r4_o5", "O5-1")
    r = cliente.get("/ota/firmware/9901", headers=auth(robado))
    print("GET /ota/firmware con token O5 robado:", r.status_code, "| trae la clave:", b"clave-del-dron" in r.content)
    db.ota_firmware.delete_many({"number": 9901})
    assert r.status_code in (403, 422)


# R4A-02: PATCH /machine_rt/update_machine_rt (renombrar) sigue sin password_actual ni token_version.
# Con un token robado se intercambian nombres: la credencial de la máquina 2 pasa a llamarse como la 1.
def test_r4a_02_renombrar_maquina_sin_password(cliente, db):
    security_bm.limitador.reiniciar()
    crear_usuario(db, "r4_o5b", "O5-1")
    robado = token_usuario("r4_o5b", "O5-1")
    db.machine_rt.user.delete_many({"name": "r4_victima"})
    db.machine_rt.user.insert_one({"name": "r4_victima", "number": 9902, "role": "4", "model": "esp32",
                                   "password": security_bm.encode_password("clave-real-del-dron"),
                                   "date_creation": "2026-11-17T00:00:00Z", "type": "machine"})
    try:
        a = cliente.patch("/machine_rt/update_machine_rt", headers=auth(robado),
                          json={"number": 9902, "name": "r4_victima_x", "model": "esp32"})
        b = cliente.patch("/machine_rt/update_machine_rt", headers=auth(robado),
                          json={"number": 2, "name": "r4_victima", "model": "esp32"})
        login = cliente.post("/machine_rt/token_machine",
                             data={"username": "r4_victima", "password": clave_maquina})
        real = cliente.post("/machine_rt/token_machine",
                            data={"username": "r4_victima", "password": "clave-real-del-dron"})
        print("renombrar víctima:", a.status_code, "| renombrar máquina 2 al nombre de la víctima:", b.status_code,
              "| login 'r4_victima' con la clave de la 2:", login.status_code, "| dron real:", real.status_code)
    finally:
        db.machine_rt.user.delete_many({"number": 9902})
        restaurar_maquina_2(db)
        security_bm.limitador.reiniciar()
    assert a.status_code in (403, 422) and b.status_code in (403, 422)


# R4A-03: las máquinas nacen con token_version 0 (los usuarios ya no, main.py:206). Borrar y volver a
# crear una máquina con el mismo nombre (remedio natural si su clave se filtró) revive los tokens viejos.
def test_r4a_03_recrear_maquina_revive_tokens(cliente, db):
    security_bm.limitador.reiniciar()
    viejo = pedir_token_maquina(cliente, nombre_maquina_2)
    o5 = token_usuario()
    try:
        b = cliente.request("DELETE", "/machine_rt/delete_machine_rt", headers=auth(o5),
                            json={"number": 2, "password_actual": CLAVE_O5})
        assert b.status_code == 200, b.text
        c = cliente.post("/machine_rt/new_machine_rt", headers=auth(o5),
                         json={"name": nombre_maquina_2, "password": "clave-nueva-segura-1", "model": "esp32",
                               "password_actual": CLAVE_O5})
        assert c.status_code == 200, c.text
        with cliente.websocket_connect("/ws/machine") as ws:
            ws.send_text(json.dumps({"token": viejo}))
            resp = ws.receive_json()
        print("token de la máquina borrada, tras recrearla con otra clave:", resp)
    finally:
        restaurar_maquina_2(db)
        security_bm.limitador.reiniciar()
    assert resp.get("tipo") != "auth_ok"


# R4A-04: carrera nueva de R3A-01. El "await to_thread(machine_token_vigente, old.token)" entre leer
# manager.drones y escribirlo deja pasar DOS conexiones nuevas cuando la vieja tiene el token revocado:
# la primera queda huérfana (fuera del manager, nunca cerrada) y sigue publicando como ese dron.
def test_r4a_04_carrera_deja_conexion_huerfana(cliente, db, monkeypatch):
    security_bm.limitador.reiniciar()
    original = ws_bm.machine_token_vigente

    def lento(token):
        time.sleep(0.6)
        return original(token)

    viejo = pedir_token_maquina(cliente, nombre_maquina_2)
    resultados = {}
    try:
        with cliente.websocket_connect("/ws/machine") as ws_viejo:
            ws_viejo.send_text(json.dumps({"token": viejo}))
            assert ws_viejo.receive_json()["tipo"] == "auth_ok"
            db.machine_rt.user.update_one({"number": 2}, {"$inc": {"token_version": 1}})   # clave rotada
            nuevo = pedir_token_maquina(cliente, nombre_maquina_2)
            monkeypatch.setattr(ws_bm, "machine_token_vigente", lento)
            ws_viejo.send_text(json.dumps({"tipo": "telemetria", "datos": {}}))           # la vieja sigue "viva"
            time.sleep(0.1)
            abiertos = []

            def conectar(i):
                ctx = cliente.websocket_connect("/ws/machine")
                ws = ctx.__enter__()
                abiertos.append(ctx)
                ws.send_text(json.dumps({"token": nuevo}))
                resultados[i] = ws.receive_json()
                resultados[f"ws{i}"] = ws

            hilos = [threading.Thread(target=conectar, args=(i,)) for i in (1, 2)]
            for h in hilos:
                h.start()
            for h in hilos:
                h.join(10)
            monkeypatch.setattr(ws_bm, "machine_token_vigente", original)
            ok = [i for i in (1, 2) if resultados.get(i, {}).get("tipo") == "auth_ok"]
            # Evento de misión desde cada conexión aceptada: ¿llega a los paneles?
            panel_tok = token_usuario()
            with cliente.websocket_connect("/ws") as panel:
                panel.receive_json(); panel.receive_json()
                panel.send_text(json.dumps({"token": panel_tok}))
                assert panel.receive_json()["message"] == "Password received"
                for i in ok:
                    resultados[f"ws{i}"].send_text(json.dumps({"tipo": "autoprueba", "resultado": {"origen": i}}))
                vistos = set()
                fin = time.time() + 2
                while time.time() < fin and len(vistos) < len(ok):
                    m = panel.receive_json()
                    if m.get("tipo") == "autoprueba":
                        vistos.add(m["resultado"]["origen"])
            print("auth_ok:", ok, "| en el manager: 1 conexión | autoprueba recibida por el panel desde:", sorted(vistos))
            for ctx in abiertos:
                try:
                    ctx.__exit__(None, None, None)
                except Exception:  # noqa: S110 - la conexión de prueba ya pudo cerrarse
                    pass
    finally:
        restaurar_maquina_2(db)
        security_bm.limitador.reiniciar()
    assert len(ok) <= 1


# R4A-05: el contador por IP (30 fallos) suma CADA fallo, también los del mismo nombre que ya frena el
# contador por nombre. Un dron con la clave vieja (reintenta cada 60 s tras un 401, enlace_api.c:1674)
# acaba bloqueando el login de las personas que salen por la misma IP pública.
def test_r4a_05_dron_con_clave_vieja_bloquea_ip_de_operadores():
    lim = security_bm.limitador
    lim.reiniciar()
    ip = "203.0.113.50"
    req = SimpleNamespace(client=SimpleNamespace(host=ip), headers={})
    malo = bcrypt.hashpw(b"otra", bcrypt.gensalt(4)).decode()
    bueno = bcrypt.hashpw(b"la-del-operador", bcrypt.gensalt(4)).decode()
    fallos = 0
    for _ in range(40):                     # simula horas de reintentos: se salta cada bloqueo vencido
        for clave in list(lim.registro):
            lim.registro[clave][1] = 0.0
        try:
            security_bm.autenticar_login(req, "machine:kanan_01", "clave-vieja", malo)
        except Exception:
            fallos += 1
    try:
        security_bm.autenticar_login(req, "operador", "la-del-operador", bueno)
        estado = 200
    except Exception as e:
        estado = getattr(e, "status_code", e)
    print("fallos del dron:", fallos, "| contador IP:", lim.registro[(ip, None)][0],
          "| login correcto del operador desde la misma IP:", estado)
    lim.reiniciar()
    assert estado == 200



# R4A-06: con un token O5-1 robado y una cuenta propia de rol bajo, el atacante se sube a rol 4
# (control del dron: PARO, misiones, PID, probar_motor) sin contraseña: solo O5 pide password_actual.
def test_r4a_06_o5_robado_asciende_cuenta_propia_a_rol_4(cliente, db):
    security_bm.limitador.reiniciar()
    crear_usuario(db, "r4_o5c", "O5-1")
    crear_usuario(db, "r4_alumno", "1", password="clave-del-alumno-1")
    robado = token_usuario("r4_o5c", "O5-1")
    r = cliente.patch("/user/update_user_role", headers=auth(robado), json={"name": "r4_alumno", "role": "4"})
    login = cliente.post("/token", data={"username": "r4_alumno", "password": "clave-del-alumno-1"})
    rol = db.user.find_one({"name": "r4_alumno"}).get("role")
    print("ascender a rol 4 sin contraseña:", r.status_code, "| rol en la base:", rol, "| login:", login.status_code)
    db.user.delete_many({"name": {"$in": ["r4_o5c", "r4_alumno"]}})
    security_bm.limitador.reiniciar()
    assert r.status_code in (403, 422)



# R4A-07: el dron declara a cuántos metros del home acepta waypoints; la API rechaza antes de crear la misión
def test_r4a_07_distancia_declarada(cliente, token_maquina, token_panel):
    from test_drone_ws import conectar_dron, conectar_panel, esperar, preparar_plan, home_ejemplo
    from test_auditoria_ws_misiones import pedir
    lejos = [{"latitude": home_ejemplo["latitude"] + 0.0135, "longitude": home_ejemplo["longitude"]},   # ~1.5 km
             {"latitude": home_ejemplo["latitude"], "longitude": home_ejemplo["longitude"] + 0.0001},
             {"latitude": home_ejemplo["latitude"] + 0.0001, "longitude": home_ejemplo["longitude"]}]
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_json({"tipo": "estado_dron", "version": "SIM", "maquina": nombre_maquina,
                        "acciones": ["iniciar_mision"], "distancia_max_m": 1000, "simulado": True})
        esperar(lambda: drone_ws_rt.manager.drones[nombre_maquina].max_distance == 1000.0)
        plan = preparar_plan(cliente, dron, puntos=lejos)
        respuesta = pedir(panel, "iniciar_mision", mision={"plan_number": plan})
        assert respuesta.startswith("Invalid fields: waypoint 1 is 15") and "at most 1000 m" in respuesta, respuesta


# PROTOCOLO §7 (firmware R3F-06): el dron se reinicia y pierde la misión -> la API la marca interrumpida
def test_r3f_06_reinicio_del_dron_interrumpe_la_mision(cliente, db, token_maquina, token_panel):
    from test_drone_ws import conectar_dron, conectar_panel, esperar, preparar_plan, recibir_hasta
    from test_auditoria_ws_misiones import pedir, vaciar_escritor
    from Library import misiones_bm
    db.missions.update_many({"machine": nombre_maquina, "estado": {"$in": list(misiones_bm.estados_activos)}},
                            {"$set": {"estado": "terminada"}})
    estado = {"tipo": "estado_dron", "version": "1.0", "maquina": nombre_maquina, "acciones": ["iniciar_mision"],
              "arranque": "a1b2c3d4", "geocerca": {"activa": False}, "armado": False}
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_json(estado)
        esperar(lambda: (drone_ws_rt.manager.drones[nombre_maquina].state or {}).get("arranque") == "a1b2c3d4")
        plan = preparar_plan(cliente, dron)
        assert pedir(panel, "iniciar_mision", mision={"plan_number": plan}) == "Enviado a 1 dron(es)"
        numero = recibir_hasta(dron, "comando")["mision"]["mission_number"]
        dron.send_json({"tipo": "mision", "evento": "iniciada", "mission_number": numero, "mision": "seco"})
        vaciar_escritor(cliente)
        esperar(lambda: db.missions.find_one({"number": numero}).get("arranque") == "a1b2c3d4")
        #Misma corrida con su geocerca: nada cambia
        dron.send_json({**estado, "geocerca": {"activa": True, "mision": numero}})
        vaciar_escritor(cliente)
        assert db.missions.find_one({"number": numero})["estado"] == "en_curso"
        #Reinicio: arranque nuevo y sin geocerca
        dron.send_json({**estado, "arranque": "0badf00d"})
        vaciar_escritor(cliente)
        esperar(lambda: db.missions.find_one({"number": numero})["estado"] == "interrumpida")
        aviso = recibir_hasta(panel, "error")
        while "se reinició" not in aviso.get("detalle", ""):
            aviso = recibir_hasta(panel, "error")
        assert aviso["mission_number"] == numero
    assert db.missions.find_one({"number": numero})["motivo"] == misiones_bm.motivo_reinicio


def test_r3f_04_calibrar_max_con_bateria_desconectada(cliente, token_maquina, token_panel):
    from test_drone_ws import conectar_dron, conectar_panel, recibir_hasta
    from test_auditoria_ws_misiones import pedir
    with conectar_dron(cliente, token_maquina, acciones=("calibrar_esc",)) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        assert pedir(panel, "calibrar_esc", paso="min", bateria_desconectada=True).startswith("Invalid fields")
        assert pedir(panel, "calibrar_esc", paso="max", bateria_desconectada="si").startswith("Invalid fields")
        assert pedir(panel, "calibrar_esc", paso="max", bateria_desconectada=True) == "Enviado a 1 dron(es)"
        assert recibir_hasta(dron, "comando")["bateria_desconectada"] is True
