"""Auditoría R7: servidor_sitio.py (R7A-02, R7A-11, R7A-12). Nunca se abre un COM: los nombres COM/LPT
solo se prueban con ruta_prohibida (sin tocar el disco); por HTTP solo se pide NUL, que es inocuo."""
import ctypes
import http.client
import importlib.util
import os
import socket
import sys
import threading
import time
from pathlib import Path

import pytest

ruta_sitio = Path(__file__).resolve().parents[2] / "servidor_sitio.py"


def cargar():
    spec = importlib.util.spec_from_file_location("servidor_sitio_r7", ruta_sitio)
    modulo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(modulo)
    return modulo


def arrancar(modulo, carpeta):
    servidor = modulo.crear_servidor(str(carpeta), 0)
    servidor.RequestHandlerClass.log_message = lambda *a: None
    threading.Thread(target=servidor.serve_forever, daemon=True).start()
    return servidor, servidor.server_address[1]


def pedir(puerto, ruta, timeout=10):
    conexion = http.client.HTTPConnection("127.0.0.1", puerto, timeout=timeout)
    conexion.request("GET", ruta)
    respuesta = conexion.getresponse()
    datos = respuesta.read()
    conexion.close()
    return respuesta.status, datos


def nombre_corto(ruta: Path) -> str | None:
    if sys.platform != "win32":
        return None
    buf = ctypes.create_unicode_buffer(600)
    ctypes.windll.kernel32.GetShortPathNameW(str(ruta), buf, 600)
    corto = os.path.basename(buf.value)
    return corto if corto and corto.lower() != ruta.name.lower() else None


@pytest.fixture(scope="module")
def sitio(tmp_path_factory):
    modulo = cargar()
    carpeta = tmp_path_factory.mktemp("sitio_r7")
    (carpeta / "index.html").write_text("hola")
    (carpeta / "panel").mkdir()
    (carpeta / "panel" / "index.html").write_text("panel")
    (carpeta / "panel" / "guia_del_sitio.excalidraw").write_text("x" * 100)
    (carpeta / "mapas").mkdir()
    (carpeta / "mapas" / "estilo.json").write_text("{}")
    (carpeta / "vendor").mkdir()
    (carpeta / "vendor" / "LICENSE").write_text("licencia")
    for nombre in ("password_wifi.json", "credenciales_dron.json", "respaldo_base.sqlite", "deploy_keys.json",
                   "config.json", "contrasenas.txt", "clave_api.js"):
        (carpeta / nombre).write_text("secreto")
    servidor, puerto = arrancar(modulo, carpeta)
    yield modulo, puerto, carpeta
    servidor.shutdown()


@pytest.mark.parametrize("ruta", ["/COM8", "/com1", "/panel_control/COM5.html", "/LPT1.js", "/AUX", "/CON",
                                  "/nul.txt", "/PRN.html", "/CONIN$", "/conout$.js", "/CLOCK$", "/COM8 .html",
                                  "/carpeta/aux/index.html", "/COM¹", "/lpt².css", "/x/GUIDE_~1.EXC", "/PASSWO~1.JSO"])
def test_r7a02_r7a11_rutas_de_dispositivo_y_8_3_prohibidas(ruta):
    assert cargar().ruta_prohibida(ruta) is True


def test_r7a02_nul_por_http_da_404(sitio):
    _, puerto, _ = sitio
    assert pedir(puerto, "/NUL")[0] == 404
    assert pedir(puerto, "/panel/nul.html")[0] == 404
    assert pedir(puerto, "/noexiste.html")[0] == 404


@pytest.mark.parametrize("ruta", ["/password_wifi.json", "/credenciales_dron.json", "/respaldo_base.sqlite",
                                  "/deploy_keys.json", "/config.json", "/contrasenas.txt", "/clave_api.js",
                                  "/panel/guia_del_sitio.excalidraw", "/vendor/"])
def test_r7a11_lista_blanca(sitio, ruta):
    _, puerto, _ = sitio
    assert pedir(puerto, ruta)[0] == 404


def test_r7a11_lo_normal_se_sirve(sitio):
    _, puerto, _ = sitio
    assert pedir(puerto, "/index.html") == (200, b"hola")
    assert pedir(puerto, "/") == (200, b"hola")
    assert pedir(puerto, "/panel/") == (200, b"panel")
    assert pedir(puerto, "/mapas/estilo.json")[0] == 200
    assert pedir(puerto, "/vendor/LICENSE")[0] == 200


def test_r7a11_nombre_corto_no_sirve(sitio):
    _, puerto, carpeta = sitio
    probados = 0
    for archivo in (carpeta / "panel" / "guia_del_sitio.excalidraw", carpeta / "password_wifi.json",
                    carpeta / "credenciales_dron.json"):
        corto = nombre_corto(archivo)
        if corto is None:
            continue
        probados += 1
        relativo = archivo.parent.relative_to(carpeta).as_posix()
        ruta = f"/{relativo}/{corto}" if relativo != "." else f"/{corto}"
        assert pedir(puerto, ruta.replace("//", "/"))[0] == 404, ruta
    if not probados:
        pytest.skip("el volumen no genera nombres 8.3")


def test_r7a02_archivo_servible_exige_archivo_regular_dentro(sitio, tmp_path):
    modulo, _, carpeta = sitio
    assert modulo.archivo_servible(str(carpeta), str(carpeta / "index.html"))
    assert not modulo.archivo_servible(str(carpeta), str(carpeta / "panel"))
    assert not modulo.archivo_servible(str(carpeta), str(tmp_path / "fuera.html"))
    assert not modulo.archivo_servible(str(carpeta), str(carpeta / "config.json"))


def test_r7a12_goteo_no_deja_sin_servicio(tmp_path):
    modulo = cargar()
    modulo.max_conexiones = 4
    modulo.plazo_peticion_s = 1.5
    (tmp_path / "index.html").write_text("hola")
    servidor, puerto = arrancar(modulo, tmp_path)
    parar = threading.Event()

    def gotear():
        s = socket.create_connection(("127.0.0.1", puerto))
        s.sendall(b"POST /mission_plans HTTP/1.1\r\nHost: x\r\nContent-Length: 1000000\r\n\r\n")
        while not parar.is_set():
            try:
                s.sendall(b"a")
            except OSError:
                return
            time.sleep(0.5)                     # mucho menos que el timeout por lectura (30 s)
    hilos = [threading.Thread(target=gotear, daemon=True) for _ in range(4)]
    for h in hilos:
        h.start()
    time.sleep(0.3)
    try:
        t0 = time.monotonic()
        estado, _ = pedir(puerto, "/index.html", timeout=8)
        assert estado == 200 and time.monotonic() - t0 < 6
    finally:
        parar.set()
        servidor.shutdown()
