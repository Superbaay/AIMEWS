"""
Pruebas del dron v1 mejorado (máquina v1m_01) en Routers_BM/drone_ws_rt.py.
Contrato: enbedded/Dron/PROTOCOLO.md §3-§4 y plan Plan_dron_v1_mejorado.md sección 6.

Lo que se comprueba, y por qué importa:
    - armar / paro_emergencia / probar_motor llegan SOLO al dron indicado y solo con rol 4 / O5-1:
      un "armar" que llega al dron equivocado puede hacer girar hélices que nadie está mirando.
    - Sin "machine" se rechazan (ninguna de estas acciones es broadcast).
    - Un dron que no declara la acción en estado_dron no la recibe.
    - Los campos nuevos (motor, us, paso, tabla_empuje) se validan con mensajes claros.
    - "empuje" del dron llega al panel.
"""
import json
import time

import pytest

from conftest import nombre_maquina, nombre_maquina_2, nombre_panel, token_usuario
from Routers_BM import drone_ws_rt
from test_drone_ws import comando, conectar_dron, conectar_panel, recibir_hasta

#Lo que declara el firmware v1m en estado_dron (PROTOCOLO.md §2.1)
acciones_v1m = ("armar", "desarmar", "paro_emergencia", "modo", "pid", "pid_leer", "iniciar_autoprueba",
                "probar_motor", "calibrar_esc", "empuje_guardar", "empuje_leer", "ota")
acciones_banco = ("probar_motor", "calibrar_esc", "empuje_guardar", "empuje_leer")
tabla_ejemplo = [[0, 60.5, 130, 210, 300, 390, 470, 540] for _ in range(4)]
#Campos mínimos de cada acción para que la API la reenvíe
campos_minimos = {
    "probar_motor": {"motor": 1, "us": 1100},
    "calibrar_esc": {"paso": "max"},
    "empuje_guardar": {"tabla_empuje": tabla_ejemplo},
}


def comando_a(ws, maquina, action, **campos):
    ws.send_json({"tipo": "comando", "action": action, "machine": maquina, **campos})
    return recibir_hasta(ws, "comando")


def sin_mensajes_pendientes(dron, panel, maquina=nombre_maquina):
    """El WebSocket de prueba no tiene "recibir con tiempo límite": para demostrar que a un dron
    NO le llegó nada se le manda después un comando válido y se comprueba que es lo PRIMERO que
    recibe."""
    assert comando_a(panel, maquina, "desarmar")["api_response"] == {"message": "Enviado a 1 dron(es)"}
    assert dron.receive_json() == {"tipo": "comando", "action": "desarmar", "from": nombre_panel}


# ---------------------------------------------------------------------------
# Listas de la API
# ---------------------------------------------------------------------------
def test_listas_nuevas():
    assert set(acciones_banco) <= drone_ws_rt.drone_actions
    assert not set(acciones_banco) & drone_ws_rt.broadcast_actions
    assert {"armar", "paro_emergencia"}.isdisjoint(drone_ws_rt.broadcast_actions)
    assert "empuje" in drone_ws_rt.drone_types


# ---------------------------------------------------------------------------
# Solo al dron indicado
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("accion", ["armar", "paro_emergencia", "probar_motor"])
def test_llega_solo_al_dron_indicado(cliente, token_maquina, token_maquina_2, token_panel, accion):
    campos = campos_minimos.get(accion, {})
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_dron(cliente, token_maquina_2, acciones=acciones_v1m, nombre=nombre_maquina_2) as dron_2, \
            conectar_panel(cliente, token_panel) as panel:
        respuesta = comando_a(panel, nombre_maquina_2, accion, **campos)
        assert respuesta["api_response"] == {"message": "Enviado a 1 dron(es)"}
        texto = dron_2.receive_text()
        assert texto.startswith('{"tipo": "comando"')
        assert json.loads(texto) == {"tipo": "comando", "action": accion, "from": nombre_panel, **campos}
        #Al otro dron no le llegó: lo primero que recibe es el desarmar que se le manda a él
        sin_mensajes_pendientes(dron, panel)


