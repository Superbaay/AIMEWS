"""Auditoría R10 (herramientas de la PC): R10A-02 (calibrar_motores_camara.py con la telemetría de OTRO dron),
R10A-04 (credenciales_dron.py generar con la carpeta privada en otro volumen) y la nota de rotar --maquina X sobre el
archivo de Y. Sin red, sin webcam, sin ffmpeg, sin esptool ni puertos COM: el WebSocket, el reloj y subprocess se
reemplazan; la base es mongomock (nunca "SAMATI")."""
import importlib.util
import json
import os
import sys
import threading
import time
import types
from pathlib import Path

import pytest

from test_auditoria_r9_herramientas import args, dos, entorno, tv, uno  # noqa: F401 - entorno es un fixture

herramientas = Path(__file__).resolve().parents[2] / "enbedded" / "tools"


# ============================================================ R10A-02
class ws_falso:
    """/ws del panel: repite la telemetría de cada dron (como la API, que manda la de TODOS a todos los paneles)."""

    def __init__(self, vuelos: dict):
        self.vuelos = vuelos
        self.enviados = []
        self.fin = threading.Event()

    def send(self, texto):
        self.enviados.append(json.loads(texto))

    def __iter__(self):
        while not self.fin.is_set():
            for maquina, vuelo in self.vuelos.items():
                yield json.dumps({"tipo": "telemetria", "machine": maquina,
                                  "datos": {"vuelo": {**vuelo, "motores_us": [1000] * 4}}})
            time.sleep(0.005)


class reloj_falso:
    """time.monotonic/sleep de la herramienta: sleep avanza el reloj al instante (y deja correr el hilo del ws)."""

    def __init__(self):
        self.t = 1000.0

    def monotonic(self):
        return self.t

    def sleep(self, segundos):
        self.t += segundos
        time.sleep(0.03)


@pytest.fixture
def calibrar(monkeypatch, tmp_path):
    def correr(vuelos, maquina="dron_A"):
        ws = ws_falso(vuelos)
        cliente = types.ModuleType("websockets.sync.client")
        cliente.connect = lambda url, open_timeout=10: ws
        for nombre, modulo in (("websockets", types.ModuleType("websockets")),
                               ("websockets.sync", types.ModuleType("websockets.sync")),
                               ("websockets.sync.client", cliente)):
            monkeypatch.setitem(sys.modules, nombre, modulo)
        spec = importlib.util.spec_from_file_location("calibrar_r10", herramientas / "calibrar_motores_camara.py")
        modulo = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(modulo)
        modulo.time = reloj_falso()
        modulo.grabar = lambda *a, **k: types.SimpleNamespace(poll=lambda: 0, wait=lambda timeout=None: 0,
                                                               terminate=lambda: None)

        def sin_analisis(*_a, **_k):
            raise SystemExit("(análisis omitido en la prueba)")
        modulo.cuadros_gris = sin_analisis
        monkeypatch.setenv("SAMATI_TOKEN", "token_falso")
        monkeypatch.setattr(sys, "argv", ["calibrar", "--api", "http://127.0.0.1:9", "--maquina", maquina,
                                          "--motores", "1", "--us", "1150", "--salida", str(tmp_path)])
        try:
            with pytest.raises(SystemExit) as salida:
                modulo.main()
        finally:
            ws.fin.set()
        pruebas = [m for m in ws.enviados if m.get("action") == "probar_motor"]
        return str(salida.value.code), pruebas
    return correr


def test_r10a_02_otro_dron_en_banco_no_habilita_probar_motor_al_elegido(calibrar):
    motivo, pruebas = calibrar({"dron_A": {"estado": "ARMADO", "modo": "vuelo"},
                                "dron_B": {"estado": "DESARMADO", "modo": "banco"}})
    assert pruebas == [], "a dron_A (ARMADO) le llegó probar_motor"
    assert "ARMADO" in motivo


