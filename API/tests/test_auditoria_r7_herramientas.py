"""Auditoría R7 (R7A-21): ota_subir.py y calibrar_motores_camara.py no siguen redirecciones con credenciales
y no mandan la clave OTA a una --api que no es de esta PC. Solo servidores HTTP locales de prueba."""
import http.server
import importlib.util
import socket
import sys
import threading
import urllib.request
from pathlib import Path

import pytest

herramientas = Path(__file__).resolve().parents[2] / "enbedded" / "tools"


def cargar(nombre):
    spec = importlib.util.spec_from_file_location(f"{nombre}_r7", herramientas / f"{nombre}.py")
    modulo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(modulo)
    return modulo


def puerto_libre():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


@pytest.fixture
def redireccion():
    """A (127.0.0.1) redirige con 302 a B (localhost, otro puerto), que anota lo que recibe."""
    recibido = {}
    pa, pb = puerto_libre(), puerto_libre()

    class Redirige(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            self.send_response(302)
            self.send_header("Location", f"http://localhost:{pb}/robado")
            self.send_header("Content-Length", "0")
            self.end_headers()

        def log_message(self, *a):
            pass

    class Atacante(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            recibido["X-OTA-Key"] = self.headers.get("X-OTA-Key")
            recibido["Authorization"] = self.headers.get("Authorization")
            cuerpo = b'{"connected": false}'
            self.send_response(200)
            self.send_header("Content-Length", str(len(cuerpo)))
            self.end_headers()
            self.wfile.write(cuerpo)

        def log_message(self, *a):
            pass
    servidores = [http.server.HTTPServer(("127.0.0.1", p), c) for p, c in ((pa, Redirige), (pb, Atacante))]
    for s in servidores:
        threading.Thread(target=s.serve_forever, daemon=True).start()
    yield pa, recibido
    for s in servidores:
        s.shutdown()


def test_r7a21_ota_subir_no_sigue_redirecciones(redireccion):
    ota = cargar("ota_subir")
    pa, recibido = redireccion
    with pytest.raises(SystemExit):
        ota.pedir(f"http://127.0.0.1:{pa}", "GET", "/ota/status?machine=x", "CLAVE_OTA_DE_PRUEBA")
    assert recibido == {}


def test_r7a21_ota_subir_no_manda_la_clave_a_una_api_remota(monkeypatch, tmp_path):
    ota = cargar("ota_subir")
    clave = tmp_path / "clave.txt"
    clave.write_text("CLAVE")
    monkeypatch.setattr(ota, "ruta_clave", clave)
    pedidos = []
    monkeypatch.setattr(ota, "pedir", lambda *a, **k: pedidos.append(a))
    monkeypatch.setattr(sys, "argv", ["ota_subir.py", "--api", "http://api.ejemplo.invalid", "--sin-compilar"])
    with pytest.raises(SystemExit):
        ota.main()
    assert pedidos == []
    assert ota.es_local("http://127.0.0.1:8001") and not ota.es_local("https://api.superbaay.dev")


def test_r7a21_calibrar_no_sigue_redirecciones(redireccion):
    pytest.importorskip("numpy")
    cal = cargar("calibrar_motores_camara")
    pa, recibido = redireccion
    req = urllib.request.Request(f"http://127.0.0.1:{pa}/ws/drones", headers={"Authorization": "Bearer SECRETO"})
    with pytest.raises(SystemExit):
        cal.abrir_url(req)
    assert recibido == {}
    assert cal.api_insegura("http://api.superbaay.dev")
    assert not cal.api_insegura("https://api.superbaay.dev") and not cal.api_insegura("http://127.0.0.1:8001")