@pytest.mark.parametrize("accion", ["armar", "paro_emergencia", *acciones_banco])
def test_sin_machine_se_rechaza(cliente, token_maquina, token_panel, accion):
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        for maquina in (None, "", 7):
            mensaje = {"tipo": "comando", "action": accion, **campos_minimos.get(accion, {})}
            if maquina is not None:
                mensaje["machine"] = maquina
            panel.send_json(mensaje)
            assert recibir_hasta(panel, "comando")["api_response"] == {"message": "Falta machine"}
        sin_mensajes_pendientes(dron, panel)


def test_maquina_que_no_esta_conectada(cliente, token_maquina, token_panel):
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        assert comando_a(panel, "otro_dron", "armar")["api_response"] == {"message": "Ningún dron conectado"}
        sin_mensajes_pendientes(dron, panel)


# ---------------------------------------------------------------------------
# Solo con rol permitido (4 / O5-1)
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("rol", ["4", "O5-1"])
def test_roles_permitidos(cliente, db, token_maquina, rol):
    nombre = f"piloto_rol_{rol}"
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "password": "x", "date": "2026-11-27"})
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_usuario(nombre=nombre, rol=rol)) as panel:
        for accion in ("armar", "paro_emergencia", "probar_motor"):
            campos = campos_minimos.get(accion, {})
            assert comando_a(panel, nombre_maquina, accion, **campos)["api_response"] == \
                {"message": "Enviado a 1 dron(es)"}
            assert dron.receive_json() == {"tipo": "comando", "action": accion, "from": nombre, **campos}


@pytest.mark.parametrize("rol", ["1", "2", "3"])
def test_roles_no_permitidos_ni_conectan(cliente, rol):
    with cliente.websocket_connect("/ws") as ws:
        ws.receive_json(), ws.receive_json()
        ws.send_json({"token": token_usuario(rol=rol)})
        assert ws.receive_json() == {"message": "Unauthorized"}


def test_rol_bajado_en_la_base_deja_de_mandar(cliente, db, token_maquina):
    """El token dura 24 h: si en la base se le baja el rol, armar y paro dejan de reenviarse."""
    nombre = "piloto_degradado"
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": "O5-1", "type": "user", "password": "x", "date": "2026-11-27"})
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_usuario(nombre=nombre)) as panel:
        db.user.update_one({"name": nombre}, {"$set": {"role": "3"}})
        for accion in ("armar", "probar_motor"):
            respuesta = comando_a(panel, nombre_maquina, accion, **campos_minimos.get(accion, {}))
            assert respuesta["api_response"] == {"message": "Role insuficiente"}
        db.user.update_one({"name": nombre}, {"$set": {"role": "O5-1"}})
        assert comando_a(panel, nombre_maquina, "desarmar")["api_response"] == {"message": "Enviado a 1 dron(es)"}
        assert dron.receive_json()["action"] == "desarmar"      # nada de lo anterior llegó


# ---------------------------------------------------------------------------
# Acciones declaradas
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("accion", ["armar", "paro_emergencia", *acciones_banco])
def test_dron_sin_la_accion_no_la_recibe(cliente, token_maquina, token_panel, accion):
    declaradas = tuple(a for a in acciones_v1m if a not in (accion, "desarmar")) + ("desarmar",)
    with conectar_dron(cliente, token_maquina, acciones=declaradas) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        respuesta = comando(panel, accion, **campos_minimos.get(accion, {}))
        assert respuesta["api_response"] == {"message": f"El dron {nombre_maquina} no admite {accion}"}
        sin_mensajes_pendientes(dron, panel)


def test_firmware_sin_lista_no_recibe_el_banco(cliente, token_maquina, token_panel):
    """El ejemplo Dron_telemetria_ws no declara "acciones": nada del banco le llega."""
    with conectar_dron(cliente, token_maquina, acciones=None) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        for accion in acciones_banco:
            respuesta = comando(panel, accion, **campos_minimos.get(accion, {}))
            assert respuesta["api_response"] == {"message": f"El dron {nombre_maquina} no admite {accion}"}
        assert comando(panel, "iniciar_autoprueba")["api_response"] == {"message": "Enviado a 1 dron(es)"}
        assert dron.receive_json()["action"] == "iniciar_autoprueba"


