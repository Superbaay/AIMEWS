"""MongoDB caído: la API responde rápido (503 / WebSocket 1013) en lugar de colgarse 30 s."""
import pytest
from pymongo.errors import ServerSelectionTimeoutError
from starlette.websockets import WebSocketDisconnect

from Library import db_bm, ws_bm
from Routers_BM import machine_rt


class base_caida:
    """Imita a pymongo cuando el servicio MongoDB no contesta."""
    def __getattr__(self, nombre):
        raise ServerSelectionTimeoutError("localhost:27017: conexión rechazada (prueba)")

    def __getitem__(self, nombre):
        return self.__getattr__(nombre)


def test_salud_con_mongo(cliente):
    r = cliente.get("/salud")
    assert r.status_code == 200
    assert r.json() == {"api": "ok", "mongo": "ok"}


def test_salud_sin_mongo(cliente, monkeypatch):
    monkeypatch.setattr(db_bm, "db", base_caida())
    r = cliente.get("/salud")
    assert r.status_code == 503
    assert r.json() == {"api": "ok", "mongo": "caido"}


def test_ruta_sin_mongo_da_503(cliente, monkeypatch):
    monkeypatch.setattr(machine_rt, "db", base_caida())
    r = cliente.post("/machine_rt/token_machine", data={"username": "x", "password": "y"})
    assert r.status_code == 503
    assert r.json() == {"detail": "Base de datos no disponible"}
    assert r.headers["retry-after"] == "15"


def test_ws_dron_sin_mongo_cierra_1013(cliente, token_maquina, monkeypatch):
    def falla(nombre):
        raise ServerSelectionTimeoutError("prueba")
    monkeypatch.setattr(ws_bm, "machine_exists", falla)
    with cliente.websocket_connect("/ws/machine") as ws:
        ws.send_json({"token": token_maquina})
        with pytest.raises(WebSocketDisconnect) as cierre:
            ws.receive_json()
    assert cierre.value.code == 1013


def test_timeout_corto():
    assert db_bm.mongo_timeout_ms <= 5000
