"""
Registro de misiones, lecturas y alertas a partir de los eventos del dron.

Quién calcula la profundidad
----------------------------
El dron (o el simulador) mide y calcula la profundidad a bordo: compara la misión en seco con
la inundada, corrige la deriva del barómetro con la estación de tierra y el punto de control, y
manda los resultados por el WebSocket como eventos {"tipo": "mision", "evento": ...}
(ver simulacion: mision.py y contratos.md §6). La API NO repite ese cálculo; lo que hace es:
    1. Guardar cada misión, cada medición por waypoint y cada alerta (historial para comparar,
       para el manual de operación y para la evaluación).
    2. Pegarle a cada alerta la foto más reciente de la ESP32-CAM.
    3. Avisar a los paneles con {"tipo": "alerta_registrada", ...} cuando la alerta ya quedó guardada.
El aviso inmediato al panel (< 10 s) no espera a Mongo: drone_ws_rt reenvía el evento "alerta"
en cuanto llega; esto solo agrega el registro.

Máquina de estados de una misión (auditoría L2-03; idempotente)
---------------------------------------------------------------
    enviada --(iniciada | waypoint | medicion | alerta)--> en_curso --(fin)--> terminada
       |                                                      +--(abortada)--> abortada
       +--(rechazada)--> rechazada        enviada que no llegó al dron --> no_entregada
    Una misión activa (enviada|en_curso) pasa a "interrumpida" solo cuando OTRA misión del mismo
    dron arranca de verdad (su primer evento), nunca al enviar: si el dron rechaza la nueva, la
    que estaba en curso sigue recibiendo sus lecturas.
La API crea la misión ANTES de mandarla y le pasa "mission_number" al dron en el comando. Si el
evento trae "mission_number", se usa esa misión. Si no (firmware o simulador viejos), se usa la
activa más reciente: primero la en_curso, luego la enviada.
Un "fin" o "abortada" repetido o tardío (sin misión activa) se ignora: no crea misiones.
Una medición o alerta tardía (sin misión activa) se pega a la última misión del dron si terminó hace
menos de ventana_tardios_s; solo si no hay ninguna reciente se crea una misión "creada_por: dron"
(la API se reinició a media misión o el dron la arrancó por su cuenta).
Las alertas no se repiten: una por (mission_number, indice).

Validación (auditoría L2-04)
----------------------------
Todo evento pasa por validar_evento() antes de tocar Mongo: tipos fijos, números finitos, textos
cortos, "resultados" como lista acotada de filas con esquema fijo. Un campo opcional con mala
forma se quita; un evento sin lo indispensable (evento conocido, indice en medicion/alerta, tipo de
misión válido si viene) se descarta entero y registrar_evento devuelve None.

Colecciones
-----------
    missions   {number, machine, tipo: seco|inundado, estado, waypoints, creada_por, demostracion,
                plan_number, home, referencia_number, inicio, fin, waypoint_actual, total_waypoints,
                resultados, n_alertas, motivo}
    readings   {mission_number, machine, mision, indice, valida, latitud, longitud, distancia_m,
                altura_dron_m, nivel_superficie_m, profundidad_provisional_m, n_lecturas,
                desviacion_m, es_control, date}
    alerts     {number, mission_number, machine, indice, latitud, longitud, profundidad_m,
                umbral_m, destino, mensaje, foto, estado: pendiente|atendida|descartada,
                date, atendida_por, fecha_atencion}

Todas las funciones de este archivo son síncronas y bloquean (pymongo): se llaman desde el
escritor de fondo (escritor_bm), nunca directo desde un WebSocket.
"""
import re
import os
from datetime import datetime, timedelta, timezone
from pathlib import Path

from pymongo import DESCENDING

from Library import mapa_bm
from Library import notificaciones_bm
from Library.db_bm import db, siguiente_numero

estados_activos = ("enviada", "en_curso")
estados_alerta = ("pendiente", "atendida", "descartada")
tipos_mision = ("seco", "inundado")
#"resultados" (R7A-05): el simulador lo manda tras abortar una inundada que ya midió agua, con provisional
eventos_guardados = ("iniciada", "waypoint", "medicion", "alerta", "fin", "abortada", "rechazada", "resultados")
#Fotos de las alertas: en API/uploads (ya está en .gitignore), nunca en git
#Las pruebas usan otra carpeta con SAMATI_ALERTAS_DIR (ver tests/conftest.py)
#Una API de prueba (otra base) usa su propia carpeta: el contador de alertas de su base empieza en 1 y
#"alerta_<n>.jpg" pisaría la foto de la alerta real con el mismo número (auditoría R2A-04)
_base = os.environ.get("SAMATI_DB_NOMBRE", "SAMATI")
carpeta_fotos = Path(os.environ.get("SAMATI_ALERTAS_DIR")
                     or Path(__file__).resolve().parent.parent / "uploads"
                     / ("alertas" if _base == "SAMATI" else f"alertas_{_base}"))

