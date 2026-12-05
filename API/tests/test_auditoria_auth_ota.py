"""
Pruebas de la corrección B1a de la auditoría R1 (lotes L1 y L3): login, roles, contraseñas,
tokens, OTA, bitácora, cámara y servidor_sitio.py. Cada prueba falla con el código anterior.

Usa las fixtures de conftest.py (mongomock, base SAMATI_sim_api, clave JWT temporal).
"""
import http.client
import http.server
import importlib.util
import json
import os
import subprocess
import sys
import threading
from pathlib import Path

import pytest
from jose import jwt
from pymongo.errors import ConnectionFailure

from conftest import nombre_maquina, nombre_maquina_2, token_usuario, clave_maquina
from test_drone_ws import conectar_dron, esperar
from test_ota import imagen_falsa
from Library import security_bm
from Routers_BM import engineer_log_rt, ota_rt
from Routers_BM import drone_ws_rt

ruta_api = Path(__file__).resolve().parent.parent
ruta_sitio = ruta_api.parent / "servidor_sitio.py"


def auth(token):
    return {"Authorization": f"Bearer {token}"}


@pytest.fixture(autouse=True)
def limitador_limpio():
    security_bm.limitador.reiniciar()
    yield
    security_bm.limitador.reiniciar()


@pytest.fixture(autouse=True)
def carpetas_temporales(tmp_path, monkeypatch):
    monkeypatch.setattr(ota_rt, "upload_dir", tmp_path / "ota")
    monkeypatch.setattr(engineer_log_rt, "upload_dir", tmp_path / "evidencia")
    ota_rt.permisos_descarga.clear()
    yield
    ota_rt.permisos_descarga.clear()


def crear_usuario(db, nombre, rol, password="clave-segura-1", **extra):
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "date": "2026-11-17T00:00:00Z",
                        "password": security_bm.encode_password(password), **extra})


def login(cliente, nombre, password):
    return cliente.post("/token", data={"username": nombre, "password": password})


# ---------------------------------------------------------------------------
# L1-01: límite de intentos de login
# ---------------------------------------------------------------------------
def test_l1_01_login_bloquea_tras_5_fallos(cliente, db):
    crear_usuario(db, "aud_bloqueo", "1")
    for _ in range(5):
        assert login(cliente, "aud_bloqueo", "mala-mala").status_code == 401
    r = login(cliente, "aud_bloqueo", "mala-mala")
    assert r.status_code == 429 and int(r.headers["Retry-After"]) > 0
    #Bloqueado aunque ahora acierte: el atacante no sabe si acertó
    assert login(cliente, "aud_bloqueo", "clave-segura-1").status_code == 429
    #Otro nombre desde la misma IP sigue pudiendo entrar
    crear_usuario(db, "aud_otro", "1")
    assert login(cliente, "aud_otro", "clave-segura-1").status_code == 200


def test_l1_01_login_de_maquina_tambien_se_limita(cliente, db):
    for _ in range(5):
        cliente.post("/machine_rt/token_machine", data={"username": nombre_maquina_2, "password": "mala"})
    r = cliente.post("/machine_rt/token_machine", data={"username": nombre_maquina_2, "password": clave_maquina})
    assert r.status_code == 429


def test_l1_01_exito_reinicia_el_contador(cliente, db):
    crear_usuario(db, "aud_reinicio", "1")
    for _ in range(4):
        login(cliente, "aud_reinicio", "mala-mala")
    assert login(cliente, "aud_reinicio", "clave-segura-1").status_code == 200
    for _ in range(4):
        login(cliente, "aud_reinicio", "mala-mala")
    assert login(cliente, "aud_reinicio", "clave-segura-1").status_code == 200


def test_l1_01_ip_real_detras_del_tunel():
    class falso:
        def __init__(self, host, cabeceras):
            self.client = type("c", (), {"host": host})()
            self.headers = cabeceras
    assert security_bm.ip_cliente(falso("127.0.0.1", {"cf-connecting-ip": "203.0.113.5"})) == "203.0.113.5"
    #Desde la red nadie puede inventarse la IP con la cabecera
    assert security_bm.ip_cliente(falso("192.168.1.50", {"cf-connecting-ip": "203.0.113.5"})) == "192.168.1.50"


# ---------------------------------------------------------------------------
# L1-02: sin enumeración de usuarios ni máquinas
# ---------------------------------------------------------------------------
def test_l1_02_login_no_enumera(cliente, db):
    crear_usuario(db, "aud_enum", "1")
    a = login(cliente, "no_existe_nunca", "x")
    b = login(cliente, "aud_enum", "x")
    assert (a.status_code, a.json()) == (b.status_code, b.json()) == (401, {"detail": "Usuario o contraseña incorrectos"})
    assert a.headers.get("www-authenticate") == "Bearer"


def test_l1_02_login_maquina_no_enumera(cliente, db):
    a = cliente.post("/machine_rt/token_machine", data={"username": "no_existe_nunca", "password": "x"})
    b = cliente.post("/machine_rt/token_machine", data={"username": nombre_maquina, "password": "x"})
    assert (a.status_code, a.json()) == (b.status_code, b.json())


