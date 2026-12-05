"""Avisos de alertas a Protección Civil (Library/notificaciones_bm.py; pendiente de tinghts_to_fix.md).

Nunca se conecta a un servidor real: smtplib.SMTP y urlopen se reemplazan por dobles.
"""
import threading
import time
from datetime import datetime, timezone

import pytest

from conftest import token_usuario
from Library import misiones_bm, notificaciones_bm

SECRETO_BOT = "123456:SECRETO-DEL-BOT"
CLAVE_SMTP = "clave-smtp-secreta"


def auth(token=None):
    return {"Authorization": f"Bearer {token or token_usuario()}"}


class SMTPFalso:
    """Doble de smtplib.SMTP: guarda lo enviado; falla las primeras 'fallas' veces."""
    enviados = []
    fallas = 0
    llamadas = 0

    def __init__(self, host, puerto, timeout=None):
        type(self).llamadas += 1
        if type(self).llamadas <= type(self).fallas:
            raise OSError("conexión rechazada")
        self.host, self.puerto, self.timeout = host, puerto, timeout

    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False

    def starttls(self, context=None):
        assert context is not None          # TLS verificado, no starttls() a ciegas

    def login(self, usuario, clave):
        assert clave == CLAVE_SMTP

    def send_message(self, correo):
        type(self).enviados.append(correo)


@pytest.fixture
def smtp(monkeypatch):
    SMTPFalso.enviados, SMTPFalso.fallas, SMTPFalso.llamadas = [], 0, 0
    monkeypatch.setattr(notificaciones_bm.smtplib, "SMTP", SMTPFalso)
    monkeypatch.setattr(notificaciones_bm, "dormir", lambda s: None)
    for clave, valor in {"SAMATI_SMTP_HOST": "smtp.prueba", "SAMATI_SMTP_USUARIO": "samati",
                         "SAMATI_SMTP_CLAVE": CLAVE_SMTP, "SAMATI_SMTP_DE": "samati@prueba.mx",
                         "SAMATI_SMTP_PARA": "pc@prueba.mx, otro@prueba.mx"}.items():
        monkeypatch.setenv(clave, valor)
    return SMTPFalso


def crear_alerta(db, numero, **extra):
    db.alerts.delete_many({"number": numero})
    alerta = {"number": numero, "mission_number": 7, "machine": "sim_prueba", "indice": 0,
              "latitud": 21.161234567, "longitud": -86.851234567, "profundidad_m": 0.314, "umbral_m": 0.15,
              "mensaje": "ALERTA\r\nBcc: intruso@x.mx", "estado": "pendiente",
              "date": datetime(2026, 12, 4, 20, 0, tzinfo=timezone.utc), **extra}
    db.alerts.insert_one(dict(alerta))
    return alerta


def test_apagado_por_defecto_no_conecta(db, monkeypatch):
    def prohibido(*a, **k):
        raise AssertionError("no debe conectarse sin configuración")
    monkeypatch.setattr(notificaciones_bm.smtplib, "SMTP", prohibido)
    monkeypatch.setattr(notificaciones_bm.urllib.request, "urlopen", prohibido)
    assert notificaciones_bm.canales_activos() == []
    crear_alerta(db, 9001)
    assert notificaciones_bm.notificar(9001) == {"estado": "apagado"}
    notificaciones_bm.notificar_en_segundo_plano({"number": 9001})
    assert "notificacion" not in db.alerts.find_one({"number": 9001})


def test_correo_enviado_con_datos_limpios(db, smtp):
    crear_alerta(db, 9002)
    estado = notificaciones_bm.notificar(9002)
    assert estado["estado"] == "enviada" and estado["canales"]["correo"]["intentos"] == 1
    correo = smtp.enviados[0]
    cuerpo = correo.get_content()
    assert correo["To"] == "pc@prueba.mx, otro@prueba.mx"
    assert "21.161235, -86.851235" in cuerpo and "https://www.google.com/maps?q=21.161235,-86.851235" in cuerpo
    assert "0.31 m" in correo["Subject"]
    assert "\r\nBcc" not in cuerpo and "Bcc" not in correo        # sin inyección de cabeceras
    guardada = db.alerts.find_one({"number": 9002})
    assert guardada["notificacion"]["estado"] == "enviada"
    assert CLAVE_SMTP not in str(guardada)


def test_una_sola_vez_sin_forzar(db, smtp, monkeypatch):
    crear_alerta(db, 9003)
    assert notificaciones_bm.notificar(9003)["estado"] == "enviada"
    assert notificaciones_bm.notificar(9003) == {"estado": "ya_avisada"}
    assert len(smtp.enviados) == 1
    #Reenvío manual: no antes de espera_reenvio_s (R4A-08)
    assert notificaciones_bm.notificar(9003, forzar=True) == {"estado": "reciente"}
    assert len(smtp.enviados) == 1
    monkeypatch.setattr(notificaciones_bm, "espera_reenvio_s", -1)   # 0 empata en el mismo milisegundo
    assert notificaciones_bm.notificar(9003, forzar=True)["estado"] == "enviada"
    assert len(smtp.enviados) == 2


