"""Pruebas de la auditoría R2 (R2A-01..04), tomadas del arnés del auditor independiente."""
import os
import subprocess
import sys
import threading
from pathlib import Path
from types import SimpleNamespace
import bcrypt
from Library import security_bm
from Routers_BM import ota_rt
from conftest import token_usuario, pedir_token_maquina, nombre_maquina

API = Path(__file__).resolve().parent.parent

def auth(t):
    return {"Authorization": f"Bearer {t}"}

def crear_usuario(db, nombre, rol, password="clave-segura-1"):
    db.user.delete_many({"name": nombre})
    db.user.insert_one({"name": nombre, "role": rol, "type": "user", "date": "2026-11-17T00:00:00Z",
                        "password": security_bm.encode_password(password)})


# R2A-01: un token O5-1 robado (sin la contraseña) basta para crear otro O5-1 y, con la contraseña
# de esa cuenta nueva como password_actual, tomar la cuenta del O5 original (salta L1-06/L1-09)
def test_r2a_01_token_o5_robado_no_crea_ni_asciende_o5(cliente, db):
    security_bm.limitador.reiniciar()
    crear_usuario(db, "r2_o5_victima", "O5-1", "clave-victima-1")
    robado = token_usuario("r2_o5_victima", "O5-1")
    db.user.delete_many({"name": "r2_intruso"})
    r = cliente.post("/user", headers=auth(robado),
                     json={"name": "r2_intruso", "password": "clave-intruso-1", "role": "O5-1"})
    print("alta O5 sin password_actual:", r.status_code)
    if r.status_code == 200:
        t2 = cliente.post("/token", data={"username": "r2_intruso", "password": "clave-intruso-1"}).json()
        r2 = cliente.patch("/user/update_user_password", headers=auth(t2),
                           json={"name": "r2_o5_victima", "password": "tomada-123456",
                                 "password_actual": "clave-intruso-1"})
        print("toma de la cuenta de la victima:", r2.status_code)
        r3 = cliente.post("/token", data={"username": "r2_o5_victima", "password": "clave-victima-1"})
        print("login de la victima con su clave:", r3.status_code)
    assert r.status_code in (403, 422)


def test_r2a_01b_ascender_a_o5_sin_password(cliente, db):
    security_bm.limitador.reiniciar()
    crear_usuario(db, "r2_o5_b", "O5-1")
    crear_usuario(db, "r2_rol1", "1")
    robado = token_usuario("r2_o5_b", "O5-1")
    #reset sin password_actual (O5 sobre menor rango) y luego ascenso a O5 sin password_actual
    a = cliente.patch("/user/update_user_password", headers=auth(robado),
                      json={"name": "r2_rol1", "password": "conocida-123"}).status_code
    b = cliente.patch("/user/update_user_role", headers=auth(robado),
                      json={"name": "r2_rol1", "role": "O5-1"}).status_code
    print("reset:", a, "ascenso:", b)
    assert b in (403, 422)


# R2A-02: el limitador revisa el bloqueo ANTES de bcrypt y cuenta el fallo DESPUÉS: N intentos
# simultáneos pasan todos (los 5 libres no se respetan; tras cada bloqueo, otra ráfaga)
def test_r2a_02_rafaga_concurrente_no_pasa_de_5(db):
    security_bm.limitador.reiniciar()
    hashed = bcrypt.hashpw(b"la-buena-123", bcrypt.gensalt()).decode()
    req = SimpleNamespace(client=SimpleNamespace(host="203.0.113.7"), headers={})
    n = 30
    barrera = threading.Barrier(n)
    codigos = []
    def intento(i):
        barrera.wait()
        try:
            security_bm.autenticar_login(req, "victima", f"mala-{i}", hashed)
            codigos.append(200)
        except Exception as e:
            codigos.append(getattr(e, "status_code", 0))
    hilos = [threading.Thread(target=intento, args=(i,)) for i in range(n)]
    [h.start() for h in hilos]; [h.join() for h in hilos]
    probadas = codigos.count(401)
    print("contraseñas probadas en una ráfaga:", probadas, "429:", codigos.count(429))
    security_bm.limitador.reiniciar()
    assert probadas <= security_bm.limitador_login.fallos_libres


# R2A-03: rotar la clave de una máquina (update_machine_password) no invalida su token viejo en HTTP:
# /ota/firmware solo mira machine_exists, no token_version (ws_bm.machine_token_current)
def test_r2a_03_token_maquina_rotado_no_baja_firmware(cliente, db):
    security_bm.limitador.reiniciar()
    viejo = pedir_token_maquina(cliente, nombre_maquina)
    o5 = token_usuario()
    r = cliente.patch("/machine_rt/update_machine_password", headers=auth(o5),
                      json={"password_actual": "clave-panel-123", "number": 1, "password": "clave-nueva-123"})
    assert r.status_code == 200, r.text
    ota_rt.permisos_descarga[nombre_maquina] = {"number": 987654, "expira": 1e18}
    try:
        d = cliente.get("/ota/firmware/987654", headers=auth(viejo))
    finally:
        ota_rt.permisos_descarga.pop(nombre_maquina, None)
        db.machine_rt.user.update_one({"number": 1}, {"$set": {"password": security_bm.encode_password("clave-de-prueba-123"), "token_version": 0}})
    print("descarga con token viejo ->", d.status_code, d.text)
    assert d.status_code in (401, 403)


# R2A-04: la API de prueba que arranca el lanzador del simulador (lanzador.pyw:648-651) solo cambia
# SAMATI_DB_NOMBRE y SAMATI_SECRET_KEY_FILE: lee API/notificaciones.json (avisos REALES) y escribe
# las fotos en API/uploads/alertas (alerta_<n>.jpg pisa la foto real con el mismo número)
def test_r2a_04_api_de_prueba_aislada(tmp_path):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("SAMATI_", "PYTEST"))}
    env.update(SAMATI_DB_NOMBRE="SAMATI_sim_e2e", SAMATI_SECRET_KEY_FILE=str(tmp_path / "k.txt"),
               SAMATI_MONGO_URL="mongodb://127.0.0.1:1")
    codigo = ("from Library import notificaciones_bm, misiones_bm;"
              "print(notificaciones_bm.ruta_config.resolve());print(misiones_bm.carpeta_fotos.resolve())")
    out = subprocess.run([sys.executable, "-c", codigo], cwd=API, env=env, capture_output=True, text=True)
    print(out.stdout, out.stderr[-500:])
    config, fotos = [Path(l) for l in out.stdout.split("\n")[:2]]
    assert config != (API / "notificaciones.json").resolve()
    assert fotos != (API / "uploads" / "alertas").resolve()