# ---------------------------------------------------------------------------
# L1-03: política de contraseñas y nombres (solo en altas y cambios)
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("cuerpo", [
    {"name": "", "password": "clave-segura-1", "role": "1"},
    {"name": "con espacio", "password": "clave-segura-1", "role": "1"},
    {"name": "aud_corta", "password": "1", "role": "1"},
    {"name": "aud_corta", "password": "", "role": "1"},
])
def test_l1_03_alta_rechaza_nombre_o_password_invalidos(cliente, db, cuerpo):
    r = cliente.post("/user", headers=auth(token_usuario()), json={**cuerpo, "date": "2026-01-01T00:00:00Z"})
    assert r.status_code == 422, r.text


def test_l1_03_alta_valida_y_campos_del_servidor(cliente, db):
    db.user.delete_many({"name": "aud_alta"})
    r = cliente.post("/user", headers=auth(token_usuario()),
                     json={"name": "aud_alta", "password": "clave-segura-1", "role": "1",
                           "date": "2000-01-01T00:00:00Z", "exp": "nunca", "token_version": 0,
                           "password_actual": "clave-panel-123"})      # R2A-01: toda alta la pide
    assert r.status_code == 200, r.text
    guardado = db.user.find_one({"name": "aud_alta"})
    assert "exp" not in guardado and guardado["date"].year >= 2026
    assert guardado["token_version"] != 0        # al azar: un usuario recreado no hereda tokens


def test_l1_03_cambio_a_password_corta_rechazado(cliente, db):
    crear_usuario(db, "aud_r4", "4")
    r = cliente.patch("/user/update_user_password", headers=auth(token_usuario("aud_r4", "4")),
                      json={"name": "aud_r4", "password": "1", "password_actual": "clave-segura-1"})
    assert r.status_code == 422


def test_l1_03_usuario_existente_con_password_corta_sigue_entrando(cliente, db):
    crear_usuario(db, "x", "1", password="1")     # nombre y contraseña que hoy no pasarían un alta
    assert login(cliente, "x", "1").status_code == 200


def test_l1_03_alta_de_maquina_valida(cliente, db):
    r = cliente.post("/machine_rt/new_machine_rt", headers=auth(token_usuario()),
                     json={"password_actual": "clave-panel-123", "name": "maq mala", "password": "1", "model": "x"})
    assert r.status_code == 422


# ---------------------------------------------------------------------------
# L1-04: contraseñas de más de 72 bytes
# ---------------------------------------------------------------------------
def test_l1_04_login_password_larga_no_da_500(cliente, db):
    crear_usuario(db, "aud_larga", "1")
    assert login(cliente, "aud_larga", "a" * 73).status_code == 401
    r = cliente.post("/machine_rt/token_machine", data={"username": nombre_maquina, "password": "a" * 73})
    assert r.status_code == 401


def test_l1_04_alta_y_cambio_mayor_de_72_bytes_es_422(cliente, db):
    r = cliente.post("/user", headers=auth(token_usuario()),
                     json={"name": "aud_bytes", "password": "ñ" * 37, "role": "1"})
    assert r.status_code == 422 and "72 bytes" in r.text
    crear_usuario(db, "aud_bytes2", "1")
    r = cliente.patch("/user/update_user_password", headers=auth(token_usuario()),
                      json={"name": "aud_bytes2", "password": "ñ" * 37})
    assert r.status_code == 422


def test_l1_04_hash_que_no_es_bcrypt_da_401(cliente, db):
    db.user.delete_many({"name": "aud_hash"})
    db.user.insert_one({"name": "aud_hash", "role": "1", "password": "no-es-bcrypt", "date": "2026-01-01T00:00:00Z"})
    assert login(cliente, "aud_hash", "loquesea").status_code == 401


# ---------------------------------------------------------------------------
# L1-05: clave JWT vacía o corta
# ---------------------------------------------------------------------------
def importar_seguridad(ruta_clave):
    codigo = ("from Library import security_bm\n"
              "from jose import jwt\n"
              "import asyncio\n"
              "falso = jwt.encode({'name':'x','role':'O5-1','type':'user','exp':9999999999}, '', 'HS256')\n"
              "try:\n"
              "    asyncio.run(security_bm.verify_token(falso)); print('ACEPTA')\n"
              "except Exception: print('RECHAZA')\n"
              "print(len(security_bm.secret_key))\n")
    entorno = {**os.environ, "SAMATI_SECRET_KEY_FILE": str(ruta_clave),
               "SAMATI_MONGO_URL": "mongodb://127.0.0.1:1", "SAMATI_DB_NOMBRE": "SAMATI_sim_api"}
    return subprocess.run([sys.executable, "-c", codigo], env=entorno, cwd=ruta_api,
                          capture_output=True, text=True, timeout=60)


def test_l1_05_clave_vacia_se_regenera(tmp_path):
    vacia = tmp_path / "k.txt"
    vacia.write_text("   \n")
    r = importar_seguridad(vacia)
    assert r.returncode == 0, r.stderr
    salida = r.stdout.split()
    assert salida[0] == "RECHAZA" and int(salida[1]) >= 32
    assert len(vacia.read_text().strip()) >= 32


def test_l1_05_clave_corta_no_arranca(tmp_path):
    corta = tmp_path / "k.txt"
    corta.write_text("abc")
    r = importar_seguridad(corta)
    assert r.returncode != 0 and "demasiado corta" in r.stderr