# ---------------------------------------------------------------------------
# Campos nuevos: casos buenos
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("accion, campos", [
    ("probar_motor", {"motor": 1, "us": 1000}),
    ("probar_motor", {"motor": 4, "us": 2000}),       # la API deja 2000; el firmware lo limita a 1500
    ("probar_motor", {"motor": 3, "us": 1500}),
    ("calibrar_esc", {"paso": "max"}),
    ("calibrar_esc", {"paso": "min"}),
    ("calibrar_esc", {"paso": "fin"}),
    ("empuje_guardar", {"tabla_empuje": tabla_ejemplo}),
    ("empuje_guardar", {"tabla_empuje": [[0] * 8, [5000] * 8, [0.5] * 8, [1, 2, 3, 4, 5, 6, 7, 4999.75]]}),
    ("empuje_leer", {}),
    ("modo", {"modo": "banco"}),
    ("modo", {"modo": "vuelo"}),
])
def test_campos_buenos_se_reenvian(cliente, token_maquina, token_panel, accion, campos):
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        respuesta = comando(panel, accion, otro="x", **campos)
        assert respuesta["api_response"] == {"message": "Enviado a 1 dron(es)"}
        texto = dron.receive_text()
        assert texto.startswith('{"tipo": "comando"')       # el firmware busca la primera clave "tipo"
        assert len(texto.encode()) < 1024                   # PROTOCOLO.md §5: el dron lee hasta 1024 B
        assert json.loads(texto) == {"tipo": "comando", "action": accion, "from": nombre_panel, **campos}


def test_tabla_de_empuje_peor_caso_cabe_en_1024_bytes(cliente, token_maquina, token_panel):
    """32 números con todos los decimales que da un float siguen cabiendo en el búfer del dron."""
    peor = [[1.2345678901234567e-05 + i for i in range(8)] for _ in range(4)]
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        assert comando(panel, "empuje_guardar", tabla_empuje=peor)["api_response"] == \
            {"message": "Enviado a 1 dron(es)"}
        texto = dron.receive_text()
        assert len(texto.encode()) < 1024, len(texto.encode())
        assert json.loads(texto)["tabla_empuje"] == peor


