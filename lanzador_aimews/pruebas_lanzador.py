"""Pruebas del lanzador de AIMEWS (auditoría R1 · L8, corrector B5). Sin ventanas y sin tocar el 8001
ni el túnel real: los servicios se crean con puertos libres y los logs van a una carpeta temporal.

    py -3.14 -B lanzador_aimews/pruebas_lanzador.py

Cubre: clasificar_evento (TODO resuelto), L8-01 (API con otra base en el puerto de la API =
"conflicto" y el túnel no arranca), L8-08 (un solo lanzamiento, .pid atómico), L8-11 (no cierra
procesos ajenos ni PID reutilizados), L8-15 y L8-16, R10A-07 (API con variables SAMATI_* de prueba sin
SAMATI_DB_NOMBRE, y otro programa en el puerto del sitio: el túnel no se abre).
"""
import importlib.machinery
import importlib.util
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

import psutil

sys.dont_write_bytecode = True
aqui = Path(__file__).resolve().parent
cargador = importlib.machinery.SourceFileLoader("lanzador_aimews", str(aqui / "lanzador.pyw"))
L = importlib.util.module_from_spec(importlib.util.spec_from_loader("lanzador_aimews", cargador))
cargador.exec_module(L)
temporal = Path(tempfile.mkdtemp(prefix="lanzador_aimews_pruebas_"))
L.carpeta_logs = temporal
MARCA = "marca_pruebas_lanzador_aimews_b5"
resultados = []


def prueba(funcion):
    try:
        funcion()
        resultados.append((funcion.__name__, "ok"))
    except Exception as error:
        resultados.append((funcion.__name__, f"FALLA: {type(error).__name__}: {error}"))
    return funcion


def puerto_libre() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def limpiar_marca():
    for p in psutil.process_iter(["cmdline"]):
        try:
            if MARCA in " ".join(p.info["cmdline"] or []):
                p.kill()
        except psutil.Error:
            pass


def escuchar(puerto: int, base: str | None):
    entorno = {**os.environ}
    entorno.pop("SAMATI_DB_NOMBRE", None)
    if base:
        entorno["SAMATI_DB_NOMBRE"] = base
    codigo = (f"import socket, time; s = socket.socket(); s.bind(('127.0.0.1', {puerto})); s.listen(); "
              f"time.sleep(30)  # {MARCA}")
    proc = subprocess.Popen([sys.executable, "-c", codigo], env=entorno, creationflags=subprocess.CREATE_NO_WINDOW)
    for _ in range(50):
        if L.pids_escuchando().get(puerto):
            return proc
        time.sleep(0.1)
    proc.kill()
    raise RuntimeError("el proceso de prueba no abrió el puerto")


@prueba
def clasificar_evento():
    c = L.clasificar_evento
    assert c('16/11 12:00:01 INFO:     189.0.0.1:0 - "GET /machine_rt/ HTTP/1.1" 200 OK') == "info"
    assert c('16/11 12:00:02 INFO:     189.0.0.1:0 - "WebSocket /ws/machine" [accepted]') == "ws"
    assert c("16/11 12:00:02 INFO:     connection closed") == "ws"
    assert c("16/11 12:00:03 ERROR:    Exception in ASGI application") == "error"
    assert c('127.0.0.1 - - [16/Nov/2026 12:00:00] "GET / HTTP/1.1" 200 -') == "info"
    assert c('127.0.0.1 - - [16/Nov/2026 12:00:00] "GET /falta HTTP/1.1" 404 -') == "aviso"
    assert c('16/11 12:00:01 INFO:     1.2.3.4:0 - "POST /token HTTP/1.1" 500 Internal Server Error') == "aviso"
    assert c('2026-11-16T18:00:00Z ERR  error="..." connIndex=0') == "error"
    assert c("2026-11-16T18:00:00Z WRN Your version is outdated") == "aviso"
    assert c("2026-11-16T18:00:00Z INF Registered tunnel connection connIndex=0 location=qro01") == "ok"
    assert c("2026-11-16T18:00:00Z INF Starting metrics server") == "info"
    assert c("16/11 12:00:00 INFO:     Application startup complete.") == "ok"
    assert c("Traceback (most recent call last):") == "error"
    assert c("16/11 12:00:00 WARNING:  algo") == "aviso"
    assert c("") == "info" and c(None) == "info"


