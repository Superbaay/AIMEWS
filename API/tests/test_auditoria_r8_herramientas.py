"""Auditoría R8 (R8A-05): enbedded/tools/credenciales_dron.py rotar. mongomock (nunca un Mongo real ni la base
"SAMATI") y la carpeta privada en tmp_path. Fallaba antes de la corrección."""
import argparse
import importlib.util
import json
from pathlib import Path

import bcrypt
import mongomock
import pymongo
import pytest
from pymongo.errors import ServerSelectionTimeoutError

herramientas = Path(__file__).resolve().parents[2] / "enbedded" / "tools"
base_prueba = "SAMATI_r8_cred"
maquina = "kanan_r8"


def cargar():
    spec = importlib.util.spec_from_file_location("credenciales_dron_r8", herramientas / "credenciales_dron.py")
    modulo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(modulo)
    return modulo


@pytest.fixture
def entorno(tmp_path, monkeypatch):
    monkeypatch.delenv("SAMATI_DB_NOMBRE", raising=False)
    monkeypatch.delenv("SAMATI_MONGO_URL", raising=False)
    cred = cargar()
    monkeypatch.setattr(cred, "PRIVADO", tmp_path / "priv")
    cliente = mongomock.MongoClient()
    for base in (base_prueba, "SAMATI_sim_e2e_r8"):
        cliente[base].machine_rt.user.insert_one({"name": maquina, "password": "viejo", "token_version": 3})
    monkeypatch.setattr(pymongo, "MongoClient", lambda *a, **k: cliente)
    cred.guardar({"maquina": maquina, "maq_pass": "vieja-del-archivo", "wifi_ssid": "red", "wifi_pass": "clave-wifi"})
    return cred, cliente


def args(base=base_prueba, confirmar=base_prueba):
    return argparse.Namespace(maquina=maquina, base=base, confirmar=confirmar)


def version(cliente, base):
    return cliente[base].machine_rt.user.find_one({"name": maquina})["token_version"]


def test_r8a05_base_de_prueba_del_entorno_se_rechaza_sin_base_explicita(entorno, monkeypatch):
    cred, cliente = entorno
    monkeypatch.setenv("SAMATI_DB_NOMBRE", "SAMATI_sim_e2e_r8")
    with pytest.raises(SystemExit) as salida:
        cred.rotar(argparse.Namespace(maquina=maquina))           # como lo llamaba el arnés del auditor
    assert "--base" in str(salida.value.code)
    assert version(cliente, "SAMATI_sim_e2e_r8") == 3
    assert cred.leer()["maq_pass"] == "vieja-del-archivo"


def test_r8a05_base_por_defecto_es_la_real(monkeypatch):
    cred = cargar()
    monkeypatch.delenv("SAMATI_DB_NOMBRE", raising=False)
    assert cred.base_destino(argparse.Namespace()) == "SAMATI"
    monkeypatch.setenv("SAMATI_DB_NOMBRE", "SAMATI")
    assert cred.base_destino(argparse.Namespace(base=None)) == "SAMATI"
    monkeypatch.setenv("SAMATI_DB_NOMBRE", "SAMATI_sim_e2e")
    assert cred.base_destino(argparse.Namespace(base="SAMATI_sim_e2e")) == "SAMATI_sim_e2e"


def test_r8a05_sin_confirmar_la_base_no_cambia_nada(entorno, monkeypatch):
    cred, cliente = entorno
    with pytest.raises(SystemExit):
        cred.rotar(args(confirmar="SAMATI"))
    monkeypatch.setattr("builtins.input", lambda *_: "otra")
    with pytest.raises(SystemExit):
        cred.rotar(args(confirmar=None))
    assert version(cliente, base_prueba) == 3
    assert "rotacion_pendiente" not in cred.leer()


def test_r8a05_rota_muestra_la_base_y_nunca_la_contrasena(entorno, monkeypatch, capsys):
    cred, cliente = entorno
    preguntas = []
    monkeypatch.setattr("builtins.input", lambda texto: preguntas.append(texto) or base_prueba)
    cred.rotar(args(confirmar=None))
    datos = cred.leer()
    salida = capsys.readouterr().out + "".join(preguntas)
    assert base_prueba in salida
    assert datos["maq_pass"] not in salida and "clave-wifi" not in salida
    assert "maq_pass_pendiente" not in datos and "rotacion_pendiente" not in datos
    guardada = cliente[base_prueba].machine_rt.user.find_one({"name": maquina})
    assert bcrypt.checkpw(datos["maq_pass"].encode(), guardada["password"].encode())
    assert guardada["token_version"] == 4
    assert datos["wifi_pass"] == "clave-wifi"


def test_r8a05_si_el_archivo_no_se_puede_escribir_la_base_no_cambia(entorno, monkeypatch):
    cred, cliente = entorno

    def falla(_):
        raise PermissionError("carpeta privada sin permiso de escritura (prueba)")
    monkeypatch.setattr(cred, "guardar", falla)
    with pytest.raises(PermissionError):
        cred.rotar(args())
    assert version(cliente, base_prueba) == 3


def test_r8a05_si_la_base_falla_queda_pendiente_y_se_termina_con_la_misma(entorno, monkeypatch):
    cred, cliente = entorno

    class caida:
        def __getitem__(self, _):
            raise ServerSelectionTimeoutError("localhost:27017: conexión rechazada (prueba)")
    monkeypatch.setattr(pymongo, "MongoClient", lambda *a, **k: caida())
    with pytest.raises(SystemExit) as salida:
        cred.rotar(args())
    assert "PENDIENTE" in str(salida.value.code)
    datos = cred.leer()
    pendiente = datos["maq_pass_pendiente"]
    assert datos["rotacion_pendiente"] == {"maquina": maquina, "base": base_prueba}
    assert datos["maq_pass"] == "vieja-del-archivo"          # la base sigue con la vieja: cred.bin no cambia
    with pytest.raises(SystemExit):
        cred.generar(None)                                     # no se arma cred.bin con una rotación a medias
    #La base vuelve: rotar termina con la MISMA contraseña nueva (no se pierde)
    monkeypatch.setattr(pymongo, "MongoClient", lambda *a, **k: cliente)
    cred.rotar(args())
    datos = cred.leer()
    assert datos["maq_pass"] == pendiente and "rotacion_pendiente" not in datos
    guardada = cliente[base_prueba].machine_rt.user.find_one({"name": maquina})
    assert bcrypt.checkpw(pendiente.encode(), guardada["password"].encode())


def test_r8a05_escritura_atomica(entorno, monkeypatch):
    cred, _ = entorno
    antes = cred.archivo().read_text(encoding="utf-8")

    def reemplazo_falla(*_):
        raise OSError("disco lleno (prueba)")
    monkeypatch.setattr(cred.os, "replace", reemplazo_falla)
    with pytest.raises(OSError):
        cred.guardar({"maquina": maquina, "maq_pass": "otra"})
    assert cred.archivo().read_text(encoding="utf-8") == antes
    assert [p.name for p in cred.PRIVADO.iterdir()] == ["credenciales.json"]
    assert json.loads(antes)["maq_pass"] == "vieja-del-archivo"


def test_r8a05_url_sin_credenciales():
    cred = cargar()
    assert cred.url_sin_credenciales("mongodb://admin:secreta@10.0.0.2:27017/?a=b") == "mongodb://***@10.0.0.2:27017/?a=b"
    assert cred.url_sin_credenciales("mongodb://127.0.0.1:27017") == "mongodb://127.0.0.1:27017"