max_texto = 200                                 # mensaje, motivo, destino
max_indice = 2 * mapa_bm.max_waypoints          # waypoints del plan + puntos de control
max_contador = 1_000_000                        # n_lecturas, descartadas, intentos
ventana_tardios_s = 300                         # un evento tardío se pega a la misión que acabó hace menos de esto
int64_max = 2 ** 63 - 1

#Campos del evento "medicion" que se copian a readings (lista blanca: lo demás se ignora)
campos_medicion = ("indice", "valida", "latitud", "longitud", "distancia_m", "altura_dron_m",
                   "nivel_superficie_m", "profundidad_provisional_m", "n_lecturas", "descartadas",
                   "desviacion_m", "es_control", "intentos", "mensaje", "t")
#provisional / sin_control_final (R7A-05): alerta emitida al abortar, sin pasar por el control final
campos_alerta = ("indice", "latitud", "longitud", "profundidad_m", "umbral_m", "destino", "mensaje", "t",
                 "provisional", "sin_control_final")

#Forma de cada campo que puede traer un evento del dron
campos_numero = ("distancia_m", "altura_dron_m", "nivel_superficie_m", "profundidad_provisional_m",
                 "desviacion_m", "profundidad_m", "umbral_m", "t", "profundidad_minima_m")
campos_contador = ("n_lecturas", "descartadas", "intentos")
#provisional, sin_control_final (R7A-05), control_dudoso (R7A-18) y sin_linea_base (R7A-19): banderas del
#simulador que antes se descartaban al guardar
campos_bool = ("valida", "es_control", "provisional", "sin_control_final", "control_dudoso", "sin_linea_base")
#Lo que el "fin" (o "resultados") deja en la misión además de los resultados
campos_fin_mision = ("control_dudoso", "sin_linea_base", "profundidad_minima_m", "indice_minimo")
campos_texto = ("mensaje", "motivo", "destino")
#Filas de "resultados" del evento fin (simulador: mision.resultados_json)
campos_resultado_numero = ("profundidad_m", "profundidad_real_m", "umbral_m")
campos_resultado_bool = ("alerta", "sin_medicion", "es_control", "control_dudoso", "sin_linea_base", "provisional")


def ahora():
    return datetime.now(timezone.utc)


def solo(evento: dict, campos) -> dict:
    return {campo: evento[campo] for campo in campos if campo in evento}


# ---------------------------------------------------------------------------
# Validación de los eventos del dron
# ---------------------------------------------------------------------------
def es_entero(valor, minimo: int = 0, maximo: int = int64_max) -> bool:
    return isinstance(valor, int) and not isinstance(valor, bool) and minimo <= valor <= maximo


def numero_o_nada(valor) -> bool:
    return valor is None or mapa_bm.es_numero(valor)


def _fila_resultado(fila) -> dict | None:
    if not isinstance(fila, dict) or not es_entero(fila.get("indice"), 0, max_indice - 1):
        return None
    limpia = {"indice": fila["indice"]}
    if mapa_bm.coordenada_valida(fila.get("latitud"), fila.get("longitud")):
        limpia["latitud"], limpia["longitud"] = fila["latitud"], fila["longitud"]
    for campo in campos_resultado_numero:
        if campo in fila and numero_o_nada(fila[campo]):
            limpia[campo] = fila[campo]
    for campo in campos_resultado_bool:
        if isinstance(fila.get(campo), bool):
            limpia[campo] = fila[campo]
    correccion = fila.get("correccion")
    if isinstance(correccion, list) and len(correccion) <= 4 \
            and all(isinstance(c, str) and len(c) <= 40 for c in correccion):
        limpia["correccion"] = list(correccion)
    return limpia