@prueba
def api_de_otra_base_es_conflicto_y_el_tunel_no_arranca():
    limpiar_marca()
    puerto = puerto_libre()
    proc = escuchar(puerto, "SAMATI_sim_e2e")
    try:
        api = L.servicio_api("api", "API", "", ["x"], cwd=str(temporal), puerto=puerto,
                             marcas=("uvicorn", "main:app", str(puerto)))
        api.calcular_estado(L.pids_escuchando(), [])
        assert api.estado[0] == "conflicto" and not api.api_segura(), api.estado
        assert not api.externo_cerrable()                       # no es uvicorn main:app: no se cierra
        tunel = L.servicio_tunel("tunel", "Túnel", "", ["no_debe_correr.exe"], cwd=str(temporal),
                                 marca=MARCA + "_tunel", api=api)
        try:
            tunel.iniciar()
            raise AssertionError("el túnel arrancó con una API ajena")
        except RuntimeError as error:
            assert "8001" in str(error) and "SAMATI_sim_e2e" in str(error)
        assert tunel.popen is None
    finally:
        proc.kill()
    proc = escuchar(puerto, None)                             # sin variable = base real SAMATI
    try:
        api.calcular_estado(L.pids_escuchando(), [])
        assert api.estado[0] == "externo" and api.api_segura(), api.estado
    finally:
        proc.kill()


@prueba
def ajeno_y_pid_reutilizado_no_se_cierran():
    limpiar_marca()
    puerto = puerto_libre()
    proc = escuchar(puerto, None)
    try:
        s = L.servicio_proceso("sitio", "Sitio", "", ["x"], cwd=str(temporal), puerto=puerto,
                               marcas=("servidor_sitio.py", str(puerto)))
        s.calcular_estado(L.pids_escuchando(), [])
        assert s.estado[0] == "externo" and not s.externo_cerrable()
        s.detener()
        assert proc.poll() is None
        s.externo.cmdline = ["python", "servidor_sitio.py", "sitio_web", str(puerto)]
        assert s.externo_cerrable() and s.externo.validado() is None
        s.detener()
        assert proc.poll() is None
    finally:
        proc.kill()


@prueba
def dos_clics_un_solo_proceso_y_pid_legible():
    limpiar_marca()
    s = L.servicio_proceso("prueba", "Prueba", "", [sys.executable, "-c", f"import time; time.sleep(20)  # {MARCA}"],
                           cwd=str(temporal))
    barrera = threading.Barrier(3)

    def clic():
        barrera.wait()
        s.iniciar()
    hilos = [threading.Thread(target=clic) for _ in range(3)]
    [h.start() for h in hilos]
    [h.join() for h in hilos]
    time.sleep(0.8)
    try:
        vivos = [p for p in psutil.process_iter(["cmdline"]) if MARCA in " ".join(p.info["cmdline"] or [])]
        assert len(vivos) == 1, f"{len(vivos)} procesos"
        assert json.loads(s.archivo_pid.read_text())["pid"] == vivos[0].pid
        assert not list(temporal.glob("*.tmp"))
    finally:
        s.detener()
        limpiar_marca()


@prueba
def en_hilo_no_repite_mientras_esta_ocupado():
    import queue

    class ventana_falsa:
        cola = queue.Queue()
    s = L.servicio_proceso("x", "X", "", ["x"], cwd=str(temporal))
    evento = threading.Event()
    assert L.lanzador.en_hilo(ventana_falsa(), [s], evento.wait) is True
    assert L.lanzador.en_hilo(ventana_falsa(), s, lambda: None) is False
    evento.set()
    time.sleep(0.2)
    assert not s.ocupado


@prueba
def proceso_que_muere_al_arrancar_da_error_claro():
    s = L.servicio_proceso("muere", "Muere", "", [sys.executable, "-c", "pass"], cwd=str(temporal))
    original = L.psutil.Process

    def falso(pid=None):
        raise psutil.NoSuchProcess(pid)
    L.psutil.Process = falso
    try:
        s.iniciar()
        raise AssertionError("no lanzó RuntimeError")
    except RuntimeError as error:
        assert "al arrancar" in str(error) and "muere.log" in str(error)
    finally:
        L.psutil.Process = original


