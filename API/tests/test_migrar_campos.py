"""Library/migrar_campos.py con mongomock: documentos viejos (onwer, hipothesis, phone_number int)
pasan a los nombres nuevos; el simulacro no escribe y correr la migración dos veces da lo mismo."""
import copy
from datetime import datetime, timezone

import mongomock
import pytest

from Library import base_model_bm, migrar_campos


def sembrar(db):
    fecha = datetime(2026, 11, 1, tzinfo=timezone.utc)
    db.engineer_log.insert_many([
        #Viejo: todo con los nombres mal escritos, evidencia incluida
        {"name": "viejo", "onwer": "ana", "number": 1, "problem": "p", "hipothesis": "h", "solution": "s",
         "result": "r", "log": "l", "date_creation": fecha, "date_update": None,
         "evidence": [{"filename": "a.png", "content_type": "image/png", "url_path": "/engineer_log/files/a.png",
                       "onwer": "ana"},
                      {"filename": "b.png", "content_type": "image/png", "url_path": "/engineer_log/files/b.png",
                       "owner": "beto", "onwer": "sobrante"}]},
        #Ya nuevo: no se toca
        {"name": "nuevo", "owner": "carla", "number": 2, "problem": "p", "hypothesis": "h", "solution": "s",
         "result": "r", "log": "l", "date_creation": fecha, "evidence": None},
        #Mezclado: tiene los dos nombres; gana el nuevo
        {"name": "mezcla", "owner": "dani", "onwer": "viejo", "number": 3, "problem": "p",
         "hipothesis": "h", "solution": "s", "result": "r", "log": "l", "date_creation": fecha, "evidence": []},
    ])
    db.ota_firmware.insert_many([{"number": 1, "onwer": "ana", "size": 10}, {"number": 2, "owner": "beto"}])
    db.user.insert_many([
        {"name": "u_int", "phone_number": 5512345678},
        {"name": "u_float", "phone_number": 5598765432.0},
        {"name": "u_texto", "phone_number": "+525511112222"},
        {"name": "u_nada", "phone_number": None},
        {"name": "u_bool", "phone_number": True},
        {"name": "u_sin"},
    ])


def foto(db):
    return {nombre: sorted((copy.deepcopy(d) for d in db[nombre].find({}, {"_id": 0})), key=repr)
            for nombre in ("engineer_log", "ota_firmware", "user")}


@pytest.fixture
def db():
    return mongomock.MongoClient().samati_migracion


def test_simulacro_no_escribe_y_cuenta(db):
    sembrar(db)
    antes = foto(db)
    conteos = migrar_campos.migrar(db, aplicar=False)
    assert foto(db) == antes
    assert conteos["engineer_log: onwer -> owner"] == 1
    assert conteos["engineer_log: onwer sobrante (ya tenía owner)"] == 1
    assert conteos["engineer_log: hipothesis -> hypothesis"] == 2
    assert conteos["engineer_log: evidence[].onwer -> owner"] == 1
    assert conteos["ota_firmware: onwer -> owner"] == 1
    assert conteos["user: phone_number número -> texto"] == 2


def test_migrar_dos_veces_da_lo_mismo(db):
    sembrar(db)
    primera = migrar_campos.migrar(db, aplicar=True)
    assert sum(primera.values()) == 1 + 1 + 2 + 1 + 1 + 2
    despues = foto(db)
    segunda = migrar_campos.migrar(db, aplicar=True)
    assert all(valor == 0 for valor in segunda.values()), segunda
    assert foto(db) == despues
    assert all(valor == 0 for valor in migrar_campos.migrar(db, aplicar=False).values())

    viejo = db.engineer_log.find_one({"name": "viejo"}, {"_id": 0})
    assert viejo["owner"] == "ana" and viejo["hypothesis"] == "h"
    assert "onwer" not in viejo and "hipothesis" not in viejo
    assert [e["owner"] for e in viejo["evidence"]] == ["ana", "beto"]
    assert all("onwer" not in e for e in viejo["evidence"])
    mezcla = db.engineer_log.find_one({"name": "mezcla"})
    assert mezcla["owner"] == "dani" and "onwer" not in mezcla and mezcla["evidence"] == []
    assert db.engineer_log.find_one({"name": "nuevo"})["evidence"] is None
    assert db.ota_firmware.find_one({"number": 1})["owner"] == "ana"
    assert "onwer" not in db.ota_firmware.find_one({"number": 1})
    telefonos = {u["name"]: u.get("phone_number") for u in db.user.find()}
    assert telefonos == {"u_int": "5512345678", "u_float": "5598765432", "u_texto": "+525511112222",
                         "u_nada": None, "u_bool": True, "u_sin": None}
    #El BaseModel lee el documento migrado y lo vuelve a escribir con los nombres nuevos
    modelo = base_model_bm.engineer_log(**viejo)
    assert modelo.model_dump()["owner"] == "ana" and modelo.evidence[0].owner == "ana"


def test_modelo_lee_documentos_sin_migrar(db):
    """Compatibilidad: la API lee los nombres viejos y escribe solo los nuevos."""
    sembrar(db)
    viejo = db.engineer_log.find_one({"name": "viejo"}, {"_id": 0})
    guardado = base_model_bm.engineer_log(**viejo).model_dump()
    assert guardado["owner"] == "ana" and guardado["hypothesis"] == "h"
    assert "onwer" not in guardado and "hipothesis" not in guardado
    assert "onwer" not in guardado["evidence"][0]


def test_cli_simulacro_por_defecto(monkeypatch, capsys, db):
    sembrar(db)
    import Library.db_bm
    monkeypatch.setattr(Library.db_bm, "db", db)
    antes = foto(db)
    assert migrar_campos.main([]) == 0
    assert foto(db) == antes
    salida = capsys.readouterr().out
    assert "simulacro" in salida and "--aplicar" in salida
    assert migrar_campos.main(["--aplicar"]) == 0
    assert db.engineer_log.count_documents({"onwer": {"$exists": True}}) == 0