# ---------------------------------------------------------------------------
# Campos nuevos: casos malos (no se reenvían y el mensaje dice por qué)
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("accion, campos, motivo", [
    ("probar_motor", {"motor": 0, "us": 1100}, "motor must be an integer between 1 and 4"),
    ("probar_motor", {"motor": 5, "us": 1100}, "motor must be an integer between 1 and 4"),
    ("probar_motor", {"motor": True, "us": 1100}, "motor must be an integer between 1 and 4"),
    ("probar_motor", {"motor": 1.0, "us": 1100}, "motor must be an integer between 1 and 4"),
    ("probar_motor", {"motor": "1", "us": 1100}, "motor must be an integer between 1 and 4"),
    ("probar_motor", {"motor": None, "us": 1100}, "motor must be an integer between 1 and 4"),
    ("probar_motor", {"motor": 1, "us": 999}, "us must be an integer between 1000 and 2000"),
    ("probar_motor", {"motor": 1, "us": 2001}, "us must be an integer between 1000 and 2000"),
    ("probar_motor", {"motor": 1, "us": 1200.5}, "us must be an integer between 1000 and 2000"),
    ("probar_motor", {"motor": 1, "us": False}, "us must be an integer between 1000 and 2000"),
    ("probar_motor", {"motor": 1, "us": "1200"}, "us must be an integer between 1000 and 2000"),
    ("probar_motor", {"motor": 1}, "probar_motor requires us"),
    ("probar_motor", {"us": 1100}, "probar_motor requires motor"),
    ("probar_motor", {}, "probar_motor requires motor and us"),
    ("calibrar_esc", {"paso": "MAX"}, "paso must be max, min or fin"),
    ("calibrar_esc", {"paso": "medio"}, "paso must be max, min or fin"),
    ("calibrar_esc", {"paso": 1}, "paso must be max, min or fin"),
    ("calibrar_esc", {"paso": ["max"]}, "paso must be max, min or fin"),
    ("calibrar_esc", {}, "calibrar_esc requires paso"),
    ("empuje_guardar", {}, "empuje_guardar requires tabla_empuje"),
    ("empuje_guardar", {"tabla_empuje": "no"}, "tabla_empuje must be a list of 4 lists (M1..M4)"),
    ("empuje_guardar", {"tabla_empuje": tabla_ejemplo[:3]}, "tabla_empuje must be a list of 4 lists (M1..M4)"),
    ("empuje_guardar", {"tabla_empuje": tabla_ejemplo + [[0] * 8]}, "tabla_empuje must be a list of 4 lists (M1..M4)"),
    ("empuje_guardar", {"tabla_empuje": [[0] * 8] * 3 + [[0] * 7]}, "tabla_empuje M4 must have 8 numbers"),
    ("empuje_guardar", {"tabla_empuje": [[0] * 9] + [[0] * 8] * 3}, "tabla_empuje M1 must have 8 numbers"),
    ("empuje_guardar", {"tabla_empuje": [[0] * 8, {"a": 1}, [0] * 8, [0] * 8]}, "tabla_empuje M2 must have 8 numbers"),
    ("empuje_guardar", {"tabla_empuje": [[0] * 8, [0] * 8, [-1] + [0] * 7, [0] * 8]},
     "tabla_empuje M3 values must be numbers between 0 and 5000"),
    ("empuje_guardar", {"tabla_empuje": [[5000.01] + [0] * 7] + [[0] * 8] * 3},
     "tabla_empuje M1 values must be numbers between 0 and 5000"),
    ("empuje_guardar", {"tabla_empuje": [[True] + [0] * 7] + [[0] * 8] * 3},
     "tabla_empuje M1 values must be numbers between 0 and 5000"),
    ("empuje_guardar", {"tabla_empuje": [["10"] + [0] * 7] + [[0] * 8] * 3},
     "tabla_empuje M1 values must be numbers between 0 and 5000"),
    ("empuje_guardar", {"tabla_empuje": [[None] + [0] * 7] + [[0] * 8] * 3},
     "tabla_empuje M1 values must be numbers between 0 and 5000"),
])
def test_campos_malos_no_se_reenvian(cliente, token_maquina, token_panel, accion, campos, motivo):
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        respuesta = comando(panel, accion, **campos)
        assert respuesta["api_response"] == {"message": f"Invalid fields: {motivo}"}
        sin_mensajes_pendientes(dron, panel)


@pytest.mark.parametrize("valor", ["NaN", "Infinity", "-Infinity"])
def test_tabla_no_finita(cliente, token_maquina, token_panel, valor):
    """json.loads de Python acepta NaN e Infinity: is_number los rechaza (el navegador nunca los manda)."""
    fila_mala = "[" + ", ".join([valor] + ["0"] * 7) + "]"
    filas = ", ".join([fila_mala] + ["[0, 0, 0, 0, 0, 0, 0, 0]"] * 3)
    texto = ('{"tipo": "comando", "action": "empuje_guardar", "machine": "%s", "tabla_empuje": [%s]}'
             % (nombre_maquina, filas))
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        panel.send_text(texto)
        respuesta = recibir_hasta(panel, "comando")
        assert respuesta["api_response"] == \
            {"message": "Invalid fields: tabla_empuje M1 values must be numbers between 0 and 5000"}
        sin_mensajes_pendientes(dron, panel)


def test_campos_nuevos_en_accion_ajena_se_validan(cliente, token_maquina, token_panel):
    """La lista blanca es la misma para todas las acciones: un "us" malo también frena un armar."""
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron, \
            conectar_panel(cliente, token_panel) as panel:
        respuesta = comando(panel, "armar", us=5)
        assert respuesta["api_response"]["message"].startswith("Invalid fields: us")
        sin_mensajes_pendientes(dron, panel)