# ---------------------------------------------------------------------------
# L1-06: cambio de contraseña pide la actual e invalida tokens previos
# ---------------------------------------------------------------------------
def test_l1_06_cambio_propio_pide_la_actual(cliente, db):
    crear_usuario(db, "aud_propio", "4")
    t = token_usuario("aud_propio", "4")
    cuerpo = {"name": "aud_propio", "password": "otra-clave-123"}
    assert cliente.patch("/user/update_user_password", headers=auth(t), json=cuerpo).status_code == 422
    assert cliente.patch("/user/update_user_password", headers=auth(t),
                         json={**cuerpo, "password_actual": "incorrecta"}).status_code == 403
    r = cliente.patch("/user/update_user_password", headers=auth(t),
                      json={**cuerpo, "password_actual": "clave-segura-1"})
    assert r.status_code == 200
    #El token viejo ya no sirve; el nuevo que devuelve la respuesta sí
    assert cliente.get("/camera_rt/status", headers=auth(t)).status_code == 401
    assert cliente.get("/camera_rt/status", headers=auth(r.json()["token"])).status_code == 200
    assert login(cliente, "aud_propio", "otra-clave-123").status_code == 200


def test_l1_06_reseteo_por_o5_corta_tokens_viejos(cliente, db):
    crear_usuario(db, "aud_reset", "4")
    viejo = token_usuario("aud_reset", "4")
    assert cliente.get("/camera_rt/status", headers=auth(viejo)).status_code == 200
    #Un O5-1 resetea la de alguien de menor rango (con SU contraseña desde R2A-01)
    r = cliente.patch("/user/update_user_password", headers=auth(token_usuario()),
                      json={"name": "aud_reset", "password": "nueva-clave-123", "password_actual": "clave-panel-123"})
    assert r.status_code == 200
    assert cliente.get("/camera_rt/status", headers=auth(viejo)).status_code == 401


def test_l1_06_cambio_de_rol_corta_tokens_viejos(cliente, db):
    crear_usuario(db, "aud_rol", "4")
    viejo = token_usuario("aud_rol", "4")
    r = cliente.patch("/user/update_user_role", headers=auth(token_usuario()), json={"name": "aud_rol", "role": "3", "password_actual": "clave-panel-123"})
    assert r.status_code == 200
    assert cliente.get("/engineer_log/all", headers=auth(viejo)).status_code == 401


def test_l1_06_token_lleva_iat_y_version(cliente, db):
    crear_usuario(db, "aud_iat", "1", token_version=7)
    t = login(cliente, "aud_iat", "clave-segura-1").json()
    datos = jwt.get_unverified_claims(t)
    assert "iat" in datos and datos["tv"] == 7


# ---------------------------------------------------------------------------
# L1-07 / L3-05: visor de cámara con el rol de la base
# ---------------------------------------------------------------------------
def recibir_error(ws, limite=20):
    for _ in range(limite):
        m = ws.receive_json()
        if m.get("type") == "error":
            return m
    raise AssertionError("no llegó el error")


def test_l1_07_visor_camara_usuario_borrado(cliente, db):
    with cliente.websocket_connect("/camera_rt/ws/view") as ws:
        ws.send_json({"token": token_usuario("no_existe_nunca", "O5-1"), "machine": nombre_maquina})
        assert ws.receive_json()["type"] == "error"


def test_l3_05_visor_camara_rol_bajado(cliente, db):
    crear_usuario(db, "aud_cam", "1")
    with cliente.websocket_connect("/camera_rt/ws/view") as ws:
        ws.send_json({"token": token_usuario("aud_cam", "4"), "machine": nombre_maquina})
        assert ws.receive_json() == {"type": "error", "message": "Role insuficiente"}


def test_l3_05_visor_abierto_pierde_el_rol(cliente, db):
    crear_usuario(db, "aud_cam2", "4")
    with cliente.websocket_connect("/camera_rt/ws/view") as ws:
        ws.send_json({"token": token_usuario("aud_cam2", "4"), "machine": nombre_maquina})
        assert ws.receive_json()["type"] == "auth_ok"
        db.user.update_one({"name": "aud_cam2"}, {"$set": {"role": "1"}})
        ws.send_json({"flash": 10})
        assert recibir_error(ws)["message"] == "Role insuficiente"


# ---------------------------------------------------------------------------
# L1-08: rol 4 no renombra máquinas
# ---------------------------------------------------------------------------
def test_l1_08_rol4_no_renombra_maquinas(cliente, db):
    crear_usuario(db, "aud_r4m", "4")
    r = cliente.patch("/machine_rt/update_machine_rt", headers=auth(token_usuario("aud_r4m", "4")),
                      json={"number": 1, "name": "otro", "model": "simulador"})
    assert r.status_code == 403
    assert db.machine_rt.user.find_one({"number": 1})["name"] == nombre_maquina