@prueba
def hilos_registran_errores():
    hilo = threading.Thread(target=lambda: 1 / 0, name="hilo_que_falla")
    hilo.start()
    hilo.join()
    texto = (temporal / "lanzador_errores.log").read_text(encoding="utf-8")
    assert "ZeroDivisionError" in texto and "hilo_que_falla" in texto


def _api_de_prueba(puerto):
    oyente = (f"import socket, time; s = socket.socket(); s.bind(('127.0.0.1', {puerto})); s.listen(); "
              f"time.sleep(20)  # {MARCA} r7")
    return L.servicio_api("api", "API", "x", [sys.executable, "-c", oyente], cwd=str(temporal), puerto=puerto,
                          marcas=(MARCA,))


def _esperar_escucha(puerto):
    for _ in range(50):
        if L.pids_escuchando().get(puerto):
            return L.pids_escuchando()[puerto]
        time.sleep(0.1)
    raise AssertionError("no escuchó")


@prueba
def r7a20_no_hereda_samati_de_pruebas():
    """R7A-20: con SAMATI_DB_NOMBRE=SAMATI_sim_e2e heredada, la API 'real' ya no la recibe."""
    claves = {"SAMATI_DB_NOMBRE": "SAMATI_sim_e2e", "SAMATI_SECRET_KEY_FILE": r"C:\x\clave_de_prueba.txt",
              "SAMATI_MONGO_URL": "mongodb://otra:1", "SAMATI_SMTP_HOST": "smtp.ejemplo"}
    antes = {k: os.environ.get(k) for k in claves}
    os.environ.update(claves)
    puerto = puerto_libre()
    api = _api_de_prueba(puerto)
    try:
        limpio = L.entorno_limpio()
        assert "SAMATI_DB_NOMBRE" not in limpio and "SAMATI_MONGO_URL" not in limpio
        assert "SAMATI_SECRET_KEY_FILE" not in limpio and limpio["SAMATI_SMTP_HOST"] == "smtp.ejemplo"
        api.iniciar()
        hijo = psutil.Process(_esperar_escucha(puerto))
        api.calcular_estado(L.pids_escuchando(), [])
        assert hijo.environ().get("SAMATI_DB_NOMBRE") is None
        assert hijo.environ().get("SAMATI_SECRET_KEY_FILE") is None
        assert api.api_segura()
    finally:
        api.detener()
        limpiar_marca()
        for k, v in antes.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


@prueba
def r7a20_api_propia_con_otra_base_bloquea_el_tunel():
    """Defensa extra: si la API lanzada por aquí usa otra base (por lo que sea), el túnel no se abre."""
    original = L.entorno_limpio
    L.entorno_limpio = lambda base=None: {**os.environ, "SAMATI_DB_NOMBRE": "SAMATI_sim_e2e"}
    puerto = puerto_libre()
    api = _api_de_prueba(puerto)
    tunel = L.servicio_tunel("tunel", "Túnel", "x", [sys.executable, "-c", f"import time; time.sleep(20)  # {MARCA} t"],
                             cwd=str(temporal), marca=MARCA + " t", api=api)
    try:
        api.iniciar()
        _esperar_escucha(puerto)
        L.entorno_limpio = original
        api.calcular_estado(L.pids_escuchando(), [])
        assert not api.api_segura()
        try:
            tunel.iniciar()
            raise AssertionError("el túnel se inició")
        except RuntimeError as error:
            assert "SAMATI_sim_e2e" in str(error)
    finally:
        L.entorno_limpio = original
        tunel.detener()
        api.detener()
        limpiar_marca()


