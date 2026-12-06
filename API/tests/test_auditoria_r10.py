"""Pruebas de la auditoría R10 (API): R10A-01, 03, 05, 06, 08 y 09. mongomock (nunca la base "SAMATI"); la red de
Telegram se corta en la prueba y los archivos de evidencia van a tmp_path."""
import asyncio
import json
import threading

import pytest

from conftest import nombre_maquina, token_usuario
from Library import mapa_bm, notificaciones_bm
from Routers_BM import drone_ws_rt, engineer_log_rt, ota_rt
from test_auditoria_r9 import leer_hasta
from test_drone_ws import conectar_dron, conectar_panel, esperar, recibir_hasta
from test_ota import imagen_falsa, subir


def test_r10a_08_entero_gigante_no_rompe():
    gigante = int("9" * 401)
    assert drone_ws_rt.is_number(gigante) is False
    assert mapa_bm.es_numero(gigante) is False
    assert mapa_bm.coordenada_valida(gigante, 0) is False
    assert drone_ws_rt.is_number(5) and mapa_bm.es_numero(-86.85)


def test_r10a_01_salud_responde(cliente):
    r1, r2 = cliente.get("/salud"), cliente.get("/salud")
    assert r1.status_code in (200, 503) and r1.json() == r2.json()


# ============================================================ R10A-03: "pid" del firmware con un eje null
FW_OK = {"alabeo": {"kp": 0.002, "ki": 0, "kd": 0}, "cabeceo": {"kp": 0.002, "ki": 0, "kd": 0},
         "guinada": {"kp": 0.004, "ki": 0, "kd": 0}, "nivel_alabeo": {"kp": 3, "ki": 0, "kd": 0},
         "nivel_cabeceo": {"kp": 3, "ki": 0, "kd": 0}}


def test_r10a_03_pid_con_un_eje_null_llega_con_los_demas_y_el_error(cliente, db, token_maquina, token_panel):
    """Lo que arma enlace_api.c armar_pid con una ganancia no finita: ese eje en null, "guardado" y "error"."""
    pid = {**FW_OK, "guinada": {"kp": None, "ki": None, "kd": None}}
    with conectar_dron(cliente, token_maquina, acciones=None) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_json({"tipo": "pid", "pid": pid, "guardado": False, "error": "kp de alabeo fuera de rango (max 0.01)"})
        m = leer_hasta(panel, lambda m: m.get("tipo") == "pid")
    assert m is not None, "el panel no recibió nada"
    assert m["pid"] == {**FW_OK, "guinada": None}
    assert m["error"] == "kp de alabeo fuera de rango (max 0.01)" and m["guardado"] is False


def test_r10a_03_sin_ejes_validos_el_error_llega_igual_y_acotado(cliente, db, token_maquina, token_panel):
    with conectar_dron(cliente, token_maquina, acciones=None) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_text('{"tipo":"pid","pid":{"eje_raro":{"kp":1,"ki":0,"kd":0},"alabeo":{"kp":NaN,"ki":0,"kd":0}},'
                       '"error":"' + "x" * 900 + '"}')
        m = leer_hasta(panel, lambda m: m.get("tipo") == "pid")
    assert m["pid"] == {} and m["error"] == "x" * drone_ws_rt.max_drone_text


def test_r10a_03_eje_desconocido_se_quita_y_el_resto_llega(cliente, db, token_maquina, token_panel):
    with conectar_dron(cliente, token_maquina) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_text('{"tipo":"pid","pid":{"alabeo":{"kp":1,"ki":0,"kd":0},"__proto__":{"kp":4.5,"ki":3,"kd":0.25}},'
                       '"guardado":true}')
        m = leer_hasta(panel, lambda m: m.get("tipo") == "pid")
    assert m["pid"] == {"alabeo": {"kp": 1, "ki": 0, "kd": 0}} and m["guardado"] is True


# ============================================================ R10A-09: "ota" y version del dron
def anidado(n):
    return "[" * n + "]" * n