def test_l1_08_o5_renombra_con_nombre_valido(cliente, db):
    r = cliente.post("/machine_rt/new_machine_rt", headers=auth(token_usuario()),
                     json={"password_actual": "clave-panel-123", "name": "aud_maq", "password": "clave-123-abc", "model": "x"})
    numero = r.json()["number"]
    r = cliente.patch("/machine_rt/update_machine_rt", headers=auth(token_usuario()),
                      json={"number": numero, "name": "mal nombre", "model": "x"})
    assert r.status_code == 422
    r = cliente.patch("/machine_rt/update_machine_rt", headers=auth(token_usuario()),
                      json={"number": numero, "name": "aud_maq_2", "model": "x", "password_actual": "clave-panel-123"})
    assert r.status_code == 200 and r.json()["name"] == "aud_maq_2"


def test_l1_08_o5_rota_password_de_maquina(cliente, db):
    r = cliente.post("/machine_rt/new_machine_rt", headers=auth(token_usuario()),
                     json={"password_actual": "clave-panel-123", "name": "aud_maq_rota", "password": "clave-123-abc", "model": "x"})
    numero = r.json()["number"]
    crear_usuario(db, "aud_r4rota", "4")
    cuerpo = {"number": numero, "password": "clave-nueva-456", "password_actual": "clave-panel-123"}
    assert cliente.patch("/machine_rt/update_machine_password", headers=auth(token_usuario("aud_r4rota", "4")),
                         json=cuerpo).status_code == 403
    assert cliente.patch("/machine_rt/update_machine_password", headers=auth(token_usuario()),
                         json={"password_actual": "clave-panel-123", **cuerpo, "password": "1"}).status_code == 422
    assert cliente.patch("/machine_rt/update_machine_password", headers=auth(token_usuario()), json=cuerpo).status_code == 200
    ok = cliente.post("/machine_rt/token_machine", data={"username": "aud_maq_rota", "password": "clave-nueva-456"})
    assert ok.status_code == 200


# ---------------------------------------------------------------------------
# L1-09: un O5-1 no toma la cuenta de otro O5-1 sin confirmar
# ---------------------------------------------------------------------------
def test_l1_09_o5_sobre_otro_o5_pide_su_password(cliente, db):
    crear_usuario(db, "aud_o5a", "O5-1")
    crear_usuario(db, "aud_o5b", "O5-1")
    t = token_usuario("aud_o5a", "O5-1")
    cuerpo = {"name": "aud_o5b", "password": "mia-clave-123"}
    assert cliente.patch("/user/update_user_password", headers=auth(t), json=cuerpo).status_code == 422
    assert cliente.patch("/user/update_user_role", headers=auth(t),
                         json={"name": "aud_o5b", "role": "1"}).status_code == 422
    assert cliente.request("DELETE", "/user/delete_user", headers=auth(t),
                           json={"name": "aud_o5b"}).status_code == 422
    assert cliente.patch("/user/update_user_password", headers=auth(t),
                         json={**cuerpo, "password_actual": "clave-segura-1"}).status_code == 200


# ---------------------------------------------------------------------------
# L1-10: el rol 1 gestiona su propia cuenta
# ---------------------------------------------------------------------------
def test_l1_10_rol1_cambia_su_password_y_perfil(cliente, db):
    crear_usuario(db, "aud_r1", "1")
    crear_usuario(db, "aud_r1b", "1")
    t = token_usuario("aud_r1", "1")
    r = cliente.patch("/user/update_user", headers=auth(t), json={"name": "aud_r1", "company": "SAMATI"})
    assert r.status_code == 200
    r = cliente.patch("/user/update_user_password", headers=auth(t),
                      json={"name": "aud_r1", "password": "otra-clave-123", "password_actual": "clave-segura-1"})
    assert r.status_code == 200
    t = r.json()["token"]
    #A otro usuario no lo toca
    r = cliente.patch("/user/update_user_password", headers=auth(t),
                      json={"name": "aud_r1b", "password": "otra-clave-123", "password_actual": "otra-clave-123"})
    assert r.status_code == 403


# ---------------------------------------------------------------------------
# L1-11: roles desconocidos solo para O5-1
# ---------------------------------------------------------------------------
def test_l1_11_rol_desconocido_no_visible_para_rol2(cliente, db):
    crear_usuario(db, "aud_r2", "2")
    db.user.delete_many({"name": "aud_raro"})
    db.user.insert_one({"name": "aud_raro", "role": "admin", "password": "x", "date": "2026-01-01T00:00:00Z"})
    t = token_usuario("aud_r2", "2")
    nombres = [u["name"] for u in cliente.get("/user/get_user_all", headers=auth(t)).json()]
    assert "aud_raro" not in nombres
    assert cliente.request("DELETE", "/user/delete_user", headers=auth(t), json={"name": "aud_raro"}).status_code == 404
    assert db.user.find_one({"name": "aud_raro"}) is not None


# ---------------------------------------------------------------------------
# L1-12: verify_token estricto
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("datos,clave", [
    ({"name": "piloto_prueba", "role": "O5-1", "type": "user"}, None),                       # sin exp
    ({"name": "piloto_prueba", "role": "O5-1", "exp": 9999999999}, None),                    # sin type
    ({"name": "piloto_prueba", "role": "O5-1", "type": "ota_key", "exp": 9999999999}, None),  # type raro
    ({"name": "piloto_prueba", "role": "O5-1", "type": "user", "exp": 9999999999}, "otra-clave-distinta-de-32-caracteres!!"),
])
def test_l1_12_tokens_invalidos_dan_401(cliente, datos, clave):
    t = jwt.encode(datos, clave or security_bm.secret_key, "HS256")
    r = cliente.get("/camera_rt/status", headers=auth(t))
    assert r.status_code == 401 and r.json()["detail"] == "Token inválido o vencido"