def _escuchar_con(puerto: int, extra: dict, argumentos=()):
    """Proceso que escucha en el puerto con esas variables SAMATI_* (y ninguna otra) y esos argumentos."""
    entorno = {k: v for k, v in os.environ.items() if not k.upper().startswith("SAMATI_")}
    entorno.update(extra)
    codigo = (f"import socket, time; s = socket.socket(); s.bind(('127.0.0.1', {puerto})); s.listen(); "
              f"time.sleep(30)  # {MARCA} r10")
    proc = subprocess.Popen([sys.executable, "-c", codigo, *argumentos], env=entorno,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        _esperar_escucha(puerto)
    except AssertionError:
        proc.kill()
        raise
    return proc


@prueba
def r10a07_variables_ajenas():
    v = L.variables_ajenas
    assert v({"SAMATI_SECRET_KEY_FILE": "x", "SAMATI_SMTP_HOST": "h", "PATH": "p"}) == ["SAMATI_SECRET_KEY_FILE"]
    assert v({"SAMATI_DB_NOMBRE": "SAMATI", "SAMATI_TELEGRAM_TOKEN": "t", "SAMATI_TOKEN": "t"}) == []
    assert v({"SAMATI_DB_NOMBRE": "SAMATI_sim_e2e", "samati_mongo_url": "m"}) == ["SAMATI_DB_NOMBRE", "samati_mongo_url"]


@prueba
def r10a07_api_con_claves_de_prueba_sin_db_nombre_bloquea_el_tunel():
    """R10A-07: una API en el puerto con SAMATI_SECRET_KEY_FILE/SAMATI_MONGO_URL de prueba y SIN SAMATI_DB_NOMBRE
    antes se veía como "externo" y el túnel la publicaba."""
    puerto = puerto_libre()
    proc = _escuchar_con(puerto, {"SAMATI_SECRET_KEY_FILE": str(temporal / "clave_prueba.txt"),
                                  "SAMATI_MONGO_URL": "mongodb://127.0.0.1:27999"})
    try:
        api = L.servicio_api("api", "API", "", ["x"], cwd=str(temporal), puerto=puerto,
                             marcas=("uvicorn", "main:app", str(puerto)))
        api.calcular_estado(L.pids_escuchando(), [])
        assert api.estado[0] == "conflicto" and not api.api_segura(), api.estado
        tunel = L.servicio_tunel("tunel", "Túnel", "", ["no_debe_correr.exe"], cwd=str(temporal),
                                 marca=MARCA + "_tunel", api=api)
        try:
            tunel.iniciar()
            raise AssertionError("el túnel arrancó con una API de prueba")
        except RuntimeError as error:
            assert "SAMATI_SECRET_KEY_FILE" in str(error) and "SAMATI_MONGO_URL" in str(error), error
        assert tunel.popen is None
    finally:
        proc.kill()
    proc = _escuchar_con(puerto, {"SAMATI_DB_NOMBRE": "SAMATI", "SAMATI_SMTP_HOST": "smtp.ejemplo"})
    try:
        api.calcular_estado(L.pids_escuchando(), [])
        assert api.estado[0] == "externo" and api.api_segura(), api.estado
    finally:
        proc.kill()


@prueba
def r10a07_tunel_no_abre_si_el_sitio_no_es_servidor_sitio():
    puerto = puerto_libre()
    sitio = L.servicio_proceso("sitio", "Sitio", "", ["x"], cwd=str(temporal), puerto=puerto,
                               marcas=("servidor_sitio.py", str(puerto)))
    tunel = L.servicio_tunel("tunel", "Túnel", "", ["no_debe_correr.exe"], cwd=str(temporal),
                             marca=MARCA + "_tunel", sitio=sitio)
    assert tunel.sitio_ajeno() is None                         # nada escuchando: el lanzador lo arrancará
    proc = _escuchar_con(puerto, {}, ("otro_servidor.py", str(puerto)))
    try:
        try:
            tunel.iniciar()
            raise AssertionError("el túnel arrancó con otro programa en el puerto del sitio")
        except RuntimeError as error:
            assert "servidor_sitio.py" in str(error) and str(puerto) in str(error), error
        assert tunel.popen is None
    finally:
        proc.kill()
    time.sleep(0.3)
    proc = _escuchar_con(puerto, {}, ("servidor_sitio.py", str(puerto)))
    try:
        assert tunel.sitio_ajeno() is None
    finally:
        proc.kill()


fallas = [r for r in resultados if r[1] != "ok"]
for nombre, estado in resultados:
    print(f"ok     {nombre}" if estado == "ok" else f"{nombre}: {estado}")
print(f"\n{len(resultados) - len(fallas)} de {len(resultados)} pruebas bien")
sys.exit(1 if fallas else 0)