# ---------------------------------------------------------------------------
# Dron -> panel
# ---------------------------------------------------------------------------
def test_empuje_llega_al_panel(cliente, token_maquina, token_panel):
    empuje = {"tipo": "empuje", "us": [1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800],
              "gramos": tabla_ejemplo, "valida": True, "comun_g": 480.0, "guardado": True, "error": None}
    with conectar_panel(cliente, token_panel) as panel, \
            conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron:
        dron.send_json(empuje)
        assert recibir_hasta(panel, "empuje") == {**empuje, "machine": nombre_maquina}


def test_estado_y_telemetria_v1m_llegan_al_panel(cliente, token_maquina, token_panel):
    """La forma nueva de PROTOCOLO.md §2.1-§2.3 pasa tal cual (con "machine")."""
    estado = {"tipo": "estado_dron", "version": "0.1.0", "maquina": nombre_maquina,
              "sensores": ["acelerometer_gyroscope", "batery"], "acciones": list(acciones_v1m),
              "armado": False, "estado": "DESARMADO", "modo": "banco", "motivo": "no nivelado"}
    datos = {"acelerometer_gyroscope": {"pitch_angle": 1.0, "roll_angle": -2.0, "yaw_angle": 0.0},
             "vuelo": {"estado": "DESARMADO", "modo": "banco", "motores_us": [1000, 1000, 1000, 1000],
                       "potencia": 0.0, "failsafe": False, "ms_sin_control": 0, "lazo_hz": 1000,
                       "saturado": False, "tabla_empuje": False},
             "batery": {"voltaje": 12.4, "celdas": 3}}
    telemetria = {"tipo": "telemetria", "datos": datos,
                  "comparacion": {"kalman": {"alabeo": -2.0, "cabeceo": 1.0},
                                  "complementario": {"alabeo": -2.1, "cabeceo": 0.9}},
                  "diagnostico": {"rssi": -55, "imu_errores_i2c": 0, "lazo_atraso_max_us": 0}}
    respuesta_pid = {"tipo": "pid", "pid": {"alabeo": {"kp": 0.002, "ki": 0, "kd": 0},
                                            "nivel_alabeo": {"kp": 3, "ki": 0, "kd": 0}},
                     "guardado": False, "error": "kd de alabeo fuera de rango"}
    with conectar_panel(cliente, token_panel) as panel, \
            conectar_dron(cliente, token_maquina, acciones=None) as dron:
        dron.send_json(estado)
        assert recibir_hasta(panel, "estado_dron") == {**estado, "machine": nombre_maquina}
        assert drone_ws_rt.manager.drones[nombre_maquina].actions == frozenset(acciones_v1m)
        dron.send_json(telemetria)
        assert recibir_hasta(panel, "telemetria") == {**telemetria, "machine": nombre_maquina}
        dron.send_json(respuesta_pid)
        assert recibir_hasta(panel, "pid") == {**respuesta_pid, "machine": nombre_maquina}


def test_telemetria_v1m_se_guarda(cliente, db, token_maquina):
    """Los "datos" nuevos (vuelo, batery.voltaje) se guardan tal cual en machine_telemetry_data."""
    datos = {"vuelo": {"estado": "ARMADO", "modo": "vuelo", "motores_us": [1100, 1110, 1120, 1130]},
             "batery": {"voltaje": 11.9, "celdas": 3}}
    filtro = {"machine_name": nombre_maquina, "vuelo.estado": "ARMADO"}
    db.machine_telemetry_data.delete_many({"machine_name": nombre_maquina})
    with conectar_dron(cliente, token_maquina, acciones=acciones_v1m) as dron:
        #El escritor guarda a lo más max_guardar_hz por dron: se repite hasta que entra uno
        fin = time.monotonic() + 5.0
        while db.machine_telemetry_data.count_documents(filtro) == 0:
            assert time.monotonic() < fin, "la telemetría del v1m no se guardó"
            dron.send_json({"tipo": "telemetria", "datos": datos})
            time.sleep(0.05)
    guardado = db.machine_telemetry_data.find_one(filtro)
    assert guardado["fuente"] == "ws"
    assert guardado["vuelo"] == datos["vuelo"] and guardado["batery"] == datos["batery"]