# ---------------------------------------------------------------------------
# L1-13 / L3-13: CORS y cabeceras
# ---------------------------------------------------------------------------
def test_l1_13_cors_cerrado(cliente):
    bueno = cliente.get("/salud", headers={"Origin": "https://api.superbaay.dev"})
    assert bueno.headers.get("access-control-allow-origin") == "https://api.superbaay.dev"
    assert "access-control-allow-credentials" not in bueno.headers
    malo = cliente.get("/salud", headers={"Origin": "https://cualquiera.superbaay.dev"})
    assert "access-control-allow-origin" not in malo.headers


def test_l3_13_cabeceras_de_seguridad_en_la_api(cliente):
    r = cliente.get("/salud")
    assert r.headers["x-content-type-options"] == "nosniff"
    assert r.headers["x-frame-options"] == "DENY"
    assert r.headers["referrer-policy"] == "no-referrer"


# ---------------------------------------------------------------------------
# L1-15, L1-16, L1-17
# ---------------------------------------------------------------------------
def test_l1_15_buscar_maquina_sin_nombre_es_422(cliente):
    assert cliente.get("/machine_rt/search_machine_rt_not_password", headers=auth(token_usuario())).status_code == 422


def test_l1_16_documento_incompleto_no_tumba_listados(cliente, db):
    db.user.insert_one({"name": "aud_incompleto", "role": "1"})      # sin password ni date
    db.machine_rt.user.insert_one({"name": "aud_maq_incompleta", "number": 9001})
    try:
        r = cliente.get("/user/get_user_all", headers=auth(token_usuario()))
        assert r.status_code == 200 and "aud_incompleto" not in [u["name"] for u in r.json()]
        r = cliente.get("/machine_rt/search_all_machine_rt_not", headers=auth(token_usuario()))
        assert r.status_code == 200
    finally:
        db.user.delete_many({"name": "aud_incompleto"})
        db.machine_rt.user.delete_many({"number": 9001})


def test_l1_17_borrar_sin_cuerpo(cliente, db):
    crear_usuario(db, "aud_borrar", "1")
    assert cliente.delete("/user/by_name/aud_borrar", headers={**auth(token_usuario()), "X-Password-Actual": "clave-panel-123"}).status_code == 200
    assert db.user.find_one({"name": "aud_borrar"}) is None
    numero = cliente.post("/machine_rt/new_machine_rt", headers=auth(token_usuario()),
                          json={"password_actual": "clave-panel-123", "name": "aud_maq_borrar", "password": "clave-123-abc", "model": "x"}).json()["number"]
    assert cliente.delete(f"/machine_rt/by_number/{numero}", headers={**auth(token_usuario()), "X-Password-Actual": "clave-panel-123"}).status_code == 200


# ---------------------------------------------------------------------------
# P5: phone_number como texto, compatible con los int viejos
# ---------------------------------------------------------------------------
def test_p5_telefono_texto_y_compatible(cliente, db):
    crear_usuario(db, "aud_tel", "1", phone_number=5512345678)      # documento viejo con int
    r = cliente.get("/user/get_user?name=aud_tel", headers=auth(token_usuario()))
    assert r.status_code == 200 and r.json()["phone_number"] == "5512345678"
    t = token_usuario("aud_tel", "1")
    r = cliente.patch("/user/update_user", headers=auth(t), json={"name": "aud_tel", "phone_number": "+52 (55) 1234-5678"})
    assert r.status_code == 200 and r.json()["phone_number"] == "+525512345678"
    assert db.user.find_one({"name": "aud_tel"})["phone_number"] == "+525512345678"
    #El panel todavía lo manda como número
    r = cliente.patch("/user/update_user", headers=auth(t), json={"name": "aud_tel", "phone_number": 5598765432})
    assert r.status_code == 200 and r.json()["phone_number"] == "5598765432"
    r = cliente.patch("/user/update_user", headers=auth(t), json={"name": "aud_tel", "phone_number": "llámame"})
    assert r.status_code == 422


# ---------------------------------------------------------------------------
# L3-01 / L3-02: descarga de firmware
# ---------------------------------------------------------------------------
def subir(cliente, datos, version=None):
    r = cliente.post("/ota/upload", headers=auth(token_usuario()),
                     files={"file": ("fw.bin", datos, "application/octet-stream")},
                     data={"password_actual": "clave-panel-123"})
    assert r.status_code == 201, r.text
    return r.json()["number"]