def validar_evento(evento) -> dict | None:
    """Copia limpia de un evento {"tipo": "mision", ...} del dron, o None si hay que descartarlo.

    Indispensable: "evento" conocido; "indice" entero en [0, max_indice) en medicion y alerta;
    "mision" ∈ {seco, inundado} si viene; "mission_number" entero ≥ 1 si viene.
    Lo opcional con mala forma (texto largo, número no finito, coordenada fuera de rango) se quita.
    """
    if not isinstance(evento, dict) or evento.get("evento") not in eventos_guardados:
        return None
    nombre = evento["evento"]
    limpio = {"evento": nombre}
    if evento.get("mision") is not None:
        if evento["mision"] not in tipos_mision:
            return None
        limpio["mision"] = evento["mision"]
    if evento.get("mission_number") is not None:
        if not es_entero(evento["mission_number"], 1):
            return None
        limpio["mission_number"] = evento["mission_number"]
    if "indice" in evento and evento["indice"] is not None:
        if not es_entero(evento["indice"], 0, max_indice - 1):
            return None
        limpio["indice"] = evento["indice"]
    elif nombre in ("medicion", "alerta"):
        return None
    if es_entero(evento.get("total"), 0, max_indice):
        limpio["total"] = evento["total"]
    if es_entero(evento.get("indice_minimo"), 0, max_indice - 1):
        limpio["indice_minimo"] = evento["indice_minimo"]
    if nombre == "resultados" and es_entero(evento.get("parte"), 1, max_indice):
        limpio["parte"] = evento["parte"]
    if mapa_bm.coordenada_valida(evento.get("latitud"), evento.get("longitud")):
        limpio["latitud"], limpio["longitud"] = evento["latitud"], evento["longitud"]
    for campo in campos_numero:
        if campo in evento and numero_o_nada(evento[campo]):
            limpio[campo] = evento[campo]
    for campo in campos_contador:
        if es_entero(evento.get(campo), 0, max_contador):
            limpio[campo] = evento[campo]
    for campo in campos_bool:
        if isinstance(evento.get(campo), bool):
            limpio[campo] = evento[campo]
    for campo in campos_texto:
        if isinstance(evento.get(campo), str):
            limpio[campo] = evento[campo][:max_texto]
    if nombre in ("fin", "resultados") and isinstance(evento.get("resultados"), list) \
            and len(evento["resultados"]) <= max_indice:
        filas = [_fila_resultado(fila) for fila in evento["resultados"]]
        limpio["resultados"] = [fila for fila in filas if fila is not None]
    return limpio


# ---------------------------------------------------------------------------
# Misiones
# ---------------------------------------------------------------------------
def crear_mision(machine: str, mision: dict, creada_por: str, estado: str = "enviada") -> dict:
    """Registra una misión. La llama el WebSocket del panel ANTES de mandarla al dron (con la misión
    ya armada por drone_ws_rt: plan_number, home, coordinates_list...) o registrar_evento cuando el
    dron manda datos sin ninguna misión abierta. NO cierra otras misiones (ver _activar)."""
    tipo = mision.get("tipo") if mision.get("tipo") in tipos_mision else None
    puntos = mision.get("coordinates_list") or []
    documento = {
        "number": siguiente_numero("missions", db.missions),
        "machine": machine,
        "tipo": tipo,
        "estado": estado,
        "waypoints": puntos,
        "total_waypoints": len(puntos),
        "demostracion": bool(mision.get("demostracion", False)),
        "plan_number": mision.get("plan_number"),
        "home": mision.get("home"),
        "creada_por": creada_por,
        "inicio": ahora(),
        "fin": None,
        "referencia_number": None,
        "waypoint_actual": None,
        "n_alertas": 0,
    }
    if tipo == "inundado":
        #La misión inundada se compara con la última en seco terminada del mismo dron
        referencia = db.missions.find_one({"machine": machine, "tipo": "seco", "estado": "terminada"},
                                          {"number": 1}, sort=[("number", DESCENDING)])
        documento["referencia_number"] = referencia["number"] if referencia else None
    db.missions.insert_one(documento)
    documento.pop("_id", None)
    return documento


def marcar_no_entregada(numero: int):
    """El comando no llegó a ningún dron (se desconectó entre la validación y el envío)."""
    db.missions.update_one({"number": numero, "estado": "enviada"},
                           {"$set": {"estado": "no_entregada", "fin": ahora()}})


def mision_activa(machine: str) -> dict | None:
    """La misión abierta del dron: la en_curso más reciente o, si no hay, la enviada más reciente."""
    for estado in ("en_curso", "enviada"):
        actual = db.missions.find_one({"machine": machine, "estado": estado}, sort=[("number", DESCENDING)])
        if actual is not None:
            return actual
    return None


def _activar(mision: dict):
    """La misión arrancó de verdad: pasa a en_curso y las otras abiertas del dron quedan interrumpidas."""
    db.missions.update_many({"machine": mision["machine"], "estado": {"$in": list(estados_activos)},
                             "number": {"$ne": mision["number"]}},
                            {"$set": {"estado": "interrumpida", "fin": ahora()}})
    if mision.get("estado") == "enviada":
        db.missions.update_one({"number": mision["number"], "estado": "enviada"}, {"$set": {"estado": "en_curso"}})
        mision["estado"] = "en_curso"


