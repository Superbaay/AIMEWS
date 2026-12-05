"""R6A-02 (complemento): el nombre del login no tiene tope de largo; la clave del registro guarda el nombre
entero durante 1 h aunque la IP ya esté bloqueada."""
import tracemalloc
from Library import security_bm


def test_r6a_02b_nombre_de_1_mb_queda_en_el_registro(cliente):
    lim = security_bm.limitador
    lim.reiniciar()
    for i in range(40):
        cliente.post("/token", data={"username": f"x{i}", "password": "y"})
    tracemalloc.start()
    antes = tracemalloc.get_traced_memory()[0]
    codigos = set()
    for i in range(50):
        r = cliente.post("/token", data={"username": f"{i}" + "A" * 1_000_000, "password": "y"})
        codigos.add(r.status_code)
    despues = tracemalloc.get_traced_memory()[0]
    tracemalloc.stop()
    largos = sorted((len(k[1]) for k in lim.registro if k[1] and len(k[1]) > 1000), reverse=True)
    lim.reiniciar()
    print(f"50 logins con nombre de 1 MB (respuestas {codigos}) -> {len(largos)} claves de ~{largos[0] if largos else 0} B "
          f"retenidas; memoria Python +{(despues - antes) / 1e6:.0f} MB")
    assert not largos