def test_l3_01_solo_la_maquina_destino_descarga(cliente, token_maquina, token_maquina_2):
    numero = subir(cliente, imagen_falsa("5.0.0"))
    #Sin despliegue ninguna máquina descarga
    assert cliente.get(f"/ota/firmware/{numero}", headers=auth(token_maquina)).status_code == 403
    with conectar_dron(cliente, token_maquina, acciones=("ota",)) as ws_dron:
        r = cliente.post("/ota/deploy", headers=auth(token_usuario()), json={"password_actual": "clave-panel-123", "number": numero, "machine": nombre_maquina})
        assert r.status_code == 200, r.text
        ws_dron.receive_json()
        assert cliente.get(f"/ota/firmware/{numero}", headers=auth(token_maquina)).status_code == 200
        #Otra máquina (otra ESP32, la cámara...) no
        assert cliente.get(f"/ota/firmware/{numero}", headers=auth(token_maquina_2)).status_code == 403
        #Ni otro número con el permiso de este
        otro = subir(cliente, imagen_falsa("5.0.1"))
        assert cliente.get(f"/ota/firmware/{otro}", headers=auth(token_maquina)).status_code == 403


def test_l3_02_o5_degradado_o_borrado_no_descarga(cliente, db):
    numero = subir(cliente, imagen_falsa())
    crear_usuario(db, "aud_degradado", "1")
    assert cliente.get(f"/ota/firmware/{numero}", headers=auth(token_usuario("aud_degradado", "O5-1"))).status_code == 403
    assert cliente.get(f"/ota/firmware/{numero}", headers=auth(token_usuario("no_existe_nunca", "O5-1"))).status_code == 401


# ---------------------------------------------------------------------------
# L3-03 / L3-08: clave X-OTA-Key
# ---------------------------------------------------------------------------
def test_l3_03_clave_ota_vacia_queda_deshabilitada(cliente, tmp_path, monkeypatch):
    vacia = tmp_path / "clave_ota_vacia.txt"
    vacia.write_text("")
    assert ota_rt.cargar_clave_ota(vacia) is None
    monkeypatch.setattr(ota_rt, "clave_ota", None)
    assert cliente.get("/ota/all", headers={"X-OTA-Key": ""}).status_code == 401
    assert cliente.get("/ota/all", headers={"X-OTA-Key": "x"}).status_code == 401


def test_l3_03_clave_ota_vacia_en_cabecera(cliente):
    assert cliente.get("/ota/all", headers={"X-OTA-Key": ""}).status_code == 401


@pytest.mark.parametrize("cabecera", ["Cf-Connecting-Ip", "Cf-Ray", "X-Forwarded-For"])
def test_l3_08_clave_ota_no_vale_por_el_tunel(cliente, cabecera):
    r = cliente.get("/ota/all", headers={"X-OTA-Key": ota_rt.clave_ota, cabecera: "203.0.113.5"})
    assert r.status_code == 403
    assert cliente.get("/ota/all", headers={"X-OTA-Key": ota_rt.clave_ota}).status_code == 200


# ---------------------------------------------------------------------------
# L3-09: anti-downgrade y sha256
# ---------------------------------------------------------------------------
def dron_con_version(ws_dron, version):
    ws_dron.send_json({"tipo": "estado_dron", "version": version, "maquina": nombre_maquina, "acciones": ["ota"]})
    esperar(lambda: (drone_ws_rt.manager.drones[nombre_maquina].state or {}).get("version") == version)


def test_l3_09_no_despliega_version_menor_sin_force(cliente, token_maquina):
    numero = subir(cliente, imagen_falsa("0.1.0"))
    with conectar_dron(cliente, token_maquina, acciones=("ota",)) as ws_dron:
        dron_con_version(ws_dron, "0.9.0")
        r = cliente.post("/ota/deploy", headers=auth(token_usuario()), json={"password_actual": "clave-panel-123", "number": numero, "machine": nombre_maquina})
        assert r.status_code == 409 and "Downgrade" in r.text
        r = cliente.post("/ota/deploy", headers=auth(token_usuario()),
                         json={"password_actual": "clave-panel-123", "number": numero, "machine": nombre_maquina, "force": True})
        assert r.status_code == 200


def test_l3_09_comparar_versiones():
    assert ota_rt.es_downgrade("0.1.0", "0.9.0")
    assert ota_rt.es_downgrade("v1.2", "1.2.1")
    assert not ota_rt.es_downgrade("1.0.0", "V0.2")
    assert not ota_rt.es_downgrade("1.0.0", "1.0")
    assert not ota_rt.es_downgrade("0.1.0", "SIM-0.3")     # no comparable: no se bloquea


def test_l3_09_sha256_alterado_no_se_despliega_ni_descarga(cliente, token_maquina):
    numero = subir(cliente, imagen_falsa("7.0.0"))
    disco = ota_rt.ota_collection.find_one({"number": numero})["disk_name"]
    ruta = ota_rt.upload_dir / disco
    ruta.write_bytes(ruta.read_bytes() + b"malicioso")
    with conectar_dron(cliente, token_maquina, acciones=("ota",)):
        r = cliente.post("/ota/deploy", headers=auth(token_usuario()), json={"password_actual": "clave-panel-123", "number": numero, "machine": nombre_maquina})
        assert r.status_code == 409 and "sha256" in r.text
    assert cliente.get(f"/ota/firmware/{numero}", headers={**auth(token_usuario()), "X-Password-Actual": "clave-panel-123"}).status_code == 409


# ---------------------------------------------------------------------------
# L3-04: la evidencia la pone solo el servidor
# ---------------------------------------------------------------------------
registro = {"name": "aud", "problem": "p", "hypothesis": "h", "solution": "s", "result": "r", "log": "l"}


