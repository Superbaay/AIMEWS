"""
Aviso de alertas a Protección Civil fuera del panel (pendiente de tinghts_to_fix.md).

Cuando el dron manda una alerta y queda guardada (misiones_bm.registrar_evento), se avisa por
correo (SMTP con STARTTLS) y/o por un bot de Telegram. Está APAGADO por defecto: sin
configuración no se manda nada ni se abre ninguna conexión.

Configuración (lo primero que exista gana, campo por campo):
    1. Variables de entorno:
         SAMATI_SMTP_HOST, SAMATI_SMTP_PUERTO (587), SAMATI_SMTP_USUARIO, SAMATI_SMTP_CLAVE,
         SAMATI_SMTP_DE, SAMATI_SMTP_PARA (varias separadas por coma)
         SAMATI_TELEGRAM_TOKEN, SAMATI_TELEGRAM_CHAT_ID
    2. API/notificaciones.json (en .gitignore; copia API/notificaciones.ejemplo.json).
       La ruta se puede cambiar con SAMATI_NOTIFICACIONES_FILE (las pruebas usan una temporal).

Garantías:
    - Nunca en el hilo del WebSocket ni en el escritor de Mongo: cada aviso corre en un hilo aparte
      (como mucho max_hilos a la vez; si no hay hueco queda "pendiente" para reenviarlo a mano).
    - Una alerta se avisa una sola vez (marca atómica en Mongo); POST /alerts/{n}/notificar la
      reenvía a mano (rol 4+).
    - 3 intentos con espera creciente (1 s, 2 s) por canal.
    - Ni las claves ni el token del bot salen en logs, respuestas ni en el documento de la alerta.
    - El mensaje se arma solo con campos ya validados por misiones_bm (números y texto recortado).
"""
import json
import logging
import math
import os
import re
import smtplib
import ssl
import threading
import time
import urllib.parse
import urllib.request
from collections import deque
from datetime import datetime, timedelta, timezone
from email.message import EmailMessage
from pathlib import Path

from Library.db_bm import db

registro = logging.getLogger("samati.notificaciones")

#Una API de PRUEBA (otra base: simulador, e2e) nunca avisa a Protección Civil con la configuración real
#(auditoría R2A-04): fuera de la base SAMATI solo hay avisos si SAMATI_NOTIFICACIONES_FILE se dio a propósito;
#si no, se usa un archivo propio de esa base y se ignoran las variables SAMATI_SMTP_*/SAMATI_TELEGRAM_*
_base = os.environ.get("SAMATI_DB_NOMBRE", "SAMATI")
base_de_prueba = _base != "SAMATI"
config_explicita = bool(os.environ.get("SAMATI_NOTIFICACIONES_FILE"))
ruta_config = Path(os.environ.get("SAMATI_NOTIFICACIONES_FILE")
                   or Path(__file__).resolve().parent.parent
                   / ("notificaciones.json" if not base_de_prueba else f"notificaciones_{_base}.json"))
intentos_por_canal = 3
espera_base_s = 1.0
timeout_s = 10
max_hilos = 4
_hilos = threading.BoundedSemaphore(max_hilos)
#Se puede reemplazar en las pruebas para no esperar
dormir = time.sleep


def _texto(valor, largo: int = 200) -> str:
    """Texto seguro para el mensaje: sin saltos de línea de control y recortado."""
    texto = "" if valor is None else str(valor)
    texto = "".join(c if c.isprintable() else " " for c in texto)
    return texto[:largo]


def _numero(valor, decimales: int):
    if isinstance(valor, bool) or not isinstance(valor, (int, float)) or not math.isfinite(valor):
        return None
    return round(float(valor), decimales)


def _config_vacia() -> dict:
    return {"smtp": {"host": "", "puerto": 587, "usuario": "", "clave": "", "de": "", "para": []},
            "telegram": {"token": "", "chat_id": ""}}