def test_r10a_09_ota_anidado_no_da_500_y_se_guarda_por_lista_blanca(cliente, token_maquina, token_panel):
    with conectar_dron(cliente, token_maquina, acciones=("ota",)) as dron, conectar_panel(cliente, token_panel) as panel:
        dron.send_text('{"tipo":"ota","estado":"descargando","version":"0.4.0","porcentaje":55,"detalle":"ok",'
                       '"x":' + anidado(1500) + ',"porcentaje_raro":1}')
        llegado = recibir_hasta(panel, "ota")
        r = cliente.get("/ota/status", params={"machine": nombre_maquina}, headers={"Authorization": f"Bearer {token_panel}"})
    esperado = {"tipo": "ota", "machine": nombre_maquina, "estado": "descargando", "version": "0.4.0",
                "porcentaje": 55, "detalle": "ok"}
    assert llegado == esperado
    assert r.status_code == 200 and r.json()["ota"] == esperado


def test_r10a_09_ota_con_tipos_raros_se_descarta_campo_a_campo():
    limpio = drone_ws_rt.clean_ota({"tipo": "ota", "machine": "m", "estado": {"a": 1}, "version": "9" * 50,
                                    "porcentaje": 10 ** 400, "detalle": ["x"], "error": "e" * 500})
    assert limpio == {"tipo": "ota", "machine": "m", "error": "e" * drone_ws_rt.max_drone_text}


@pytest.mark.parametrize("version", ["9" * 4400, "9" * 30, "1.2.3.4.5.6.7", {"a": 1}, 7])
def test_r10a_09_deploy_con_version_rara_del_dron_no_da_500(cliente, token_maquina, version, tmp_path, monkeypatch):
    monkeypatch.setattr(ota_rt, "upload_dir", tmp_path)
    numero = subir(cliente, imagen_falsa("1.0.0")).json()["number"]
    with conectar_dron(cliente, token_maquina, acciones=None) as dron:
        dron.send_text(json.dumps({"tipo": "estado_dron", "version": version, "acciones": ["ota"]}))
        esperar(lambda: "ota" in drone_ws_rt.manager.drones[nombre_maquina].actions)
        r = cliente.post("/ota/deploy", headers={"Authorization": f"Bearer {token_usuario()}"},
                         json={"password_actual": "clave-panel-123", "number": numero, "machine": nombre_maquina})
        estado = cliente.get("/ota/status", params={"machine": nombre_maquina},
                             headers={"Authorization": f"Bearer {token_usuario()}"})
    #R11A-01: "1.2.3.4.5.6.7" ya se compara (antes se ignoraba) y es mayor que 1.0.0: downgrade -> 409, nunca 500
    assert r.status_code == (409 if version == "1.2.3.4.5.6.7" else 200), r.text
    corta = version if isinstance(version, str) and len(version) <= 32 else None
    assert estado.status_code == 200 and estado.json()["version"] == corta


def test_r10a_09_version_tupla_acotada():
    assert ota_rt.version_tupla("0.3.0-dirty") == (0, 3, 0)
    assert ota_rt.version_tupla("v1.2") == (1, 2)
    assert ota_rt.version_tupla("SIM-0.3") is None
    assert ota_rt.version_tupla("9" * 4400) is None
    assert ota_rt.version_tupla("1234567.0") == (1234567, 0)          # R11A-01: hasta 12 cifras por parte
    assert ota_rt.version_tupla("1.2.3.4.5") == (1, 2, 3, 4, 5)
    assert ota_rt.es_downgrade("0.1.0", "1.2.3.4.5") and ota_rt.es_downgrade("20261205", "20261206")
    assert ota_rt.es_downgrade("1.0.0", "2.0.0") and not ota_rt.es_downgrade("1.0.0", "9" * 4400)


# ============================================================ R10A-05: subidas de evidencia a la vez
PNG = b"\x89PNG\r\n\x1a\n" + b"\x00" * 600


def test_r10a_05_dos_subidas_a_la_vez_quedan_las_dos(cliente, tmp_path, monkeypatch):
    monkeypatch.setattr(engineer_log_rt, "upload_dir", tmp_path)
    original = engineer_log_rt.leer_formulario

    async def lento(request, limite):
        formulario = await original(request, limite)
        await asyncio.sleep(0.6)          # las dos leen "evidence: null" antes de que la otra guarde
        return formulario
    monkeypatch.setattr(engineer_log_rt, "leer_formulario", lento)
    cab = {"Authorization": f"Bearer {token_usuario()}"}
    numero = cliente.post("/engineer_log/new", headers=cab, json={
        "name": "r10a05", "problem": "p", "hypothesis": "h", "solution": "s", "result": "r", "log": "l"}).json()["number"]
    respuestas = {}

    def subir_evidencia(nombre):
        respuestas[nombre] = cliente.post(f"/engineer_log/evidence?number={numero}", headers=cab,
                                          files={"file": (f"{nombre}.png", PNG, "image/png")}).status_code
    hilos = [threading.Thread(target=subir_evidencia, args=(n,)) for n in ("A", "B")]
    for h in hilos:
        h.start()
    for h in hilos:
        h.join()
    evidencia = cliente.get(f"/engineer_log/number?number={numero}", headers=cab).json()["evidence"]
    assert respuestas == {"A": 201, "B": 201}
    assert sorted(e["filename"] for e in evidencia) == ["A.png", "B.png"]
    assert len(list(tmp_path.iterdir())) == 2