def test_l3_04_evidencia_del_cliente_se_ignora(cliente, db):
    falsa = [{"filename": "a.png", "content_type": "text/html", "url_path": "/engineer_log/files/" + "a" * 32 + ".png",
              "owner": "x"}]
    r = cliente.post("/engineer_log/new", headers=auth(token_usuario()),
                     json={**registro, "evidence": falsa, "owner": "otro", "number": 0,
                           "date_creation": "2000-01-01T00:00:00Z", "date_update": "2000-01-01T00:00:00Z"})
    assert r.status_code == 201
    guardado = db.engineer_log.find_one({"number": r.json()["number"]})
    assert guardado["evidence"] is None and guardado["owner"] == "piloto_prueba" and guardado["date_update"] is None


png = b"\x89PNG\r\n\x1a\n" + bytes(300)


def test_l3_04_borrar_no_elimina_archivo_compartido(cliente, db):
    t = token_usuario()
    a = cliente.post("/engineer_log/new", headers=auth(t), json=registro).json()["number"]
    media = cliente.post(f"/engineer_log/evidence?number={a}", headers=auth(t),
                         files={"file": ("f.png", png, "image/png")}).json()
    #Registro viejo (de antes de la corrección) con la misma evidencia copiada
    b = cliente.post("/engineer_log/new", headers=auth(t), json=registro).json()["number"]
    db.engineer_log.update_one({"number": b}, {"$set": {"evidence": [media]}})
    r = cliente.delete(f"/engineer_log/number?number={b}", headers=auth(t))
    assert r.status_code == 200 and r.json()["files_deleted"] == 0
    archivo = cliente.get(media["url_path"], headers=auth(t))
    assert archivo.status_code == 200
    assert archivo.headers["content-security-policy"] == "sandbox"


# ---------------------------------------------------------------------------
# L3-07: autenticar antes de recibir el cuerpo; tope por Content-Length
# ---------------------------------------------------------------------------
@pytest.mark.parametrize("ruta", ["/ota/upload", "/engineer_log/evidence?number=1"])
def test_l3_07_sin_token_da_401_antes_de_parsear(cliente, ruta):
    #Sin boundary el parser de multipart responde 400: si llega 401, el cuerpo no se parseó antes
    r = cliente.post(ruta, content=b"basura" * 1000, headers={"Content-Type": "multipart/form-data"})
    assert r.status_code == 401


def test_l3_07_tamano_por_content_length(cliente, monkeypatch):
    monkeypatch.setattr(ota_rt, "max_size", 1000)
    monkeypatch.setattr(ota_rt, "margen_multipart", 0)
    r = cliente.post("/ota/upload", headers=auth(token_usuario()),
                     files={"file": ("fw.bin", imagen_falsa(), "application/octet-stream")})
    assert r.status_code == 413


# ---------------------------------------------------------------------------
# L3-14 / L3-15: sin archivos huérfanos; límite por debajo del túnel
# ---------------------------------------------------------------------------
def test_l3_14_mongo_caido_no_deja_bin_huerfano(cliente, monkeypatch):
    def falla(*a, **k):
        raise ConnectionFailure("caido")
    monkeypatch.setattr(ota_rt.ota_collection, "insert_one", falla)
    r = cliente.post("/ota/upload", headers=auth(token_usuario()),
                     files={"file": ("fw.bin", imagen_falsa(), "application/octet-stream")},
                     data={"password_actual": "clave-panel-123"})
    assert r.status_code == 503
    assert not list(ota_rt.upload_dir.glob("*.bin"))


def test_l3_14_log_borrado_durante_subida(cliente, monkeypatch):
    t = token_usuario()
    n = cliente.post("/engineer_log/new", headers=auth(t), json=registro).json()["number"]

    class sin_coincidencia:
        matched_count = 0
    monkeypatch.setattr(engineer_log_rt.engineer_log_collection, "update_one", lambda *a, **k: sin_coincidencia())
    r = cliente.post(f"/engineer_log/evidence?number={n}", headers=auth(t), files={"file": ("f.png", png, "image/png")})
    assert r.status_code == 404
    assert not list(engineer_log_rt.upload_dir.glob("*"))


def test_l3_15_limite_de_evidencia_bajo_el_tunel():
    assert engineer_log_rt.max_size < 100 * 1024 * 1024


# ---------------------------------------------------------------------------
# L3-17: cámara
# ---------------------------------------------------------------------------
def test_l3_17_estado_no_pisa_type_y_comandos_con_rango(cliente, token_maquina):
    with cliente.websocket_connect("/camera_rt/ws/machine") as fuente:
        fuente.send_json({"token": token_maquina})
        assert fuente.receive_json()["type"] == "auth_ok"
        with cliente.websocket_connect("/camera_rt/ws/view") as visor:
            visor.send_json({"token": token_usuario(), "machine": nombre_maquina})
            assert visor.receive_json()["type"] == "auth_ok"
            fuente.send_text(json.dumps({"type": "camera_offline", "fps": 12}))
            m = visor.receive_json()
            assert m == {"type": "status", "fps": 12}
            #Fuera de rango se rechaza; dentro de rango llega a la cámara
            visor.send_json({"set": "quality", "value": 9999})
            assert visor.receive_json() == {"type": "error", "message": "Invalid command"}
            visor.send_json({"set": "quality", "value": 20})
            assert json.loads(fuente.receive_text())["value"] == 20
            #Ráfaga: tope de comandos
            for _ in range(30):
                visor.send_json({"set": "quality", "value": -1})
            mensajes = [visor.receive_json()["message"] for _ in range(30)]
            assert "Too many commands" in mensajes