def cargar_config() -> dict:
    """Configuración efectiva. Lo que falte en el entorno se toma del JSON (si existe y es válido)."""
    if base_de_prueba and not config_explicita:
        if not ruta_config.is_file():
            return _config_vacia()
        #Archivo propio de la base de prueba (notificaciones_<base>.json): sí, pero sin variables del sistema
        try:
            archivo = json.loads(ruta_config.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return _config_vacia()
        return _desde_archivo(archivo if isinstance(archivo, dict) else {}, {})
    archivo = {}
    if ruta_config.is_file():
        try:
            archivo = json.loads(ruta_config.read_text(encoding="utf-8"))
            if not isinstance(archivo, dict):
                archivo = {}
        except (OSError, ValueError):
            registro.warning("notificaciones.json no es JSON válido: notificaciones apagadas")
            archivo = {}
    return _desde_archivo(archivo, os.environ)


def _desde_archivo(archivo: dict, entorno) -> dict:
    smtp = archivo.get("smtp") if isinstance(archivo.get("smtp"), dict) else {}
    tele = archivo.get("telegram") if isinstance(archivo.get("telegram"), dict) else {}
    env = entorno.get
    para = env("SAMATI_SMTP_PARA") or smtp.get("para") or []
    if isinstance(para, str):
        para = [p.strip() for p in para.split(",")]
    try:
        puerto = int(env("SAMATI_SMTP_PUERTO") or smtp.get("puerto") or 587)
    except (TypeError, ValueError):
        puerto = 587
    return {
        "smtp": {
            "host": _limpio(env("SAMATI_SMTP_HOST") or smtp.get("host")),
            "puerto": puerto,
            "usuario": _limpio(env("SAMATI_SMTP_USUARIO") or smtp.get("usuario")),
            #La clave puede llevar espacios por dentro (contraseñas de aplicación); solo se quitan saltos de
            #línea, tabuladores y espacios de los extremos (un CRLF pegado al copiarla, R10A-06)
            "clave": _limpio(env("SAMATI_SMTP_CLAVE") or smtp.get("clave")),
            "de": _limpio(env("SAMATI_SMTP_DE") or smtp.get("de")),
            "para": [p for p in para if isinstance(p, str) and "@" in p],
        },
        "telegram": {
            "token": _token_telegram(env("SAMATI_TELEGRAM_TOKEN") or tele.get("token")),
            "chat_id": _limpio(str(env("SAMATI_TELEGRAM_CHAT_ID") or tele.get("chat_id") or "")),
        },
    }


#Token de bot de Telegram: "<id numérico>:<letras, números, _ y ->" (R10A-06)
patron_token_telegram = re.compile(r"\d{1,20}:[A-Za-z0-9_-]{1,200}")


def _limpio(valor) -> str:
    """Texto sin espacios ni saltos de línea en los extremos ("" si no es texto)."""
    return valor.strip() if isinstance(valor, str) else ""


def _token_telegram(valor) -> str:
    """R10A-06: el token se recorta y se valida al cargarlo. Uno copiado con un CR/LF final viajaba en la URL, Python
    la escribía escapada en el error y _limpiar_error no la encontraba: el token completo quedaba en Mongo y en
    GET /alerts. Un token con otra forma apaga Telegram (se avisa en el log sin mostrarlo)."""
    token = _limpio(valor)
    if token and not patron_token_telegram.fullmatch(token):
        registro.warning("El token de Telegram no tiene la forma <id>:<clave> (¿espacios o saltos de línea dentro?): "
                         "Telegram queda apagado")
        return ""
    return token


def canales_activos(config: dict | None = None) -> list[str]:
    config = config or cargar_config()
    canales = []
    smtp = config["smtp"]
    if smtp["host"] and smtp["de"] and smtp["para"]:
        canales.append("correo")
    if config["telegram"]["token"] and config["telegram"]["chat_id"]:
        canales.append("telegram")
    return canales


def estado_publico() -> dict:
    """Para GET /notificaciones/estado: qué está configurado, sin ningún secreto."""
    config = cargar_config()
    smtp = config["smtp"]
    return {"activo": bool(canales_activos(config)), "canales": canales_activos(config),
            "correo": {"host": smtp["host"] or None, "puerto": smtp["puerto"], "destinatarios": len(smtp["para"]),
                       "con_usuario": bool(smtp["usuario"])},
            "telegram": {"configurado": bool(config["telegram"]["token"] and config["telegram"]["chat_id"])}}


def armar_mensaje(alerta: dict) -> tuple[str, str]:
    lat = _numero(alerta.get("latitud"), 6)
    lon = _numero(alerta.get("longitud"), 6)
    prof = _numero(alerta.get("profundidad_m"), 2)
    umbral = _numero(alerta.get("umbral_m"), 2)
    numero = alerta.get("number")
    maquina = _texto(alerta.get("machine"), 60)
    asunto = f"SAMATI: alerta de inundación #{numero}" + (f" ({prof} m)" if prof is not None else "")
    lineas = [
        f"Alerta #{numero} registrada por el dron {maquina} (misión {alerta.get('mission_number')}).",
        f"Profundidad estimada: {prof if prof is not None else 'sin dato'} m"
        + (f" (umbral {umbral} m)" if umbral is not None else ""),
    ]
    if lat is not None and lon is not None:
        lineas.append(f"Ubicación: {lat}, {lon}")
        lineas.append(f"Mapa: https://www.google.com/maps?q={lat},{lon}")
    mensaje = _texto(alerta.get("mensaje"), 300)
    if mensaje:
        lineas.append(f"Mensaje del dron: {mensaje}")
    fecha = alerta.get("date")
    if isinstance(fecha, datetime):
        lineas.append(f"Fecha (UTC): {fecha.astimezone(timezone.utc):%Y-%m-%d %H:%M:%S}")
    lineas.append("Revisa la foto y atiende la alerta en el panel de SAMATI.")
    return asunto, "\n".join(lineas)


def _limpiar_error(error: Exception, config: dict) -> str:
    """Texto del error sin secretos (el token del bot va dentro de la URL de Telegram). R10A-06: también se tapan
    la forma escapada (repr) y la codificada en URL del secreto, y cualquier /bot<...> de una URL."""
    texto = f"{type(error).__name__}: {error}"
    for secreto in (config["telegram"]["token"], config["smtp"]["clave"]):
        if secreto:
            for forma in {secreto, repr(secreto)[1:-1], urllib.parse.quote(secreto, safe=""),
                          urllib.parse.quote(secreto)}:
                if forma:
                    texto = texto.replace(forma, "***")
    texto = re.sub(r"/bot[^/\s'\"]*", "/bot***", texto)
    return texto[:300]


def error_publico(texto) -> str | None:
    """R10A-06: lo que ven los paneles (GET /alerts y compañía) del error de un canal: solo el tipo de excepción
    ("InvalidURL", "SMTPAuthenticationError"), nunca el texto crudo. El detalle (ya sin secretos) queda en el log."""
    if not isinstance(texto, str) or not texto:
        return None
    tipo = re.match(r"[A-Za-z_][A-Za-z0-9_.]{0,60}", texto)
    return tipo.group(0) if tipo else "error"


def notificacion_publica(estado):
    """Copia del estado de notificación con los errores de cada canal reducidos a error_publico."""
    if not isinstance(estado, dict):
        return estado
    canales = estado.get("canales")
    if not isinstance(canales, dict):
        return dict(estado)
    return {**estado, "canales": {canal: ({**datos, "error": error_publico(datos.get("error"))}
                                          if isinstance(datos, dict) else datos)
                                  for canal, datos in canales.items()}}


def alerta_publica(alerta):
    """Alerta lista para responder a un panel: su "notificacion" sin el texto de los errores (R10A-06)."""
    if isinstance(alerta, dict) and "notificacion" in alerta:
        return {**alerta, "notificacion": notificacion_publica(alerta["notificacion"])}
    return alerta


def enviar_correo(config: dict, asunto: str, cuerpo: str):
    smtp = config["smtp"]
    correo = EmailMessage()
    correo["Subject"] = asunto
    correo["From"] = smtp["de"]
    correo["To"] = ", ".join(smtp["para"])
    correo.set_content(cuerpo)
    with smtplib.SMTP(smtp["host"], smtp["puerto"], timeout=timeout_s) as servidor:
        servidor.starttls(context=ssl.create_default_context())
        if smtp["usuario"]:
            servidor.login(smtp["usuario"], smtp["clave"])
        servidor.send_message(correo)


def enviar_telegram(config: dict, asunto: str, cuerpo: str):
    tele = config["telegram"]
    url = f"https://api.telegram.org/bot{tele['token']}/sendMessage"
    datos = urllib.parse.urlencode({"chat_id": tele["chat_id"], "text": f"{asunto}\n\n{cuerpo}",
                                    "disable_web_page_preview": "true"}).encode()
    peticion = urllib.request.Request(url, data=datos, method="POST")  # noqa: S310 - URL https fija
    with urllib.request.urlopen(peticion, timeout=timeout_s) as respuesta:  # noqa: S310 - URL https fija
        cuerpo_resp = json.loads(respuesta.read() or b"{}")
    if not cuerpo_resp.get("ok"):
        raise RuntimeError(f"Telegram respondió ok=false ({_texto(cuerpo_resp.get('description'), 120)})")


proveedores = {"correo": enviar_correo, "telegram": enviar_telegram}


def enviar_alerta(alerta: dict, config: dict | None = None) -> dict:
    """Manda la alerta por todos los canales activos, con reintentos. Devuelve el estado (sin secretos)."""
    config = config or cargar_config()
    canales = canales_activos(config)
    if not canales:
        return {"estado": "apagado", "canales": {}, "fecha": datetime.now(timezone.utc)}
    asunto, cuerpo = armar_mensaje(alerta)
    resultado = {}
    for canal in canales:
        error = None
        for intento in range(1, intentos_por_canal + 1):
            try:
                proveedores[canal](config, asunto, cuerpo)
                error = None
                break
            except Exception as falla:  # cualquier fallo de red/servidor: se reintenta
                error = _limpiar_error(falla, config)
                registro.warning("Aviso de alerta %s por %s falló (intento %d): %s",
                                 alerta.get("number"), canal, intento, error)
                if intento < intentos_por_canal:
                    dormir(espera_base_s * 2 ** (intento - 1))
        resultado[canal] = {"ok": error is None, "intentos": intento, "error": error}
    ok = [c for c, r in resultado.items() if r["ok"]]
    estado = "enviada" if len(ok) == len(canales) else ("parcial" if ok else "fallida")
    return {"estado": estado, "canales": resultado, "fecha": datetime.now(timezone.utc)}


espera_reenvio_s = 300      # un reenvío manual por alerta cada 5 min (R4A-08)
max_reenvios = 10           # y en total, a lo más 10 reenvíos manuales por ventana de 10 min (R5A-04)
ventana_reenvios_s = 600
estados_sin_entregar = ("pendiente", "fallida")     # se reenvían sin esperar (R5A-02)
_reenvios: deque = deque()
_reenvios_lock = threading.Lock()


def _tomar_cupo() -> float | None:
    """Toma un lugar del cupo global de reenvíos manuales (atómico) y devuelve su marca, o None si no queda.
    Se toma ANTES de reclamar la alerta y se devuelve con _devolver_cupo si al final no se envía ("reciente",
    "no_existe" o un error de la base): así un 429 por "reciente" no gasta cupo (R6A-01) y N reenvíos en
    paralelo no pasan todos una consulta previa al gasto (R7A-06: antes se consultaba y se gastaba por
    separado, y el resultado del gasto se ignoraba)."""
    ahora = time.monotonic()
    with _reenvios_lock:
        while _reenvios and ahora - _reenvios[0] > ventana_reenvios_s:
            _reenvios.popleft()
        if len(_reenvios) >= max_reenvios:
            return None
        _reenvios.append(ahora)
        return ahora


def _devolver_cupo(marca: float):
    with _reenvios_lock:
        try:
            _reenvios.remove(marca)
        except ValueError:
            pass        # ya salió de la ventana


def notificar(numero: int, forzar: bool = False) -> dict:
    """Avisa la alerta 'numero'. Sin forzar, solo si nadie la avisó/está avisando (marca atómica).
    Forzado (reenvío manual): si nunca se avisó, si el último quedó sin entregar (pendiente/fallida,
    R5A-02) o si empezó hace más de espera_reenvio_s; si no, {"estado": "reciente"}. Además hay un cupo
    global (max_reenvios por ventana_reenvios_s): sin él, {"estado": "limite"} (R5A-04). Antes un bucle de POST /notificar mandaba un correo y
    un Telegram por petición a Protección Civil y ocupaba los hilos de la API (auditoría R4A-08)."""
    if not canales_activos():
        return {"estado": "apagado"}
    filtro = {"number": numero}
    if not forzar:
        filtro["notificacion"] = {"$exists": False}
    else:
        #Sin zona horaria (UTC): pymongo trata un datetime ingenuo como UTC y mongomock no compara con uno con zona
        limite = datetime.now(timezone.utc).replace(tzinfo=None) - timedelta(seconds=espera_reenvio_s)
        filtro["$or"] = [{"notificacion": {"$exists": False}},
                         {"notificacion.estado": {"$in": list(estados_sin_entregar)}},
                         {"notificacion.fecha": {"$lt": limite}}]
        marca = _tomar_cupo()
        if marca is None:
            return {"estado": "limite"}
    try:
        alerta = db.alerts.find_one_and_update(
            filtro, {"$set": {"notificacion": {"estado": "enviando", "fecha": datetime.now(timezone.utc)}}},
            projection={"_id": 0})
        if alerta is None and forzar:
            existe = db.alerts.find_one({"number": numero}, {"_id": 1}) is not None
    except BaseException:
        if forzar:
            _devolver_cupo(marca)
        raise
    if alerta is None:
        if forzar:
            _devolver_cupo(marca)       # no se envía nada: el lugar vuelve al cupo
            return {"estado": "reciente" if existe else "no_existe"}
        return {"estado": "ya_avisada"}
    estado = enviar_alerta(alerta)
    db.alerts.update_one({"number": numero}, {"$set": {"notificacion": estado}})
    return estado


def _reclamar_pendiente() -> dict | None:
    """Toma (marca atómica) una alerta que quedó 'pendiente' por falta de hilos, o None."""
    alerta = db.alerts.find_one_and_update(
        {"notificacion.estado": "pendiente"},
        {"$set": {"notificacion": {"estado": "enviando", "fecha": datetime.now(timezone.utc)}}},
        projection={"_id": 0}, sort=[("number", 1)])
    return alerta


def _enviar_pendientes():
    """Envía las alertas que quedaron "pendiente" (todos los hilos ocupados) hasta que no quede ninguna:
    antes esperaban a que alguien las reenviara a mano (R5A-02)."""
    while (alerta := _reclamar_pendiente()) is not None:
        estado = enviar_alerta(alerta)
        db.alerts.update_one({"number": alerta["number"]}, {"$set": {"notificacion": estado}})


def _hilo_pendientes():
    fallo = False
    try:
        _enviar_pendientes()
    except Exception:
        fallo = True
        registro.exception("Avisos pendientes: error inesperado")
    finally:
        _soltar_hilo(fallo)


#R7A-08: si reclamar una "pendiente" falla (la base acepta lecturas pero no escrituras), relanzar en el acto
#era un bucle de miles de hilos y trazas por segundo. Tras un fallo se reintenta con espera creciente
#(1 s, 2 s, 4 s... hasta 5 min) y un solo temporizador a la vez; la primera vuelta buena la reinicia.
espera_reintento_min_s = 1.0
espera_reintento_max_s = 300.0
_reintento = {"espera": 0.0, "temporizador": None}
_reintento_lock = threading.Lock()


def _programar_reintento():
    with _reintento_lock:
        if _reintento["temporizador"] is not None:
            return
        espera = min(espera_reintento_max_s, max(espera_reintento_min_s, _reintento["espera"] * 2))
        _reintento["espera"] = espera
        temporizador = threading.Timer(espera, _reintentar_pendientes)
        temporizador.daemon = True
        _reintento["temporizador"] = temporizador
    registro.warning("Avisos pendientes: la base falló; se reintenta en %.0f s", espera)
    temporizador.start()


def _reintentar_pendientes():
    with _reintento_lock:
        _reintento["temporizador"] = None
    if _hilos.acquire(blocking=False):
        threading.Thread(target=_hilo_pendientes, name="aviso_pendientes", daemon=True).start()
    else:
        _programar_reintento()      # todos ocupados: el que termine revisa las pendientes; por si acaso


def _soltar_hilo(fallo: bool = False):
    """Suelta el lugar y, si mientras tanto quedó alguna "pendiente", intenta tomarlo de nuevo para ella.
    Junto con el segundo intento de notificar_en_segundo_plano cierra la ventana en que una alerta se
    marcaba pendiente justo antes de soltar y nadie la volvía a tomar (R6A-03). Si este hilo terminó con
    error de la base no se relanza en el acto: se programa un reintento con espera (R7A-08)."""
    _hilos.release()
    if fallo:
        _programar_reintento()
        return
    with _reintento_lock:
        _reintento["espera"] = 0.0
    try:
        hay_pendiente = db.alerts.find_one({"notificacion.estado": "pendiente"}, {"_id": 1}) is not None
    except Exception:
        registro.exception("Avisos pendientes: no se pudo revisar la base")
        return
    if not hay_pendiente:
        return
    if _hilos.acquire(blocking=False):
        threading.Thread(target=_hilo_pendientes, name="aviso_pendientes", daemon=True).start()


def _en_hilo(numero: int):
    fallo = False
    try:
        notificar(numero)
        _enviar_pendientes()
    except Exception:
        fallo = True
        registro.exception("Aviso de la alerta %s: error inesperado", numero)
    finally:
        _soltar_hilo(fallo)


def retomar_al_arrancar(arranque: datetime) -> int:
    """R7A-10: al arrancar (con Mongo listo), las alertas que quedaron "enviando" de antes del arranque
    (el proceso murió a mitad del envío) vuelven a "pendiente", y si hay pendientes se lanza el hilo que
    las envía. Antes esperaban a que llegara OTRA alerta, o un reenvío manual pasados 5 min. Devuelve
    cuántas pasaron de "enviando" a "pendiente". Bloquea (pymongo)."""
    #Sin zona horaria (UTC), igual que en notificar: mongomock no compara con un datetime con zona
    antes = arranque.astimezone(timezone.utc).replace(tzinfo=None)
    retomadas = db.alerts.update_many(
        {"notificacion.estado": "enviando", "notificacion.fecha": {"$lt": antes}},
        {"$set": {"notificacion.estado": "pendiente", "notificacion.error": "la API se reinició durante el envío"}},
    ).modified_count
    if retomadas:
        registro.warning("Avisos: %d alerta(s) quedaron a medio enviar antes del arranque; se reenvían", retomadas)
    if not canales_activos():
        return retomadas
    if db.alerts.find_one({"notificacion.estado": "pendiente"}, {"_id": 1}) is not None \
            and _hilos.acquire(blocking=False):
        threading.Thread(target=_hilo_pendientes, name="aviso_pendientes", daemon=True).start()
    return retomadas


def notificar_en_segundo_plano(alerta: dict):
    """Lo llama misiones_bm al guardar una alerta. No bloquea: hilo aparte (o 'pendiente')."""
    numero = alerta.get("number")
    if numero is None or not canales_activos():
        return
    if not _hilos.acquire(blocking=False):
        #Demasiados avisos a la vez: queda marcada para reenviar a mano con POST /alerts/{n}/notificar
        db.alerts.update_one({"number": numero, "notificacion": {"$exists": False}},
                             {"$set": {"notificacion": {"estado": "pendiente", "fecha": datetime.now(timezone.utc),
                                                        "error": "demasiados avisos simultáneos"}}})
        #Si un hilo se liberó entre el primer intento y la marca, se toma ahora (R6A-03)
        if _hilos.acquire(blocking=False):
            threading.Thread(target=_hilo_pendientes, name="aviso_pendientes", daemon=True).start()
        return
    threading.Thread(target=_en_hilo, args=(numero,), name=f"aviso_alerta_{numero}", daemon=True).start()
