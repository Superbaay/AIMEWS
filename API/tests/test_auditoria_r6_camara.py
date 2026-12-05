"""R6A-05: el estado (last_status) de una cámara reemplazada sigue sirviéndose a los visores nuevos."""
import json
import time

from Library import security_bm
from Routers_BM import camera_rt
from conftest import pedir_token_maquina, nombre_maquina, token_usuario


def test_r6a_05_estado_de_camara_reemplazada_sigue(cliente, db):
    security_bm.limitador.reiniciar()
    t = pedir_token_maquina(cliente, nombre_maquina)
    with cliente.websocket_connect("/camera_rt/ws/machine") as cam1:
        cam1.send_text(json.dumps({"token": t}))
        assert cam1.receive_json()["type"] == "auth_ok"
        cam1.send_text(json.dumps({"framesize": 13, "nota": "estado de la conexión vieja"}))
        canal = camera_rt.channels[nombre_maquina]
        fin = time.time() + 2
        while canal.last_status is None and time.time() < fin:
            time.sleep(0.02)
        with cliente.websocket_connect("/camera_rt/ws/machine") as cam2:
            cam2.send_text(json.dumps({"token": t}))
            assert cam2.receive_json()["type"] == "auth_ok"
            with cliente.websocket_connect("/camera_rt/ws/view") as visor:
                visor.send_text(json.dumps({"token": token_usuario(), "machine": nombre_maquina}))
                ok = visor.receive_json()
    print("auth_ok del visor tras el reemplazo:", ok)
    assert ok.get("status") is None