def test_r10a_02_sin_telemetria_del_elegido_no_manda_nada(calibrar):
    motivo, pruebas = calibrar({"dron_B": {"estado": "DESARMADO", "modo": "banco"}})
    assert pruebas == [] and "dron_A" in motivo


def test_r10a_02_el_elegido_en_banco_si_prueba(calibrar):
    motivo, pruebas = calibrar({"dron_A": {"estado": "DESARMADO", "modo": "banco"},
                                "dron_B": {"estado": "ARMADO", "modo": "vuelo"}})
    assert [(p["machine"], p["motor"], p["us"]) for p in pruebas] == [("dron_A", 1, 1150)]
    assert "análisis omitido" in motivo


# ============================================================ R10A-04
def test_r10a_04_generar_arma_el_binario_dentro_de_la_carpeta_privada(entorno, monkeypatch):  # noqa: F811
    cred, _, llamadas = entorno
    privado = cred.PRIVADO.resolve()
    reemplazar = os.replace

    def replace_de_un_volumen(origen, destino):
        #Simula SAMATI_CRED_DIR en otra unidad: os.replace desde fuera de la carpeta privada falla (WinError 17)
        if not Path(origen).resolve().is_relative_to(privado):
            raise OSError(17, "The system cannot move the file to a different disk drive")
        return reemplazar(origen, destino)
    monkeypatch.setattr(cred.os, "replace", replace_de_un_volumen)
    cred.generar(None)
    assert cred.binario().is_file() and cred.huella_archivo().is_file()
    generado = [orden for orden in llamadas if "generate" in orden][0]
    csv, salida = (Path(orden).resolve() for orden in generado[generado.index("generate") + 1:][:2])
    assert csv.is_relative_to(privado) and salida.is_relative_to(privado)
    assert sorted(p.name for p in cred.PRIVADO.iterdir()) == ["cred.bin", "cred.huella", "credenciales.json"]


# ============================================================ Nota R10: rotar X sobre el archivo de Y
def test_nota_r10_rotar_otra_maquina_conserva_la_contrasena_de_la_anterior(entorno, capsys):  # noqa: F811
    cred, cliente, _ = entorno
    cred.generar(None)
    cred.rotar(args(maquina=dos, confirmar_maquina=dos))
    datos = cred.leer()
    assert (tv(cliente, uno), tv(cliente, dos)) == (0, 1)
    assert datos["maquina"] == dos and datos["maq_pass_anteriores"] == {uno: "vieja-del-archivo"}
    assert not cred.binario().is_file()
    salida = capsys.readouterr().out
    assert "maq_pass_anteriores" in salida and "vieja-del-archivo" not in salida and datos["maq_pass"] not in salida
    #recuperar vuelve a la máquina anterior (sin tocar la base) y guarda la de dos
    cred.recuperar(types.SimpleNamespace(maquina=uno))
    datos = cred.leer()
    assert datos["maquina"] == uno and datos["maq_pass"] == "vieja-del-archivo"
    assert set(datos["maq_pass_anteriores"]) == {dos}
    assert (tv(cliente, uno), tv(cliente, dos)) == (0, 1)
    assert "vieja-del-archivo" not in capsys.readouterr().out
    #Rotar la misma máquina no guarda nada de más
    cred.rotar(args(maquina=uno))
    assert set(cred.leer().get("maq_pass_anteriores", {})) == {dos}


def test_nota_r10_recuperar_sin_guardada_o_con_pendiente_se_niega(entorno):  # noqa: F811
    cred, _, _ = entorno
    with pytest.raises(SystemExit):
        cred.recuperar(types.SimpleNamespace(maquina=dos))
    datos = cred.leer()
    datos["rotacion_pendiente"] = {"maquina": uno, "base": "x"}
    datos["maq_pass_anteriores"] = {dos: "otra"}
    cred.guardar(datos)
    with pytest.raises(SystemExit) as salida:
        cred.recuperar(types.SimpleNamespace(maquina=dos))
    assert "pendiente" in str(salida.value.code) and cred.leer()["maquina"] == uno