def test_reintenta_y_luego_envia(db, smtp):
    smtp.fallas = 2
    crear_alerta(db, 9004)
    estado = notificaciones_bm.notificar(9004)
    assert estado["estado"] == "enviada" and estado["canales"]["correo"]["intentos"] == 3


def test_falla_sin_filtrar_secretos(db, smtp, monkeypatch):
    smtp.fallas = 99
    monkeypatch.setenv("SAMATI_TELEGRAM_TOKEN", SECRETO_BOT)
    monkeypatch.setenv("SAMATI_TELEGRAM_CHAT_ID", "-100123")

    def urlopen_falla(peticion, timeout=None):
        raise OSError(f"no se pudo abrir {peticion.full_url}")
    monkeypatch.setattr(notificaciones_bm.urllib.request, "urlopen", urlopen_falla)
    crear_alerta(db, 9005)
    estado = notificaciones_bm.notificar(9005)
    assert estado["estado"] == "fallida"
    assert estado["canales"]["telegram"]["intentos"] == 3
    guardada = db.alerts.find_one({"number": 9005})
    assert SECRETO_BOT not in str(guardada) and CLAVE_SMTP not in str(guardada)
    assert "***" in guardada["notificacion"]["canales"]["telegram"]["error"]


def test_telegram_ok(db, monkeypatch):
    monkeypatch.setenv("SAMATI_TELEGRAM_TOKEN", SECRETO_BOT)
    monkeypatch.setenv("SAMATI_TELEGRAM_CHAT_ID", "-100123")
    pedidas = []

    class Respuesta:
        def __enter__(self):
            return self

        def __exit__(self, *a):
            return False

        def read(self):
            return b'{"ok": true}'

    def urlopen_ok(peticion, timeout=None):
        pedidas.append((peticion.full_url, peticion.data, timeout))
        return Respuesta()
    monkeypatch.setattr(notificaciones_bm.urllib.request, "urlopen", urlopen_ok)
    crear_alerta(db, 9006)
    assert notificaciones_bm.notificar(9006)["estado"] == "enviada"
    url, datos, timeout = pedidas[0]
    assert url.startswith("https://api.telegram.org/bot") and timeout == notificaciones_bm.timeout_s
    assert b"chat_id=-100123" in datos


def test_registrar_alerta_avisa_en_segundo_plano(db, smtp):
    db.missions.delete_many({})
    db.alerts.delete_many({})
    mision = misiones_bm.crear_mision("sim_prueba", {"tipo": "inundado"}, "piloto_prueba", estado="en_curso")
    alerta = misiones_bm.registrar_evento("sim_prueba", {
        "tipo": "mision", "evento": "alerta", "mission_number": mision["number"], "mision": "inundado",
        "indice": 0, "latitud": 21.16, "longitud": -86.85, "profundidad_m": 0.4, "umbral_m": 0.15})
    assert alerta is not None
    fin = time.monotonic() + 5
    while (db.alerts.find_one({"number": alerta["number"]}).get("notificacion") or {}).get("estado") != "enviada":
        assert time.monotonic() < fin, "el aviso en segundo plano no terminó"
        time.sleep(0.02)
    assert len(smtp.enviados) == 1


def test_sin_hueco_queda_pendiente(db, smtp, monkeypatch):
    monkeypatch.setattr(notificaciones_bm, "_hilos", threading.BoundedSemaphore(1))
    notificaciones_bm._hilos.acquire()
    crear_alerta(db, 9007)
    notificaciones_bm.notificar_en_segundo_plano({"number": 9007})
    assert db.alerts.find_one({"number": 9007})["notificacion"]["estado"] == "pendiente"
    assert smtp.enviados == []


def test_rutas(cliente, db, smtp, monkeypatch):
    crear_alerta(db, 9008)
    r = cliente.post("/alerts/9008/notificar", headers=auth())
    assert r.status_code == 200 and r.json()["estado"] == "enviada"
    assert cliente.post("/alerts/999999/notificar", headers=auth()).status_code == 404
    assert cliente.post("/alerts/9008/notificar", headers=auth(token_usuario(rol="3"))).status_code == 403
    estado = cliente.get("/notificaciones/estado", headers=auth()).json()
    assert estado["activo"] is True and estado["canales"] == ["correo"]
    assert CLAVE_SMTP not in str(estado)
    monkeypatch.delenv("SAMATI_SMTP_HOST")
    assert cliente.post("/alerts/9008/notificar", headers=auth()).status_code == 409
