"""Auditoría R9 (R9A-01, R9A-05, R9A-06): enbedded/tools/credenciales_dron.py. mongomock (nunca un Mongo real ni la
base "SAMATI"), la carpeta privada en tmp_path y subprocess.run reemplazado (nunca esptool ni un puerto COM)."""
import argparse
import importlib.util
import os
import time
from pathlib import Path

import mongomock
import pymongo
import pytest
from pymongo.errors import ServerSelectionTimeoutError

herramientas = Path(__file__).resolve().parents[2] / "enbedded" / "tools"
base_prueba = "SAMATI_r9_cred"
uno, dos = "dron_r9_01", "dron_r9_02"


def cargar():
    spec = importlib.util.spec_from_file_location("credenciales_dron_r9", herramientas / "credenciales_dron.py")
    modulo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(modulo)
    return modulo


class caida:
    def __getitem__(self, _):
        raise ServerSelectionTimeoutError("localhost:27017: conexión rechazada (prueba)")


@pytest.fixture
def entorno(tmp_path, monkeypatch):
    monkeypatch.delenv("SAMATI_DB_NOMBRE", raising=False)
    monkeypatch.delenv("SAMATI_MONGO_URL", raising=False)
    cred = cargar()
    monkeypatch.setattr(cred, "PRIVADO", tmp_path / "priv")
    monkeypatch.setattr(cred, "LOCAL", tmp_path / "sdkconfig.defaults.local")     # nunca el de enbedded/Dron
    cliente = mongomock.MongoClient()
    for nombre in (uno, dos):
        cliente[base_prueba].machine_rt.user.insert_one({"name": nombre, "password": "x", "token_version": 0})
    monkeypatch.setattr(pymongo, "MongoClient", lambda *a, **k: cliente)
    llamadas = []

    def run(orden, **_):
        llamadas.append(orden)
        if "generate" in orden:                     # nvs_partition_gen simulado: escribe el binario pedido
            Path(orden[orden.index("generate") + 2]).write_bytes(b"NVS-" + os.urandom(8))
    monkeypatch.setattr(cred.subprocess, "run", run)
    monkeypatch.setattr("builtins.input", lambda *_: pytest.fail("no debe preguntar"))
    cred.guardar({"maquina": uno, "maq_pass": "vieja-del-archivo", "wifi_ssid": "red", "wifi_pass": "clave-wifi"})
    return cred, cliente, llamadas


def args(**extra):
    return argparse.Namespace(**{"maquina": None, "base": base_prueba, "confirmar": base_prueba,
                                 "confirmar_maquina": None, **extra})


def tv(cliente, nombre):
    return cliente[base_prueba].machine_rt.user.find_one({"name": nombre})["token_version"]


def esptool(llamadas):
    return [orden for orden in llamadas if "esptool" in orden]


# ============================================================ R9A-01
def test_r9a01_maquina_distinta_sin_confirmar_no_rota_nada(entorno, monkeypatch):
    cred, cliente, _ = entorno
    with pytest.raises(SystemExit) as salida:
        cred.rotar(args(maquina=dos, confirmar_maquina=uno))          # confirmación equivocada
    assert "máquina" in str(salida.value.code)
    monkeypatch.setattr("builtins.input", lambda *_: "")
    with pytest.raises(SystemExit):
        cred.rotar(args(maquina=dos))                                 # sin confirmar en la pregunta
    assert (tv(cliente, uno), tv(cliente, dos)) == (0, 0)
    assert "rotacion_pendiente" not in cred.leer()


def test_r9a01_maquina_distinta_confirmada_rota_esa(entorno, capsys):
    cred, cliente, _ = entorno
    cred.rotar(args(maquina=dos, confirmar_maquina=dos))
    datos = cred.leer()
    assert (tv(cliente, uno), tv(cliente, dos)) == (0, 1)
    assert datos["maquina"] == dos and datos["maq_pass"] != "vieja-del-archivo"
    salida = capsys.readouterr().out
    assert datos["maq_pass"] not in salida and "clave-wifi" not in salida and "vieja-del-archivo" not in salida


def test_r9a01_misma_maquina_no_pide_confirmarla(entorno):
    cred, cliente, _ = entorno
    cred.rotar(args(maquina=uno))
    assert (tv(cliente, uno), tv(cliente, dos)) == (1, 0)