def _fin_utc(mision: dict) -> datetime | None:
    fin = mision.get("fin")
    if isinstance(fin, datetime) and fin.tzinfo is None:
        fin = fin.replace(tzinfo=timezone.utc)      # pymongo devuelve las fechas sin zona (UTC)
    return fin if isinstance(fin, datetime) else None


def _mision_del_evento(machine: str, evento: dict) -> dict | None:
    """A qué misión pertenece un evento ya validado. None = ignorarlo (no crea nada)."""
    numero = evento.get("mission_number")
    if numero is not None:
        mision = db.missions.find_one({"number": numero, "machine": machine})
        if mision is not None:
            return mision
    activa = mision_activa(machine)
    if activa is not None:
        return activa
    if evento["evento"] in ("fin", "abortada", "rechazada", "iniciada", "resultados"):
        return None             # repetido o tardío: nunca crea una misión
    ultima = db.missions.find_one({"machine": machine}, sort=[("number", DESCENDING)])
    fin = _fin_utc(ultima) if ultima else None
    if fin is not None and ahora() - fin <= timedelta(seconds=ventana_tardios_s):
        return ultima           # tardío: se pega a la misión que acaba de cerrar, sin reabrirla
    return crear_mision(machine, {"tipo": evento.get("mision")}, creada_por="dron", estado="en_curso")


def registrar_evento(machine: str, evento: dict, foto: bytes | None = None) -> dict | None:
    """Guarda un evento {"tipo": "mision", ...} del dron. Devuelve la alerta guardada (si era una)."""
    evento = validar_evento(evento)
    if evento is None:
        return None
    nombre = evento["evento"]

    if nombre == "rechazada":
        #El dron no aceptó la misión (desarmado, ocupado...): se cierra SOLO la que se acaba de mandar
        numero = evento.get("mission_number")
        filtro = {"machine": machine, "estado": "enviada"}
        if numero is not None:
            filtro["number"] = numero
        ultima = db.missions.find_one(filtro, {"number": 1}, sort=[("number", DESCENDING)])
        if ultima is not None:
            db.missions.update_one({"number": ultima["number"], "estado": "enviada"}, {"$set": {
                "estado": "rechazada", "motivo": evento.get("motivo"), "fin": ahora()}})
        return None

    if nombre == "iniciada":
        numero = evento.get("mission_number")
        filtro = {"machine": machine, "estado": "enviada"}
        if numero is not None:
            filtro["number"] = numero
        nueva = db.missions.find_one(filtro, sort=[("number", DESCENDING)])
        if nueva is not None:
            _activar(nueva)
        return None

    mision = _mision_del_evento(machine, evento)
    if mision is None:
        return None
    numero = mision["number"]
    abierta = mision.get("estado") in estados_activos

    if nombre == "waypoint":
        if abierta:
            _activar(mision)
            db.missions.update_one({"number": numero}, {"$set": {
                "waypoint_actual": evento.get("indice"),
                "total_waypoints": evento.get("total", mision.get("total_waypoints"))}})
        return None

    if nombre == "medicion":
        lectura = {"mission_number": numero, "machine": machine, "mision": evento.get("mision"),
                   **solo(evento, campos_medicion), "date": ahora()}
        db.readings.insert_one(lectura)
        if abierta:
            _activar(mision)
        return None

    if nombre == "alerta":
        #Una alerta por waypoint y misión: un dron que repite (o un bucle) no llena el disco de fotos
        if db.alerts.find_one({"mission_number": numero, "indice": evento["indice"]}, {"_id": 1}) is not None:
            return None
        alerta = {"number": siguiente_numero("alerts", db.alerts), "mission_number": numero,
                  "machine": machine, **solo(evento, campos_alerta), "foto": None,
                  "estado": "pendiente", "date": ahora(), "atendida_por": None, "fecha_atencion": None}
        if foto:
            carpeta_fotos.mkdir(parents=True, exist_ok=True)
            nombre_foto = f"alerta_{alerta['number']}.jpg"
            (carpeta_fotos / nombre_foto).write_bytes(foto)
            alerta["foto"] = nombre_foto
        db.alerts.insert_one(alerta)
        db.missions.update_one({"number": numero}, {"$inc": {"n_alertas": 1}})
        if abierta:
            _activar(mision)
        alerta.pop("_id", None)
        #Aviso a Protección Civil (correo/Telegram) en un hilo aparte; apagado si no hay configuración
        notificaciones_bm.notificar_en_segundo_plano(alerta)
        return alerta

    if nombre == "resultados":
        #R7A-05: resultados provisionales de una inundada abortada (llegan después de "abortada"). Solo se
        #guardan en una misión abierta o abortada que aún no tenga resultados. Si no cupo en un mensaje llega
        #en partes ("parte" 1..n): la 1 los pone y las demás se agregan
        if "resultados" not in evento or not (abierta or mision.get("estado") == "abortada"):
            return None
        if evento.get("parte", 1) == 1:
            if not mision.get("resultados"):
                db.missions.update_one({"number": numero}, {"$set": {
                    "resultados": evento["resultados"], "resultados_provisionales": bool(evento.get("provisional")),
                    **solo(evento, campos_fin_mision)}})
        elif "resultados_provisionales" in mision:
            db.missions.update_one({"number": numero, f"resultados.{max_indice - 1}": {"$exists": False}},
                                   {"$push": {"resultados": {"$each": evento["resultados"]}}})
        return None

    if not abierta:
        return None             # fin / abortada repetidos: la misión ya está cerrada

    if nombre == "fin":
        cambios = {"estado": "terminada", "fin": ahora(), **solo(evento, campos_fin_mision)}
        if "resultados" in evento:
            cambios["resultados"] = evento["resultados"]
        db.missions.update_one({"number": numero}, {"$set": cambios})
        return None

    # abortada
    db.missions.update_one({"number": numero}, {"$set": {
        "estado": "abortada", "motivo": evento.get("motivo"), "fin": ahora()}})
    return None