def test_r10a_05_si_mongo_falla_no_queda_archivo(cliente, tmp_path, monkeypatch):
    monkeypatch.setattr(engineer_log_rt, "upload_dir", tmp_path)
    cab = {"Authorization": f"Bearer {token_usuario()}"}
    numero = cliente.post("/engineer_log/new", headers=cab, json={
        "name": "r10a05b", "problem": "p", "hypothesis": "h", "solution": "s", "result": "r", "log": "l"}).json()["number"]

    def falla(*_a, **_k):
        raise RuntimeError("Mongo cayó a mitad (prueba)")
    monkeypatch.setattr(engineer_log_rt, "agregar_evidencia", falla)
    with pytest.raises(RuntimeError):
        cliente.post(f"/engineer_log/evidence?number={numero}", headers=cab, files={"file": ("a.png", PNG, "image/png")})
    assert list(tmp_path.iterdir()) == []


# ============================================================ R10A-06: secretos con CR/LF y GET /alerts
SECRETO = "123456789:AAH-secreto_del_bot_XYZ"


def test_r10a_06_token_con_cr_se_recorta_y_uno_con_espacios_apaga_telegram():
    config = notificaciones_bm._desde_archivo({"telegram": {"token": SECRETO + "\r\n", "chat_id": " 42\r"},
                                               "smtp": {"clave": " clave con espacios \r\n"}}, {})
    assert config["telegram"] == {"token": SECRETO, "chat_id": "42"}
    assert config["smtp"]["clave"] == "clave con espacios"
    apagado = notificaciones_bm._desde_archivo({"telegram": {"token": "123:abc def", "chat_id": "42"}}, {})
    assert apagado["telegram"]["token"] == "" and "telegram" not in notificaciones_bm.canales_activos(apagado)


def test_r10a_06_limpiar_error_tapa_la_forma_escapada_y_cualquier_bot():
    config = {"telegram": {"token": SECRETO + "\r"}, "smtp": {"clave": "clave\tsmtp"}}
    error = ValueError(f"URL can't contain control characters. {'/bot' + SECRETO + chr(13) + '/sendMessage'!r} "
                       f"y {'clave' + chr(9) + 'smtp'!r} y https://api.telegram.org/botOTRO:token/x")
    texto = notificaciones_bm._limpiar_error(error, config)
    assert "secreto_del_bot" not in texto and "OTRO" not in texto and "smtp'" not in texto
    assert "/bot***" in texto


def test_r10a_06_get_alerts_no_devuelve_el_texto_del_error(cliente, db):
    db.user.update_one({"name": "visor_r10"}, {"$set": {"role": "3", "type": "user", "password": "x",
                                                        "date": "2026-12-06T00:00:00Z"}}, upsert=True)
    db.alerts.insert_one({"number": 9101, "estado": "pendiente", "machine": nombre_maquina, "mission_number": 9101,
                          "notificacion": {"estado": "fallida", "canales": {
                              "telegram": {"ok": False, "intentos": 3,
                                           "error": "InvalidURL: '/bot" + SECRETO + "\\r/sendMessage'"},
                              "correo": {"ok": True, "intentos": 1, "error": None}}}})
    try:
        cab = {"Authorization": f"Bearer {token_usuario('visor_r10', '3')}"}
        lista = cliente.get("/alerts", headers=cab).json()
        canales = [a for a in lista if a["number"] == 9101][0]["notificacion"]["canales"]
        assert canales["telegram"] == {"ok": False, "intentos": 3, "error": "InvalidURL"}
        assert canales["correo"]["error"] is None
        mision = cliente.get("/missions/9101", headers=cab)
        assert "secreto_del_bot" not in mision.text
        assert "secreto_del_bot" not in json.dumps(lista)
    finally:
        db.alerts.delete_one({"number": 9101})
        db.user.delete_one({"name": "visor_r10"})
