"""Pruebas de la auditoría R10 (corregidas por el orquestador)."""
from Library import mapa_bm
from Routers_BM import drone_ws_rt


def test_r10a_08_entero_gigante_no_rompe():
    gigante = int("9" * 401)
    assert drone_ws_rt.is_number(gigante) is False
    assert mapa_bm.es_numero(gigante) is False
    assert mapa_bm.coordenada_valida(gigante, 0) is False
    assert drone_ws_rt.is_number(5) and mapa_bm.es_numero(-86.85)


def test_r10a_01_salud_responde(cliente):
    r1, r2 = cliente.get("/salud"), cliente.get("/salud")
    assert r1.status_code in (200, 503) and r1.json() == r2.json()