# ---------------------------------------------------------------------------
# Reinicio del dron con una misión activa (PROTOCOLO.md §7, auditoría de firmware R3F-06)
# ---------------------------------------------------------------------------
#El firmware guarda la misión y su geocerca solo en RAM: si el ESP32 se reinicia (cambio de batería,
#brownout) la pierde. Lo informa en cada estado_dron con "arranque" (cambia en cada encendido) y la
#geocerca que tiene de verdad. La API guarda el arranque al iniciarse la misión y, si luego no coincide
#(o la geocerca ya no es la de esa misión), la marca interrumpida para no mostrarla como activa.
patron_arranque = re.compile(r"[0-9A-Fa-f]{1,16}")
motivo_reinicio = "reinicio del dron: perdió la misión y su geocerca"


def guardar_arranque(machine: str, mission_number, arranque) -> None:
    """Paso 1 de §7: con la misión 'iniciada', se guarda el arranque del último estado_dron del dron."""
    if not isinstance(arranque, str) or not patron_arranque.fullmatch(arranque):
        return
    filtro = {"machine": machine, "estado": {"$in": list(estados_activos)}}
    if es_entero(mission_number, 1):
        filtro["number"] = mission_number
    mision = db.missions.find_one(filtro, {"number": 1}, sort=[("number", -1)])
    if mision is not None:
        db.missions.update_one({"number": mision["number"]}, {"$set": {"arranque": arranque}})


def revisar_reinicio(machine: str, estado: dict) -> dict | None:
    """Paso 2a de §7. Con un estado_dron que trae "arranque" o "geocerca": si la misión en curso del dron
    tiene arranque guardado y el dron ya no es ese arranque o no tiene su geocerca, la misión pasa a
    "interrumpida" con motivo_reinicio. Devuelve {"number", "armado"} de la misión cerrada o None.
    Un firmware sin estos campos (o el simulador) no cambia nada."""
    arranque, geocerca = estado.get("arranque"), estado.get("geocerca")
    if not isinstance(arranque, str) and not isinstance(geocerca, dict):
        return None
    mision = db.missions.find_one({"machine": machine, "estado": "en_curso", "arranque": {"$exists": True}},
                                  {"number": 1, "arranque": 1, "demostracion": 1}, sort=[("number", -1)])
    if mision is None:
        return None
    perdida = isinstance(arranque, str) and arranque != mision["arranque"]
    #Una demostración (banco) no lleva geocerca a propósito (enlace_api.c: .activa = !demostracion): solo
    #el arranque dice si se perdió (R5A-01: antes toda demostración se marcaba "reinicio del dron")
    if isinstance(geocerca, dict) and not mision.get("demostracion"):
        perdida = perdida or geocerca.get("activa") is not True or geocerca.get("mision") != mision["number"]
    if not perdida:
        return None
    resultado = db.missions.update_one({"number": mision["number"], "estado": "en_curso"},
                                       {"$set": {"estado": "interrumpida", "fin": ahora(), "motivo": motivo_reinicio}})
    if resultado.modified_count != 1:
        return None
    return {"number": mision["number"], "armado": estado.get("armado") is True}