# ============================================================ R9A-05
def test_r9a05_pendiente_se_termina_con_su_maquina_e_importar_no_la_pisa(entorno, monkeypatch):
    cred, cliente, _ = entorno
    monkeypatch.setattr(pymongo, "MongoClient", lambda *a, **k: caida())
    with pytest.raises(SystemExit):
        cred.rotar(args(maquina=dos, confirmar_maquina=dos))
    pendiente = cred.leer()["maq_pass_pendiente"]
    assert cred.leer()["rotacion_pendiente"] == {"maquina": dos, "base": base_prueba}
    #importar con otra máquina no pisa la marca ni toca nada (tampoco sdkconfig.defaults.local)
    local = 'CONFIG_DRON_MACHINE_NAME="' + uno + '"\nCONFIG_DRON_MACHINE_PASSWORD="otra-del-sdkconfig"\n'
    cred.LOCAL.write_text(local, encoding="utf-8")
    antes = cred.archivo().read_text(encoding="utf-8")
    with pytest.raises(SystemExit) as salida:
        cred.importar(None)
    assert "descartar-pendiente" in str(salida.value.code) and "otra-del-sdkconfig" not in str(salida.value.code)
    assert cred.archivo().read_text(encoding="utf-8") == antes
    assert cred.LOCAL.read_text(encoding="utf-8") == local
    #--maquina distinta de la marca se rechaza; sin --maquina se termina la de la marca, con la misma contraseña
    monkeypatch.setattr(pymongo, "MongoClient", lambda *a, **k: cliente)
    with pytest.raises(SystemExit):
        cred.rotar(args(maquina=uno))
    assert (tv(cliente, uno), tv(cliente, dos)) == (0, 0)
    cred.rotar(args())
    datos = cred.leer()
    assert (tv(cliente, uno), tv(cliente, dos)) == (0, 1)
    assert datos["maquina"] == dos and datos["maq_pass"] == pendiente and "rotacion_pendiente" not in datos


def test_r9a05_descartar_pendiente_pide_el_nombre(entorno, monkeypatch, capsys):
    cred, _, _ = entorno
    monkeypatch.setattr(pymongo, "MongoClient", lambda *a, **k: caida())
    with pytest.raises(SystemExit):
        cred.rotar(args())
    pendiente = cred.leer()["maq_pass_pendiente"]
    with pytest.raises(SystemExit):
        cred.descartar_pendiente(argparse.Namespace(confirmar="otra"))
    assert "rotacion_pendiente" in cred.leer()
    cred.descartar_pendiente(argparse.Namespace(confirmar=uno))
    datos = cred.leer()
    assert "rotacion_pendiente" not in datos and "maq_pass_pendiente" not in datos
    assert datos["maq_pass"] == "vieja-del-archivo"
    assert pendiente not in capsys.readouterr().out
    with pytest.raises(SystemExit):
        cred.descartar_pendiente(argparse.Namespace(confirmar=uno))     # ya no hay nada que descartar


def test_r9a05_importar_sin_pendiente_sigue_igual(entorno):
    cred, _, _ = entorno
    cred.LOCAL.write_text('CONFIG_DRON_MACHINE_NAME="' + dos + '"\nCONFIG_DRON_MACHINE_PASSWORD="nueva-local"\n',
                          encoding="utf-8")
    cred.importar(None)
    datos = cred.leer()
    assert datos["maquina"] == dos and datos["maq_pass"] == "nueva-local"
    assert 'CONFIG_DRON_MACHINE_PASSWORD=""' in cred.LOCAL.read_text(encoding="utf-8")


# ============================================================ R9A-06
def test_r9a06_rotar_invalida_cred_bin_y_grabar_lo_exige_nuevo(entorno):
    cred, _, llamadas = entorno
    cred.generar(None)
    assert cred.binario().is_file()
    cred.grabar(argparse.Namespace(puerto="COM_PRUEBA"))                 # al día: se graba (esptool simulado)
    assert len(esptool(llamadas)) == 1
    cred.rotar(args())
    assert not cred.binario().is_file()                                   # el de la contraseña vieja se borró
    with pytest.raises(SystemExit):
        cred.grabar(argparse.Namespace(puerto="COM_PRUEBA"))
    assert len(esptool(llamadas)) == 1
    cred.generar(None)
    cred.grabar(argparse.Namespace(puerto="COM_PRUEBA"))
    assert len(esptool(llamadas)) == 2


def test_r9a06_cred_bin_viejo_o_ajeno_no_se_graba(entorno):
    cred, _, llamadas = entorno
    cred.generar(None)
    #credenciales.json cambió después de generar (otra contraseña puesta a mano o por importar)
    time.sleep(0.02)
    datos = cred.leer()
    datos["maq_pass"] = "cambiada-despues"
    cred.guardar(datos)
    with pytest.raises(SystemExit) as salida:
        cred.grabar(argparse.Namespace(puerto="COM_PRUEBA"))
    assert "generar" in str(salida.value.code) and "cambiada-despues" not in str(salida.value.code)
    #Un cred.bin más nuevo pero sin huella (de otra herramienta o de antes de R9) tampoco
    cred.generar(None)
    cred.huella_archivo().unlink()
    with pytest.raises(SystemExit):
        cred.grabar(argparse.Namespace(puerto="COM_PRUEBA"))
    assert esptool(llamadas) == []


def test_r9a06_grabar_con_rotacion_pendiente_se_niega(entorno, monkeypatch):
    cred, _, llamadas = entorno
    cred.generar(None)
    monkeypatch.setattr(pymongo, "MongoClient", lambda *a, **k: caida())
    with pytest.raises(SystemExit):
        cred.rotar(args())
    (cred.PRIVADO / "cred.bin").write_bytes(b"BIN-VIEJO")                  # aunque alguien deje un cred.bin
    with pytest.raises(SystemExit) as salida:
        cred.grabar(argparse.Namespace(puerto="COM_PRUEBA"))
    assert "pendiente" in str(salida.value.code)
    assert esptool(llamadas) == []