# ---------------------------------------------------------------------------
# servidor_sitio.py: L3-06, L3-10, L3-11, L3-12, L3-13
# ---------------------------------------------------------------------------
@pytest.fixture(scope="module")
def sitio(tmp_path_factory):
    spec = importlib.util.spec_from_file_location("servidor_sitio_prueba", ruta_sitio)
    modulo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(modulo)
    carpeta = tmp_path_factory.mktemp("sitio")
    (carpeta / "index.html").write_text("hola")
    (carpeta / "vendor").mkdir()
    (carpeta / "vendor" / "LICENSE.txt").write_text("licencia")
    (carpeta / "secret_key.txt").write_text("no")
    (carpeta / "notas.py").write_text("no")
    (carpeta / "plano.excalidraw").write_text("no")
    (carpeta / ".git").mkdir()
    (carpeta / ".git" / "config").write_text("no")

    #API falsa: responde cuánto cuerpo recibió
    class api_falsa(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            cuerpo = self.rfile.read(int(self.headers.get("Content-Length") or 0))
            datos = json.dumps({"body_len": len(cuerpo)}).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(datos)))
            self.end_headers()
            self.wfile.write(datos)

        def log_message(self, *a):
            pass

    api = http.server.ThreadingHTTPServer(("127.0.0.1", 0), api_falsa)
    threading.Thread(target=api.serve_forever, daemon=True).start()
    modulo.api_local = ("127.0.0.1", api.server_address[1])
    servidor = modulo.crear_servidor(str(carpeta), 0)
    servidor.RequestHandlerClass.log_message = lambda *a: None
    threading.Thread(target=servidor.serve_forever, daemon=True).start()
    yield modulo, servidor.server_address[1]
    servidor.shutdown()
    api.shutdown()


def pedir(puerto, metodo, ruta, cuerpo=None, cabeceras=None):
    conexion = http.client.HTTPConnection("127.0.0.1", puerto, timeout=10)
    conexion.request(metodo, ruta, body=cuerpo, headers=cabeceras or {})
    respuesta = conexion.getresponse()
    datos = respuesta.read()
    conexion.close()
    return respuesta, datos


@pytest.mark.parametrize("ruta", ["/vendor/", "/secret_key.txt", "/notas.py", "/plano.excalidraw",
                                  "/.git/config", "/index.html::$DATA", "/INDEX.HTML.", "/%2egit/config"])
def test_sitio_no_sirve_listados_ni_sensibles(sitio, ruta):
    _, puerto = sitio
    respuesta, _ = pedir(puerto, "GET", ruta)
    assert respuesta.status == 404


def test_sitio_sirve_lo_normal_con_cabeceras(sitio):
    _, puerto = sitio
    respuesta, datos = pedir(puerto, "GET", "/index.html")
    assert respuesta.status == 200 and datos == b"hola"
    assert respuesta.getheader("X-Content-Type-Options") == "nosniff"
    assert respuesta.getheader("X-Frame-Options") == "SAMEORIGIN"
    assert respuesta.getheader("Referrer-Policy")
    assert pedir(puerto, "GET", "/vendor/LICENSE.txt")[0].status == 200


def test_sitio_redireccion_https_con_lista_blanca(sitio):
    _, puerto = sitio
    malo, _ = pedir(puerto, "GET", "/x", cabeceras={"Host": "evil.example", "X-Forwarded-Proto": "http"})
    assert malo.status == 400 and malo.getheader("Location") is None
    bueno, _ = pedir(puerto, "GET", "/x", cabeceras={"Host": "api.superbaay.dev", "X-Forwarded-Proto": "http"})
    assert bueno.status == 301 and bueno.getheader("Location") == "https://api.superbaay.dev/x"


def test_sitio_content_length_enorme_o_invalido(sitio):
    _, puerto = sitio
    for largo, esperado in (("300000000", 413), ("abc", 400), ("-5", 400)):
        conexion = http.client.HTTPConnection("127.0.0.1", puerto, timeout=10)
        conexion.putrequest("POST", "/salud")
        conexion.putheader("Content-Length", largo)
        conexion.endheaders()
        conexion.send(b"{}")
        assert conexion.getresponse().status == esperado
        conexion.close()


def test_sitio_reenvia_cuerpo_chunked(sitio):
    _, puerto = sitio
    conexion = http.client.HTTPConnection("127.0.0.1", puerto, timeout=10)
    conexion.request("POST", "/mission_plans", body=iter([b"abc", b"defg"]),
                     headers={"Transfer-Encoding": "chunked"}, encode_chunked=True)
    respuesta = conexion.getresponse()
    assert respuesta.status == 200 and json.loads(respuesta.read()) == {"body_len": 7}
    conexion.close()


def test_sitio_tiene_timeout_y_tope_de_conexiones(sitio):
    modulo, _ = sitio
    assert modulo.manejador_sin_cache.timeout and modulo.max_conexiones > 0
