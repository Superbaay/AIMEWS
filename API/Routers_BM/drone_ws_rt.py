"""
Telemetría del dron por WebSocket (ejemplo enbedded/Examples/Dron_telemetria_ws).

Une dos lados, los dos en este router y con el mismo `manager`:
    Dron   ->  ws(s)://<api>/ws/machine
    Panel  ->  ws(s)://<api>/ws             (ruta "" bajo el prefijo /ws, sin barra final)
Lo común con la cámara (token inicial, reject, machine_exists, cola de un solo
escritor) vive en Library/ws_bm.py.

Protocolo del dron
------------------
    1. Primer mensaje (texto):  {"token": "<token de /machine_rt/token_machine>"}
       Si no llega en auth_timeout_s segundos o el token no sirve -> cierre 1008.
    2. La API responde {"tipo": "auth_ok", "machine": "kanan_01"}.
    3. El dron manda JSON de texto (máx. 8 KB) con un campo "tipo":
        {"tipo": "estado_dron", "version": "V0.2", "acciones": [...], ...}   al conectarse y al cambiar
           "acciones" = lo que el dron entiende (contratos.md §7.9). La API la guarda por dron;
           si no viene (firmware real) asume firmware_actions = iniciar_autoprueba y cero_altura.
        {"tipo": "telemetria", "datos": {<forma de sensor_data>}, ...}   N veces/s
        {"tipo": "autoprueba", "resultado": {<forma de auto_test_machine>}}
        {"tipo": "pid", "pid": {"alabeo": {"kp", "ki", "kd"}, ...}}   tras "pid" o "pid_leer"
           (ejes de pid_axes y ganancias finitas, como el comando del panel; si no, se descarta: R9A-09)
        {"tipo": "mision", "evento": ..., ...}                  eventos de la misión
        {"tipo": "ota", "estado": "descargando|instalado|error|confirmado", "porcentaje"?, ...}
           avance de una actualización (la manda POST /ota/deploy, ver ota_rt.py)
        {"tipo": "empuje", "us": [1100..1800], "gramos": [[8 números] x 4], "valida", "comun_g",
         "guardado", "error"}   tras "empuje_guardar" o "empuje_leer" (dron v1 mejorado, v1m_01;
           ver enbedded/Dron/PROTOCOLO.md §2.4). La API no lo revisa: solo lo reenvía.
       Todo se reenvía a los paneles con "machine" añadido. Otro "tipo" se descarta.
       El texto se lee con ws_bm.loads_finite: NaN, Infinity y floats desbordados pasan a null
       (auditoría L2-01). La telemetría se guarda limpia (clean_telemetry: sin "_id", sin claves
       con "$" o ".", textos cortos). Los "mision" pasan por una cubeta de mission_event_burst
       mensajes (mission_event_hz por segundo) por dron; las alertas además por una de alert_burst
       (alert_hz por segundo) para guardarse: lo que sobra se cuenta en "descartados" (GET /ws/drones).
       estado_dron puede traer "max_mensaje" (bytes, de min_declared_message a max_message_bytes):
       el tamaño máximo de mensaje que el dron lee. Sin él se asume firmware_max_message (1024 B,
       TAM_MENSAJE_MAX de enbedded/Dron) y un comando más grande se rechaza en vez de mandarlo
       para que el firmware lo tire en silencio (auditoría L2-12).
       estado_dron puede traer "altitud_waypoint_m": [mín, máx] en metros sobre el despegue: iniciar_mision
       rechaza un plan con un waypoint fuera de ese rango antes de crear la misión (auditoría R3A-07).
       Segunda conexión con el mismo nombre (auditoría L2-08): si la vigente recibió algo hace
       menos de alive_s, la nueva se rechaza (1008 "Already connected"); si no, la nueva la
       reemplaza (la vieja se cierra con 4000) y los paneles reciben un aviso.
       Envío al dron con send_timeout_s (auditoría L2-09): un dron que no lee se desconecta en vez
       de bloquear a los paneles.
       El firmware del ejemplo (Examples/Dron_telemetria_ws) solo manda estado_dron, telemetria y
       autoprueba; el del dron v1 mejorado (enbedded/Dron) también pid y empuje.
    4. La API le reenvía lo que manda el panel ("from" = usuario del panel):
        {"tipo": "comando", "action": "armar", "from": "superbaay"}
        {"tipo": "comando", "action": "modo", "modo": "altitud", "from": ...}
        {"tipo": "comando", "action": "pid", "pid": {"alabeo": {"kp": 1, "ki": 0, "kd": 0.1}, ...}, "from": ...}
        {"tipo": "comando", "action": "probar_motor", "motor": 2, "us": 1200, "from": ...}
        {"tipo": "comando", "action": "calibrar_esc", "paso": "max|min|fin", "from": ...}
        {"tipo": "comando", "action": "empuje_guardar", "tabla_empuje": [[8 gramos] x 4], "from": ...}
        {"tipo": "comando", "action": "empuje_leer", "from": ...}
        {"tipo": "comando", "action": "iniciar_mision", "from": ...,
         "mision": {"mission_number": M, "plan_number": N, "tipo": "seco|inundado",
                    "home": {"latitude", "longitude"}, "geocerca_m": 8000, "altura_max_m": 122,
                    "coordinates_list": [{"latitude", "longitude", "altitude"?}, ...]}}
           Los waypoints salen SIEMPRE del plan guardado N (POST /mission_plans), revalidado con
           mapa_bm.validar_plan; nunca del panel. Ver "Geocerca en iniciar_mision" en
           docs/mapa/contratos_mapa.md. Modo banco: "mision": {"mission_number", "tipo",
           "demostracion": true, "geocerca_m", "altura_max_m"} (sin waypoints).
           El dron debe devolver mission_number en cada evento "mision" de esa misión.
        {"tipo": "control", "action": "movimiento", "from": ...,
         "ejes": {"potencia", "guinada", "cabeceo", "alabeo"}}      palancas a 10 Hz, de -1 a 1
       "tipo" va siempre primero: el lector del firmware busca la primera clave "tipo".
       El dron ignora las acciones y tipos que no conoce (el firmware del ejemplo solo atiende
       iniciar_autoprueba y cero_altura, y no lee mensajes de 512 bytes o más; el del dron v1
       mejorado lee hasta 1024 bytes: un empuje_guardar completo ocupa ~250 bytes con gramos
       de un decimal y ~730 en el peor caso de decimales, ver tests/test_dron_v1m.py).

Protocolo del panel (sitio_web/panel_control/main.js y Control_dron/main.js)
---------------------------------------------------------------------------
    1. Recibe {"message": "WebSocket connection established"} y
       {"message": "please send a password"}.
    2. Primer mensaje {"token": "<token de /token>"}; sin él en auth_timeout_s, o con
       un token inválido o un rol que no sea 4 / O5-1, recibe {"message": "Unauthorized"}
       y se cierra con 1008. Si sirve, recibe {"message": "Password received"}.
    3. Recibe lo que manda el dron: estado_dron, telemetria, autoprueba (con "machine").
    3b. También recibe "pid", "mision" y "empuje" del dron (con "machine").
    4. Manda {"tipo": "comando", "action": <drone_actions>, "machine": "kanan_01", ...campos}
       y recibe la respuesta {"tipo": "comando", "action": ..., "api_response": {"message": ...}}.
       "machine" es obligatorio ("Falta machine") salvo en broadcast_actions
       (iniciar_autoprueba, cero_altura), que sin él van a todos los drones.
       Una acción que el dron no declaró responde "El dron <nombre> no admite <acción>"
       y no se reenvía.
       Campos que se reenvían (lista blanca, ver command_fields): "modo", "pid", "mision",
       "motor" (int 1..4), "us" (int 1000..2000), "paso" (max|min|fin) y "tabla_empuje"
       (4 listas de 8 números finitos en [0, 5000]).
       Si un campo no tiene la forma esperada, el comando no se reenvía y api_response lo dice
       ("Invalid fields: ..."). probar_motor exige motor y us, calibrar_esc exige paso y
       empuje_guardar exige tabla_empuje (required_fields): sin ellos tampoco se reenvían.
       Las acciones del banco (probar_motor, calibrar_esc, empuje_guardar, empuje_leer) mueven
       motores o escriben la NVS del dron: NUNCA son broadcast, siempre llevan "machine".
    5. Manda {"tipo": "control", "action": "movimiento", "ejes": {...}, "machine": "kanan_01"}
       a 10 Hz. Se reenvía SOLO al dron indicado ("machine" obligatorio) y SIN respuesta
       por paquete. Más de max_control_hz paquetes por segundo y panel se descartan en silencio. Solo si el paquete es inválido (ejes fuera de [-1, 1], falta un eje,
       sin "machine") recibe {"tipo": "control", "action": ..., "api_response": {"message": ...}},
       que el panel ignora.
    Un mensaje de más de 8 KB (bytes UTF-8) recibe {"tipo": "comando", "action": null,
    "api_response": {"message": "Message too large"}}.

Lo que se guarda en Mongo (sin frenar el WebSocket: todo pasa por Library/escritor_bm.py)
------------------------------------------------------------------------------------------
    - "telemetria": hasta escritor_bm.max_guardar_hz mensajes por segundo y dron, en
      machine_telemetry_data (la misma que lee GET /machine_telemetry_rt/sensor_data).
    - "iniciar_mision" válido: la misión se registra en "missions" (estado "enviada") ANTES de
      mandarla, y su número viaja al dron como mision.mission_number; si no llegó a ningún dron
      queda "no_entregada". Pasa a "en_curso" con el primer evento del dron (ver misiones_bm).
    - "mision" del dron (waypoint, medicion, alerta, fin, abortada, rechazada): actualiza la
      misión, guarda la medición en "readings" y la alerta en "alerts" con la foto de la
      ESP32-CAM. Cuando la alerta queda guardada, los paneles reciben
      {"tipo": "alerta_registrada", "machine", "number", "mission_number", "foto": bool}.
      Ver Library/misiones_bm.py y Routers_BM/mission_rt.py.

Roles: el rol del panel se vuelve a leer en la base al conectarse, en cada comando, cada
role_check_s en las palancas y cada panel_watch_s aunque el panel no mande nada
(security_bm.rol_efectivo, que también compara token_version). Bajar de rol, cambiar la
contraseña o borrar a un usuario le quita el control del dron sin esperar a que venza su token
de 24 h; panel_watchdog además cierra el /ws con 1008 ("Unauthorized" si el token quedó revocado
o el usuario no existe, "Role insuficiente" si el rol ya no alcanza). Al conectarse, un rol que
no alcanza recibe {"message": "Unauthorized"} y cierre 1008 con reason "Role insuficiente".
Dron y cámara: ws_bm.receive_token rechaza ("Unauthorized", 1008) un token de máquina cuya "tv"
no sea la token_version actual de la máquina (PATCH /machine_rt/update_machine_password la sube).

El prefijo /ws ya lo deja pasar el túnel de Cloudflare (samati_web.yml), por
eso la ruta del dron es /ws/machine y no hace falta tocar el túnel.
"""
import asyncio
import json
import math
import time
from fastapi import APIRouter, Depends, WebSocket, WebSocketDisconnect, status
from jose import JWTError
from pymongo.errors import PyMongoError
from Library import mapa_bm
from Library import misiones_bm
from Library import security_bm
from Library import ws_bm
from Library.db_bm import db
from Library.escritor_bm import escritor_global

router = APIRouter(
    prefix="/ws",
    tags=["Drone WS"]
)

auth_timeout_s = ws_bm.auth_timeout_s
max_message_bytes = 8 * 1024                # una telemetría ronda 700 bytes
drone_types = {"estado_dron", "telemetria", "autoprueba", "pid", "mision", "ota", "empuje"}
#Acciones del panel (copia de ACCIONES_PANEL de simulador/contratos.py + abortar_mision; la API
#no importa del simulador). Cualquier otra se rechaza en el panel. El firmware real solo
#atiende iniciar_autoprueba y cero_altura e ignora en silencio el resto
drone_actions = {
    "armar", "desarmar", "despegar", "aterrizar", "mantener_posicion",
    "regresar_casa", "paro_emergencia", "modo", "pid", "pid_leer",
    "iniciar_autoprueba", "cero_altura",
    "iniciar_mision", "abortar_mision",
    #Banco del dron v1 mejorado (enbedded/Dron/PROTOCOLO.md §3-§4). No van en broadcast_actions:
    #un probar_motor que llegara a todos los drones haría girar motores que nadie está mirando
    "probar_motor", "calibrar_esc", "empuje_guardar", "empuje_leer",
}
#Lo que un dron puede declarar en estado_dron.acciones: las del panel + "ota" (solo la manda
#POST /ota/deploy, ver ota_rt.py; el panel no puede pedirla por el WebSocket)
declarable_actions = frozenset(drone_actions | {"ota"})
#Lo único que entiende el firmware real (enlace_api.c): se asume si el dron no declara "acciones"
firmware_actions = frozenset({"iniciar_autoprueba", "cero_altura"})
#Acciones de seguridad (R7A-01): con Mongo caído siguen llegando al dron con el rol que la base confirmó antes
#(security_bm.rol_sin_base). Las demás responden "Base de datos no disponible"
safety_actions = frozenset({"paro_emergencia", "desarmar", "aterrizar", "regresar_casa", "abortar_mision",
                            "mantener_posicion"})
#R9A-04: de ellas, solo estas tres (detienen el dron, no lo llevan a otro lado) valen también con el rol del JWT
#que la base nunca confirmó (API arrancada durante la caída o entrada vencida). regresar_casa, mantener_posicion y
#abortar_mision mueven el dron o cambian su misión: piden un rol confirmado por la base, igual que las palancas
unconfirmed_safety_actions = frozenset({"paro_emergencia", "desarmar", "aterrizar"})
db_down_message = "Base de datos no disponible"
#Acciones inofensivas que sin "machine" pueden ir a todos los drones; el resto exige destino
broadcast_actions = frozenset({"iniciar_autoprueba", "cero_altura"})
max_control_hz = 20                         # paquetes de palancas por segundo y panel (el panel manda 10)
control_axes = ("potencia", "guinada", "cabeceo", "alabeo")
pid_gains = ("kp", "ki", "kd")
#Ejes de PID que existen (R9A-09): los del dron grande y el simulador (alabeo, cabeceo, guinada, altitud) y los del
#lazo de ángulo del v1m (nivel_*, enbedded/Dron/PROTOCOLO.md). Lista blanca: una clave como "__proto__" o
#"constructor" en un "pid" del dron ya no llega a los paneles (contaminaba Object.prototype del navegador)
pid_axes = frozenset({"alabeo", "cabeceo", "guinada", "altitud", "nivel_alabeo", "nivel_cabeceo"})
max_pid_axes = 8
max_name_len = 32                           # modo y nombres de eje del PID
mision_types = {"seco", "inundado"}
#Banco (PROTOCOLO.md §3). Los límites del firmware (tope de 1500 us en probar_motor, banco y
#DESARMADO) los vuelve a aplicar el dron: la API solo rechaza lo que ningún dron debe recibir
motor_range = (1, 4)                        # M1..M4 (contratos.h §3)
us_range = (1000, 2000)                     # pulso de ESC en microsegundos
calibration_steps = ("max", "min", "fin")
thrust_motors = 4
thrust_points = 8                           # EMPUJE_US_TABLA: 1100, 1200, ..., 1800 us
max_thrust_g = 5000                         # gramos por punto (PROTOCOLO §4); el plan estima ~500 g por motor, 5 kg ya es un error de captura
#Campos sin los que la acción no tiene sentido: sin ellos ni se reenvía
required_fields = {
    "iniciar_mision": ("mision",),
    "probar_motor": ("motor", "us"),
    "calibrar_esc": ("paso",),
    "empuje_guardar": ("tabla_empuje",),
}
role_check_s = 10                           # cada cuánto se revisa el rol de un panel que solo mueve palancas
panel_watch_s = role_check_s                # cada cuánto se revisa el rol/token de TODO panel (panel_watchdog)
send_timeout_s = 2.0                        # envío al dron (L2-09): pasado esto se corta esa conexión
alive_s = 3.0                               # conexión de dron "viva": recibió algo hace menos de esto (L2-08)
telemetry_max_age_s = 5.0                   # iniciar_mision exige telemetría con fix así de reciente
firmware_max_message = 1024                 # TAM_MENSAJE_MAX de enbedded/Dron/main/enlace_api.c (L2-12)
min_declared_message = 256                  # estado_dron.max_mensaje admitido: de esto a max_message_bytes
mission_event_burst = 100                   # eventos "mision" por dron: ráfaga (el fin trae alertas + resultados)
mission_event_hz = 10                       # ... y ritmo sostenido (L2-07)
alert_burst = mapa_bm.max_waypoints         # alertas que se guardan de golpe: una por waypoint al terminar
alert_hz = 0.5                              # ... y ritmo sostenido; las que sobran solo se reenvían
telemetry_max_depth = 3                     # clean_telemetry: niveles de objetos anidados
telemetry_max_keys = 40
telemetry_max_text = 64
telemetry_max_list = 32
telemetry_reserved = frozenset({"machine_name", "date", "fuente"})    # las pone la API


def is_number(value) -> bool:
    """int o float finito; bool no cuenta (en Python True es un int). json.loads acepta NaN."""
    #Entero acotado (R10A-08): math.isfinite de un entero de 400 dígitos lanza OverflowError y cerraba el /ws
    if isinstance(value, int) and not isinstance(value, bool):
        return abs(value) < 2**63
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def check_pid(pid) -> dict:
    """{eje: {kp, ki, kd}} con números finitos y ejes de pid_axes. Devuelve una copia limpia o lanza ValueError.
    La usan el comando "pid" del panel y el mensaje "pid" del dron (R9A-09)."""
    if not isinstance(pid, dict) or not pid or len(pid) > max_pid_axes:
        raise ValueError("pid must be an object {axis: {kp, ki, kd}}")
    clean = {}
    for axis, gains in pid.items():
        if not isinstance(axis, str) or not 0 < len(axis) <= max_name_len or axis not in pid_axes:
            raise ValueError("invalid pid axis")
        if not isinstance(gains, dict) or set(gains) != set(pid_gains) \
                or not all(is_number(gains[g]) for g in pid_gains):
            raise ValueError(f"pid.{axis} must be {{kp, ki, kd}} with numbers")
        clean[axis] = {g: gains[g] for g in pid_gains}
    return clean


max_drone_text = 200                        # "error"/"detalle" del dron que se reenvían como texto
max_version_text = 32                       # versiones de firmware ("0.3.0", "SIM-0.3")


def short_text(value, limit: int = max_drone_text) -> str | None:
    """Texto recortado a limit caracteres, o None si no es texto."""
    return value[:limit] if isinstance(value, str) else None


def check_drone_pid(message: dict) -> bool:
    """R10A-03: el "pid" del dron se limpia eje por eje en vez de tirarse entero. Un eje conocido con kp/ki/kd en
    null (la rama del firmware para ganancias no finitas, enlace_api.c armar_pid) se reenvía como null: el panel
    conserva su pestaña con sus valores. Un eje desconocido o con otros valores inválidos se quita (R9A-09: nada de
    "__proto__" ni de NaN en los paneles). "error" se reenvía como texto acotado. Devuelve False si no queda nada
    útil (ningún eje y ningún error): entonces no se reenvía."""
    pid = message.get("pid")
    if not isinstance(pid, dict):
        return False
    clean = {}
    for axis, gains in pid.items():
        if not isinstance(axis, str) or axis not in pid_axes or not isinstance(gains, dict) \
                or set(gains) != set(pid_gains):
            continue
        if all(is_number(gains[g]) for g in pid_gains):
            clean[axis] = {g: gains[g] for g in pid_gains}
        elif all(gains[g] is None for g in pid_gains):
            clean[axis] = None
    message["pid"] = clean
    if "error" in message and message["error"] is not None:
        message["error"] = short_text(message["error"]) or "error del dron sin texto"
    if "guardado" in message and not isinstance(message["guardado"], bool):
        del message["guardado"]
    return bool(clean) or bool(message.get("error"))


def version_text(value) -> str | None:
    """Versión de firmware como texto de hasta max_version_text caracteres; otra cosa (o una más larga) es None:
    recortada engañaría a la comparación anti-downgrade (R10A-09)."""
    return value if isinstance(value, str) and len(value) <= max_version_text else None


def clean_ota(message: dict) -> dict:
    """R10A-09: copia por lista blanca del {"tipo": "ota"} del dron (enlace_armar_aviso_ota: estado, version,
    version_actual, porcentaje, detalle). Lo que guarda GET /ota/status y lo que llega a los paneles es esto:
    un "ota" con 1500 niveles de anidamiento daba 500 en /ota/status."""
    clean = {"tipo": "ota", "machine": message.get("machine")}
    for key in ("estado", "version", "version_actual"):
        text = version_text(message.get(key))
        if text is not None:
            clean[key] = text
    for key in ("detalle", "error"):
        text = short_text(message.get(key))
        if text is not None:
            clean[key] = text
    percent = message.get("porcentaje")
    if is_number(percent) and 0 <= percent <= 100:
        clean["porcentaje"] = percent
    return clean


def check_mision(mision, tipo_mision=None) -> dict:
    """Lo que el panel puede pedir en iniciar_mision (contrato "Geocerca en iniciar_mision"):
        {"plan_number": N, "tipo"?: "seco|inundado"}     plan guardado; sus waypoints los pone la API
        {"demostracion": true, "tipo"?: ...}               banco, SIN coordinates_list
    "tipo_mision" (dentro de mision o junto a ella) es sinónimo de "tipo"; por defecto "seco".
    Los coordinates_list que mande el cliente junto a plan_number se ignoran.
    Devuelve el pedido limpio o lanza ValueError."""
    if not isinstance(mision, dict):
        raise ValueError("mision must be an object")
    tipo = mision.get("tipo_mision", mision.get("tipo", tipo_mision))
    tipo = "seco" if tipo is None else tipo
    if tipo not in mision_types:
        raise ValueError("mision.tipo must be seco or inundado")
    plan = mision.get("plan_number")
    if plan is not None:
        if not is_int(plan) or plan < 1:
            raise ValueError("mision.plan_number must be a positive integer")
        if mision.get("demostracion") is not None and mision.get("demostracion") is not False:
            raise ValueError("plan_number and demostracion cannot go together")
        return {"plan_number": plan, "tipo": tipo}
    if mision.get("demostracion") is True and "coordinates_list" not in mision:
        return {"tipo": tipo, "demostracion": True}
    raise ValueError("mision needs plan_number (a plan saved in /mission_plans); without it only "
                     "{\"demostracion\": true} without coordinates_list is accepted")


def is_int(value) -> bool:
    """int de verdad: ni bool (True == 1 en Python) ni float (1.0 o 1.5 no son un motor)."""
    return isinstance(value, int) and not isinstance(value, bool)


def check_int_range(name: str, value, low: int, high: int) -> int:
    if not is_int(value) or not low <= value <= high:
        raise ValueError(f"{name} must be an integer between {low} and {high}")
    return value


def check_thrust_table(table) -> list:
    """tabla_empuje: 4 listas (M1..M4) de 8 números finitos en [0, max_thrust_g] (gramos en
    1100..1800 us). Devuelve una copia limpia o lanza ValueError."""
    if not isinstance(table, list) or len(table) != thrust_motors:
        raise ValueError(f"tabla_empuje must be a list of {thrust_motors} lists (M1..M4)")
    clean = []
    for index, row in enumerate(table, start=1):
        if not isinstance(row, list) or len(row) != thrust_points:
            raise ValueError(f"tabla_empuje M{index} must have {thrust_points} numbers")
        if not all(is_number(grams) and 0 <= grams <= max_thrust_g for grams in row):
            raise ValueError(f"tabla_empuje M{index} values must be numbers between 0 and {max_thrust_g}")
        clean.append(list(row))
    return clean


def command_fields(info: dict, action: str | None = None) -> dict:
    """Campos extra de un comando del panel que se reenvían al dron (lista blanca).
    Lo que no está en la lista se descarta; lo que está con mala forma lanza ValueError.
    Con action, además exige los required_fields de esa acción."""
    missing = [name for name in required_fields.get(action, ()) if name not in info]
    if missing:
        raise ValueError(f"{action} requires {' and '.join(missing)}")
    fields = {}
    if "modo" in info:
        if not isinstance(info["modo"], str) or not 0 < len(info["modo"]) <= max_name_len:
            raise ValueError("modo must be a short string")
        fields["modo"] = info["modo"]
    if "pid" in info:
        fields["pid"] = check_pid(info["pid"])
    if "mision" in info:
        fields["mision"] = check_mision(info["mision"], info.get("tipo_mision"))
    if "motor" in info:
        fields["motor"] = check_int_range("motor", info["motor"], *motor_range)
    if "us" in info:
        fields["us"] = check_int_range("us", info["us"], *us_range)
    if "paso" in info:
        if info["paso"] not in calibration_steps:
            raise ValueError("paso must be max, min or fin")
        fields["paso"] = info["paso"]
        #Con "max", el firmware sin ADC de batería exige que el usuario confirme que está desconectada
        #(PROTOCOLO.md calibrar_esc, R3F-04). Solo un booleano y solo con "max"
        if "bateria_desconectada" in info:
            if info["paso"] != "max" or not isinstance(info["bateria_desconectada"], bool):
                raise ValueError("bateria_desconectada must be a boolean and only goes with paso max")
            fields["bateria_desconectada"] = info["bateria_desconectada"]
    if "tabla_empuje" in info:
        fields["tabla_empuje"] = check_thrust_table(info["tabla_empuje"])
    if len(json.dumps(fields)) > max_message_bytes:
        raise ValueError("fields too large")
    return fields


def declared_actions(acciones) -> frozenset:
    """estado_dron.acciones -> conjunto de acciones. Sin lista válida, las del firmware real.
    Solo cuenta lo que está en drone_actions (L2-08: un dron no se inventa acciones)."""
    if not isinstance(acciones, list) or not all(isinstance(a, str) for a in acciones):
        return firmware_actions
    return frozenset(a for a in acciones if a in declarable_actions)


def declared_altitude_range(value) -> tuple[float, float] | None:
    """estado_dron.altitud_waypoint_m = [mín, máx] (m sobre el despegue) que el dron acepta en un waypoint,
    o None si no lo declara o no es válido (R3A-07: el simulador acepta 3–11 m; el v1m, hasta altura_max_m)."""
    if not isinstance(value, (list, tuple)) or len(value) != 2:
        return None
    lo, hi = value
    if not all(isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v) for v in (lo, hi)):
        return None
    if not 0 <= lo < hi <= mapa_bm.altura_max_m:
        return None
    return float(lo), float(hi)


def declared_max_distance(value) -> float | None:
    """estado_dron.distancia_max_m: a cuántos metros del home acepta waypoints el dron (el simulador 1000).
    None si no lo declara o no es válido (0 < d ≤ geocerca_radio_m). Auditoría R4A-07."""
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        return None
    return float(value) if 0 < value <= mapa_bm.geocerca_radio_m else None


def check_distances(machine: str, home: dict, points: list[dict], max_distance: float | None,
                    takeoff: dict | None = None):
    """Cada waypoint a no más de lo que declaró el dron, medido como lo mide él: desde donde está ahora
    (su despegue; R5A-05). Sin posición GPS reciente, desde el home del plan (check_drone_position exige
    igual el dron cerca del home). Lanza ValueError (antes el simulador rechazaba a 1 km una misión que la
    API ya había creado y mandado: R4A-07)."""
    if max_distance is None:
        return
    references = [("the drone's reference point", takeoff)] if takeoff else [("the home", home)]
    for index, point in enumerate(points):
        for label, reference in references:
            distance = mapa_bm.distancia_m(reference, point)
            if distance > max_distance:
                raise ValueError(f"waypoint {index + 1} is {distance:.0f} m from {label}; {machine} accepts at "
                                 f"most {max_distance:g} m (estado_dron.distancia_max_m)")


def declared_distance_origin(value) -> dict | None:
    """estado_dron.origen_distancia: punto fijo desde el que el dron mide distancia_max_m (R6A-04)."""
    if not isinstance(value, dict) or not mapa_bm.coordenada_valida(value.get("latitude"), value.get("longitude")):
        return None
    return {"latitude": float(value["latitude"]), "longitude": float(value["longitude"])}


def distance_reference(drone: "drone_conn") -> dict | None:
    """Desde dónde mide el dron sus waypoints: el origen que declaró; si no, su posición GPS actual."""
    return drone.distance_origin or drone_gps(drone)


def drone_gps(drone: "drone_conn") -> dict | None:
    """Última posición GPS con fix de la telemetría del dron, o None."""
    datos = (drone.last_telemetry or {}).get("datos")
    gps = datos.get("gps") if isinstance(datos, dict) else None
    if not isinstance(gps, dict) or gps.get("fix") is not True \
            or not mapa_bm.coordenada_valida(gps.get("latitude"), gps.get("longitude")):
        return None
    return {"latitude": gps["latitude"], "longitude": gps["longitude"]}


def check_altitudes(machine: str, points: list[dict], altitude_range: tuple[float, float] | None):
    """Cada waypoint con "altitude" dentro del rango que declaró el dron. Lanza ValueError: antes la API
    creaba y mandaba la misión y el simulador la rechazaba (auditoría R3A-07)."""
    if altitude_range is None:
        return
    lo, hi = altitude_range
    for index, point in enumerate(points):
        altitude = point.get("altitude")
        if altitude is not None and not lo <= altitude <= hi:
            raise ValueError(f"waypoint {index + 1} altitude {altitude:g} m is outside the {lo:g}-{hi:g} m "
                             f"that {machine} accepts (estado_dron.altitud_waypoint_m)")


def declared_max_message(value) -> int:
    """estado_dron.max_mensaje -> bytes que el dron puede leer. Sin un entero válido, el del firmware."""
    if is_int(value) and min_declared_message <= value <= max_message_bytes:
        return value
    return firmware_max_message


def _clean_value(value, depth: int):
    """Un valor de telemetría limpio, o _drop si no sirve."""
    if value is None or isinstance(value, bool):
        return value
    if isinstance(value, int):
        return value if -2 ** 63 <= value < 2 ** 63 else _drop       # BSON no guarda enteros más grandes
    if isinstance(value, float):
        return value if math.isfinite(value) else None
    if isinstance(value, str):
        return value if len(value) <= telemetry_max_text else _drop
    if isinstance(value, dict):
        return _clean_object(value, depth + 1) if depth < telemetry_max_depth else _drop
    if isinstance(value, list):
        if len(value) > telemetry_max_list:
            return _drop
        items = [_clean_value(item, telemetry_max_depth) for item in value]   # listas: solo escalares
        return [item for item in items if item is not _drop]
    return _drop


_drop = object()


def _clean_object(data: dict, depth: int):
    clean = {}
    for key, value in list(data.items())[:telemetry_max_keys]:
        if not isinstance(key, str) or not 0 < len(key) <= max_name_len \
                or key[0] in "_$" or "." in key or (depth == 1 and key in telemetry_reserved):
            continue
        value = _clean_value(value, depth)
        if value is not _drop:
            clean[key] = value
    return clean


def clean_telemetry(datos) -> dict | None:
    """Copia de "datos" de una telemetría apta para Mongo (auditoría L2-10): sin "_id" ni claves
    que empiecen con _ o $ o tengan punto, sin machine_name/date/fuente (las pone la API), con
    a lo más telemetry_max_depth niveles, telemetry_max_keys claves por objeto, textos de
    telemetry_max_text y listas de telemetry_max_list escalares. Lo que no cumple se quita.
    None si no queda nada."""
    if not isinstance(datos, dict):
        return None
    clean = _clean_object(datos, 1)
    return clean or None


class token_bucket:
    """Cubeta de fichas: ráfaga de burst y luego rate por segundo."""

    def __init__(self, burst: float, rate: float):
        self.burst, self.rate = float(burst), float(rate)
        self.tokens = float(burst)
        self.time = time.monotonic()

    def take(self) -> bool:
        now = time.monotonic()
        self.tokens = min(self.burst, self.tokens + (now - self.time) * self.rate)
        self.time = now
        if self.tokens < 1:
            return False
        self.tokens -= 1
        return True


def check_axes(ejes) -> dict:
    """Los cuatro ejes de las palancas, números en [-1, 1]. Lanza ValueError si no."""
    if not isinstance(ejes, dict):
        raise ValueError("ejes must be an object")
    clean = {}
    for axis in control_axes:
        value = ejes.get(axis)
        if not is_number(value) or not -1 <= value <= 1:
            raise ValueError(f"ejes.{axis} must be a number between -1 and 1")
        clean[axis] = value
    return clean


class panel_conn(ws_bm.single_writer):
    """Un panel conectado. Un solo escritor por socket: todo pasa por sender().

    De la telemetría solo se guarda la MÁS RECIENTE por dron: si el navegador va
    lento (datos móviles), se salta mensajes en vez de acumular retraso. Los
    demás eventos (autoprueba, comandos, errores) sí se entregan todos (hasta 100
    pendientes).
    """
    max_events = 100

    def __init__(self, websocket: WebSocket, name: str):
        super().__init__(websocket, name)
        self.telemetry: dict[str, dict] = {}
        #Cubeta de fichas para los paquetes control: hasta max_control_hz por segundo
        self.control_tokens = float(max_control_hz)
        self.control_time = time.monotonic()
        self.role_checked = time.monotonic()    # última vez que se leyó el rol en la base
        #False hasta que la base confirme el rol en panel_control: mientras tanto (Mongo caído) las palancas se
        #deciden en cada paquete con la caché de roles, sin el rol del JWT de respaldo (R8A-01)
        self.rol_en_base = False

    def allow_control(self) -> bool:
        now = time.monotonic()
        self.control_tokens = min(max_control_hz,
                                  self.control_tokens + (now - self.control_time) * max_control_hz)
        self.control_time = now
        if self.control_tokens < 1:
            return False
        self.control_tokens -= 1
        return True

    def push_telemetry(self, machine: str, message: dict):
        self.telemetry[machine] = message
        self.wakeup.set()

    async def flush(self, events: list[dict]):
        telemetry, self.telemetry = self.telemetry, {}
        await super().flush(events + list(telemetry.values()))


class drone_conn:
    def __init__(self, websocket: WebSocket, name: str):
        self.websocket = websocket
        self.name = name
        self.lock = asyncio.Lock()          # varios paneles pueden mandar comandos a la vez
        self.state: dict | None = None      # último estado_dron
        self.actions: frozenset = firmware_actions     # lo que declaró en estado_dron.acciones
        self.last_telemetry: dict | None = None
        self.last_telemetry_t: float | None = None      # time.monotonic() de last_telemetry
        self.last_ota: dict | None = None   # último {"tipo": "ota"} (lo consulta GET /ota/status)
        self.last_rx = time.monotonic()     # último mensaje recibido (para alive_s)
        self.max_message = firmware_max_message         # estado_dron.max_mensaje
        self.altitude_range: tuple[float, float] | None = None   # estado_dron.altitud_waypoint_m (R3A-07)
        self.max_distance: float | None = None                   # estado_dron.distancia_max_m (R4A-07)
        self.distance_origin: dict | None = None                 # estado_dron.origen_distancia (R6A-04)
        self.restart_key: tuple | None = None                    # último (arranque, geocerca) revisado (R5A-07)
        self.mission_bucket = token_bucket(mission_event_burst, mission_event_hz)
        self.alert_bucket = token_bucket(alert_burst, alert_hz)
        self.dropped = 0                    # eventos del dron descartados por ritmo o por forma
        self.closed = False                 # reemplazada o cortada por no leer
        self.token: dict = {}               # token con el que se conectó (vigilar_maquina, R3A-01)
        self.messages = 0
        self.window_start = time.monotonic()
        self.rate_hz = 0.0

    def count_message(self):
        self.messages += 1
        elapsed = time.monotonic() - self.window_start
        if elapsed >= 5:
            self.rate_hz = round(self.messages / elapsed, 1)
            self.messages, self.window_start = 0, time.monotonic()

    def is_alive(self) -> bool:
        return not self.closed and time.monotonic() - self.last_rx < alive_s

    async def send(self, message: dict) -> bool:
        """Manda un JSON estándar al dron. Si el envío (incluida la espera del lock) pasa de
        send_timeout_s, el dron no está leyendo: se corta esta conexión (L2-09) y devuelve False."""
        if self.closed:
            return False
        text = ws_bm.dumps_strict(message)
        if text is None:
            return False
        try:
            return await asyncio.wait_for(self._send_locked(text), send_timeout_s)
        except asyncio.TimeoutError:
            self.drop("send timeout")
            return False

    async def _send_locked(self, text: str) -> bool:
        async with self.lock:
            try:
                await self.websocket.send_text(text)
                return True
            except (WebSocketDisconnect, RuntimeError):
                return False

    def drop(self, reason: str):
        """Saca al dron del manager y cierra su socket en segundo plano (sin esperar)."""
        if self.closed:
            return
        self.closed = True
        if manager.drones.get(self.name) is self:
            del manager.drones[self.name]
            manager.broadcast_event({"tipo": "error", "detalle": f"Dron {self.name} desconectado ({reason})",
                                     "machine": self.name})
        asyncio.get_running_loop().create_task(self._close(1011, reason))

    async def _close(self, code: int, reason: str):
        try:
            await asyncio.wait_for(self.websocket.close(code=code, reason=reason), send_timeout_s)
        except Exception:       # noqa: S110 - socket ya roto, colgado o cerrado: da igual, ya no es el vigente
            pass


class connection_manager:
    """Drones (por nombre de máquina) y paneles conectados."""

    def __init__(self):
        self.drones: dict[str, drone_conn] = {}
        self.panels: set[panel_conn] = set()

    def broadcast_event(self, event: dict):
        for panel in self.panels:
            panel.push_event(event)

    def add_panel(self, panel: panel_conn):
        self.panels.add(panel)
        #Lo último de cada dron en línea: el panel se pinta al instante sin esperar
        for drone in self.drones.values():
            if drone.state:
                panel.push_event(drone.state)
            if drone.last_telemetry:
                panel.push_telemetry(drone.name, drone.last_telemetry)

    def remove_panel(self, panel: panel_conn):
        self.panels.discard(panel)

    def from_drone(self, drone: drone_conn, message: dict):
        #Solo la conexión registrada habla por el dron (R4A-04): una reemplazada o cortada se calla
        if drone.closed or self.drones.get(drone.name) is not drone:
            return
        message["machine"] = drone.name
        if message["tipo"] == "telemetria":
            drone.count_message()
            drone.last_telemetry = message
            drone.last_telemetry_t = time.monotonic()
            for panel in self.panels:
                panel.push_telemetry(drone.name, message)
            datos = clean_telemetry(message.get("datos"))
            if datos is not None:
                escritor_global.telemetria_recibida(drone.name, datos)
            return
        if message["tipo"] == "mision":
            #Ritmo por dron (L2-07): un bucle o un token filtrado no llena Mongo, el disco ni los paneles
            if not drone.mission_bucket.take():
                drone.dropped += 1
                return
            if message.get("evento") != "alerta" or drone.alert_bucket.take():
                self.save_mission_event(drone.name, message)
                #PROTOCOLO §7 (R3F-06): con la misión iniciada se guarda el arranque del dron, para notar
                #si luego se reinicia y la pierde. El escritor procesa en orden: va después del evento
                if message.get("evento") == "iniciada":
                    escritor_global.encolar(misiones_bm.guardar_arranque, drone.name,
                                            message.get("mission_number"), (drone.state or {}).get("arranque"))
            else:
                drone.dropped += 1      # la alerta igual llega a los paneles; solo no se guarda otra foto
        if message["tipo"] == "pid":
            #R9A-09: solo ejes de la lista blanca con ganancias finitas; un dron con la credencial filtrada no mete
            #claves arbitrarias en los paneles. R10A-03: un eje inválido se quita (o queda null si el firmware lo
            #mandó en null), pero el resto y el "error" del dron sí llegan
            if not check_drone_pid(message):
                drone.dropped += 1
                return
        if message["tipo"] == "ota":
            message = clean_ota(message)
            drone.last_ota = message
        if message["tipo"] == "estado_dron":
            #R10A-09: la versión solo como texto corto (POST /ota/deploy la compara con la del firmware)
            if "version" in message:
                message["version"] = version_text(message["version"])
            drone.state = message
            drone.actions = declared_actions(message.get("acciones"))
            drone.max_message = declared_max_message(message.get("max_mensaje"))
            drone.altitude_range = declared_altitude_range(message.get("altitud_waypoint_m"))
            drone.max_distance = declared_max_distance(message.get("distancia_max_m"))
            drone.distance_origin = declared_distance_origin(message.get("origen_distancia"))
            self.check_restart(drone.name, message)
        self.broadcast_event(message)

    def check_restart(self, machine: str, estado: dict):
        """PROTOCOLO §7 (R3F-06): si el dron se reinició y perdió la misión en curso, la API la marca
        interrumpida y avisa a los paneles (en segundo plano, por el escritor)."""
        if not isinstance(estado.get("arranque"), str) and not isinstance(estado.get("geocerca"), dict):
            return
        #Solo cuando cambia lo que importa (arranque o geocerca activa/misión) y con el ritmo de los eventos
        #de misión: antes cada estado_dron encolaba una consulta y un bucle llenaba el escritor (R5A-07)
        geocerca = estado.get("geocerca") if isinstance(estado.get("geocerca"), dict) else {}
        key = (estado.get("arranque"), geocerca.get("activa"), geocerca.get("mision"))
        drone = self.drones.get(machine)
        if drone is None or key == drone.restart_key or not drone.mission_bucket.take():
            return
        drone.restart_key = key

        def avisar(cerrada):
            if cerrada:
                detalle = (f"Dron {machine}: se reinició y perdió la misión {cerrada['number']} y su geocerca; "
                           "quedó interrumpida. Vuelve a enviarla con el dron desarmado")
                if cerrada["armado"]:
                    detalle += " (está ARMADO sin geocerca: aterrízalo)"
                self.broadcast_event({"tipo": "error", "machine": machine, "detalle": detalle,
                                      "mission_number": cerrada["number"]})
        escritor_global.encolar(misiones_bm.revisar_reinicio, machine, dict(estado), al_terminar=avisar)

    def save_mission_event(self, machine: str, message: dict):
        """Guarda el evento de misión en segundo plano. El reenvío a los paneles no espera esto."""
        #La foto se toma AHORA (es solo copiar la referencia al último frame en memoria); guardarla
        #en disco y en Mongo lo hace el escritor
        foto = alert_photo(machine) if message.get("evento") == "alerta" else None
        if foto and not escritor_global.cabe(len(foto)):
            foto = None             # la cola ya retiene demasiadas fotos: la alerta se guarda sin foto

        def avisar(alerta):
            if alerta:
                self.broadcast_event({"tipo": "alerta_registrada", "machine": machine,
                                      "number": alerta["number"], "mission_number": alerta["mission_number"],
                                      "profundidad_m": alerta.get("profundidad_m"), "foto": bool(alerta.get("foto"))})
        escritor_global.encolar(misiones_bm.registrar_evento, machine, dict(message), foto,
                                al_terminar=avisar, peso=len(foto) if foto else 0)

    async def send_command(self, action: str, sender: str, machine: str | None = None,
                           fields: dict | None = None) -> int:
        """Reenvía un comando del panel. Devuelve a cuántos drones llegó.
        fields: campos ya validados por command_fields (modo, pid, mision, motor, us, paso, tabla_empuje)."""
        targets = [d for d in self.drones.values() if machine in (None, d.name) and action in d.actions]
        #"tipo" primero: el firmware busca la primera aparición de "tipo" (la misión trae otro dentro)
        command = self.command(action, sender, fields)
        results = await asyncio.gather(*(d.send(command) for d in targets))
        return sum(results)

    @staticmethod
    def command(action: str, sender: str, fields: dict | None = None) -> dict:
        #"tipo" primero: el firmware busca la primera aparición de "tipo" (la misión trae otro dentro)
        return {"tipo": "comando", "action": action, "from": sender, **(fields or {})}

    async def send_control(self, ejes: dict, sender: str, machine: str) -> bool:
        """Reenvía un paquete de palancas SOLO al dron indicado. True si llegó."""
        drone = self.drones.get(machine)
        if drone is None:
            return False
        return await drone.send({"tipo": "control", "action": "movimiento", "ejes": ejes, "from": sender})

    def status(self) -> list[dict]:
        return [
            {"machine": d.name, "version": (d.state or {}).get("version"),
             "telemetry_hz": d.rate_hz, "panels": len(self.panels),
             "acciones": sorted(d.actions), "max_mensaje": d.max_message, "descartados": d.dropped,
             "altitud_waypoint_m": list(d.altitude_range) if d.altitude_range else None,
             "distancia_max_m": d.max_distance}
            for d in self.drones.values()
        ]


manager = connection_manager()


def alert_photo(machine: str) -> bytes | None:
    """Último frame JPEG de la ESP32-CAM de ESE dron: la de su mismo nombre o la "<nombre>_cam".
    None si no está transmitiendo. Ya no se usa "la única cámara en línea": podía ser la de otro
    dron y la alerta quedaba con evidencia falsa (auditoría L2-05)."""
    from Routers_BM.camera_rt import channels   # import local: camera_rt no debe depender de este archivo
    for name in (machine, f"{machine}_cam"):
        channel = channels.get(name)
        if channel is not None and channel.source is not None and channel.last_frame:
            return channel.last_frame
    return None


async def reject(websocket: WebSocket, reason: str):
    """{"tipo": "error", "message": reason} y cierre 1008."""
    await ws_bm.reject(websocket, reason, "tipo")


async def receive_token(websocket: WebSocket) -> dict | None:
    """Verificación inicial: primer mensaje {"token": ...}. Devuelve el token decodificado o None."""
    first = await ws_bm.receive_token(websocket, "tipo")
    return None if first is None else first[0]


# ---------------------------------------------------------------------------
# Dron (ESP32-S3)
# ---------------------------------------------------------------------------
_candados_conexion: dict[str, asyncio.Lock] = {}


def candado_conexion(name: str) -> asyncio.Lock:
    """asyncio.Lock por nombre de máquina (se crea la primera vez; son pocos drones)."""
    candado = _candados_conexion.get(name)
    if candado is None:
        candado = _candados_conexion[name] = asyncio.Lock()
    return candado


@router.websocket("/machine")
async def drone_endpoint(websocket: WebSocket):
    await websocket.accept()
    token = await receive_token(websocket)
    if token is None:
        return
    name = token.get("name")
    if token.get("type") != "machine" or token.get("role") != "4" or not name:
        await reject(websocket, "Only machine tokens can send telemetry")
        return
    #El token dura 24 h: si la máquina se borró en ese tiempo, ya no puede transmitir
    if not await ws_bm.machine_exists_o_cache(name):
        await reject(websocket, "Machine not found")
        return

    drone = drone_conn(websocket, name)
    drone.token = token
    #Un candado por nombre (R4A-04): entre leer la conexión vigente y registrar la nueva hay un await
    #(consulta a Mongo); sin él, dos conexiones a la vez veían la misma "old", las dos recibían auth_ok y
    #una quedaba huérfana publicando telemetría y alertas
    async with candado_conexion(name):
        old = manager.drones.get(name)
        #L2-08: quien tenga el token no expulsa a un dron vivo. Si la conexión vigente recibió algo hace
        #menos de alive_s, se rechaza la nueva; si está callada (WiFi caído sin cierre), gana la nueva.
        #R3A-01: tampoco protege a una conexión cuyo token ya no vale (clave rotada o vencida): el dron
        #real, con la clave nueva, la reemplaza en el acto
        viejo_vigente = old is not None and old.is_alive() and await ws_bm.machine_token_vigente_o_cache(
            getattr(old, "token", {}) or {})
        if not viejo_vigente:
            manager.drones[name] = drone
    if viejo_vigente:
        manager.broadcast_event({"tipo": "error", "machine": name,
                                 "detalle": f"Dron {name}: se rechazó una segunda conexión (la actual sigue viva)"})
        await reject(websocket, "Already connected")
        return
    if old is not None:
        old.closed = True
        manager.broadcast_event({"tipo": "error", "machine": name,
                                 "detalle": f"Dron {name}: conexión reemplazada (la anterior no respondía)"})
        await old._close(4000, "Replaced by a new connection")
    await drone.send({"tipo": "auth_ok", "machine": name})

    async def recibir():
        try:
            while True:
                text = await websocket.receive_text()
                drone.last_rx = time.monotonic()
                if drone.closed:
                    break           # se reemplazó o se cortó mientras esperaba
                if len(text.encode("utf-8")) > max_message_bytes:
                    continue
                try:
                    message = ws_bm.loads_finite(text)     # NaN/Infinity -> None (L2-01)
                except ValueError:
                    continue
                #Se descarta en silencio lo que no tenga forma conocida: cortar la
                #telemetría por un mensaje raro sería peor
                if isinstance(message, dict) and message.get("tipo") in drone_types:
                    manager.from_drone(drone, message)
        except (WebSocketDisconnect, RuntimeError, KeyError):
            pass

    async def revocar():
        #Clave rotada, máquina borrada o token vencido (R3A-01): deja de ser el dron vigente ya
        drone.closed = True
        if manager.drones.get(name) is drone:
            del manager.drones[name]
            manager.broadcast_event({"tipo": "error", "machine": name,
                                     "detalle": f"Dron {name} desconectado (credencial revocada o vencida)"})
        await drone._close(status.WS_1008_POLICY_VIOLATION, "Unauthorized")

    try:
        await ws_bm.run_until_first_done(recibir(), ws_bm.vigilar_maquina(token, revocar))
    finally:
        #Solo limpia si sigue siendo la conexión vigente; una reconexión ya pudo reemplazarla
        if manager.drones.get(name) is drone:
            del manager.drones[name]
            manager.broadcast_event({"tipo": "error", "detalle": f"Dron {name} desconectado", "machine": name})


# ---------------------------------------------------------------------------
# Panel de control (navegador)
# ---------------------------------------------------------------------------
panel_roles = ("O5-1", "4")


async def panel_auth(websocket: WebSocket) -> dict | None:
    await websocket.send_json({"message": "WebSocket connection established"})
    await websocket.send_json({"message": "please send a password"})
    try:
        token, _ = await ws_bm.read_first_message(websocket)
        #decode_token (no verify_token): un token inválido llega como JWTError
        user = await security_bm.decode_token(token)
    except WebSocketDisconnect:
        return None
    #Antes un mensaje sin "token" lanzaba AttributeError fuera del except y tumbaba la conexion
    except (asyncio.TimeoutError, ValueError, KeyError, JWTError):
        user = None
    if user is not None and user.get("type", "user") == "user" and user.get("name"):
        #El rol del token puede ser viejo (dura 24 h): manda el de la base si es menor. rol_efectivo
        #devuelve None si el usuario ya no existe o si su token_version cambió (contraseña o rol
        #cambiados después de emitir el token, auditoría L1-06): eso es "Unauthorized".
        #Mongo caído (R7A-01): el panel se conecta igual con security_bm.rol_sin_base, para que el PARO
        #y las palancas lleguen; panel_watchdog lo vuelve a revisar en cuanto la base responda
        role, _ = await security_bm.rol_tolerante_async(user, permitir_sin_base=True)
        user = {**user, "role": role}
    reason = None
    if user is None or user.get("type", "user") != "user" or not user.get("name") or user.get("role") is None:
        reason = "Unauthorized"
    elif user.get("role") not in panel_roles:
        reason = "Role insuficiente"        # token vigente, pero el rol no alcanza para el panel
    if reason is not None:
        try:
            #El mensaje sigue siendo "Unauthorized" (lo que esperan el panel y las pruebas); el motivo
            #del cierre 1008 dice cuál de los dos casos fue
            await websocket.send_json({"message": "Unauthorized"})
            await websocket.close(code=status.WS_1008_POLICY_VIOLATION, reason=reason)
        except (WebSocketDisconnect, RuntimeError):
            pass
        return None
    await websocket.send_json({"message": "Password received"})
    return user


async def panel_control(panel: panel_conn, user: dict, info: dict):
    """Palancas a 10 Hz: se reenvían sin api_response. Solo se avisa si el paquete es inválido.
    Lo que pase de max_control_hz se descarta en silencio (antes de validar: tampoco genera avisos)."""
    if not panel.allow_control():
        return
    if time.monotonic() - panel.role_checked >= role_check_s:
        panel.role_checked = time.monotonic()
        #Con Mongo caído las palancas siguen (R7A-01): sirven para llevar el dron a un lugar seguro. Pero solo
        #con un rol que la base confirmó antes para ESE token_version (R8A-01): un JWT que la base nunca
        #confirmó o que se revocó por HTTP sirve para el PARO, no para mover el dron
        role, panel.rol_en_base = await security_bm.rol_tolerante_async(user, permitir_sin_base=True)
        if not panel.rol_en_base:
            role = security_bm.rol_sin_base(user, solo_confirmado=True)
        if role not in panel_roles:
            panel.push_event({"tipo": "control", "action": info.get("action"),
                              "api_response": {"message": "Role insuficiente"}})
            return
    elif not panel.rol_en_base and security_bm.rol_sin_base(user, solo_confirmado=True) not in panel_roles:
        #Solo memoria (sin Mongo): se revisa en cada paquete hasta que la base vuelva a confirmar el rol
        panel.push_event({"tipo": "control", "action": info.get("action"),
                          "api_response": {"message": "Role insuficiente"}})
        return
    action = info.get("action")
    machine = info.get("machine")
    try:
        if action != "movimiento":
            raise ValueError("Unknown action")
        if not isinstance(machine, str) or not machine:
            raise ValueError("machine is required")
        ejes = check_axes(info.get("ejes"))
    except ValueError as error:
        panel.push_event({"tipo": "control", "action": action, "api_response": {"message": str(error)}})
        return
    await manager.send_control(ejes, user.get("name"), machine)


async def panel_receiver(websocket: WebSocket, panel: panel_conn, user: dict):
    while True:
        text = await websocket.receive_text()
        if len(text.encode("utf-8")) > max_message_bytes:
            panel.push_event({"tipo": "comando", "action": None, "api_response": {"message": "Message too large"}})
            continue
        try:
            info = json.loads(text)
        except ValueError:
            continue    #un mensaje mal formado no tumba el panel
        if not isinstance(info, dict):
            continue
        if info.get("tipo") == "control":
            try:
                await panel_control(panel, user, info)
            except PyMongoError:
                panel.push_event({"tipo": "control", "action": info.get("action"),
                                  "api_response": {"message": db_down_message}})
            continue
        #"accion" se acepta como sinónimo de "action" (así lo escribe el contrato de la geocerca)
        action = info.get("action", info.get("accion"))
        answer = {"tipo": "comando", "action": action, "name": user.get("name"), "role": user.get("role")}
        try:
            message = await panel_command(user, info, action)
        except PyMongoError:
            #Nunca se cierra el /ws del panel por un error de la base (R7A-01)
            message = db_down_message
        answer["api_response"] = {"message": message}
        panel.push_event(answer)


async def panel_command(user: dict, info: dict, action) -> str:
    """Valida y reenvía un comando del panel. Devuelve el texto de api_response."""
    if action not in drone_actions:
        return "Unknown action"
    try:
        role, confirmed = await security_bm.rol_tolerante_async(user, permitir_sin_base=action in safety_actions)
    except PyMongoError:
        return db_down_message
    if not confirmed and action not in unconfirmed_safety_actions:
        #Sin base (R9A-04): regresar_casa, mantener_posicion y abortar_mision solo con un rol que la base confirmó
        #para ese token_version; el JWT nunca confirmado solo sirve para PARO, desarmar y aterrizar
        role = security_bm.rol_sin_base(user, solo_confirmado=True)
    if role not in panel_roles:
        return "Role insuficiente"
    machine = info.get("machine")
    #"machine" elige el dron; sin él solo las broadcast_actions van a todos
    if machine is None and action not in broadcast_actions \
            or machine is not None and (not isinstance(machine, str) or not machine):
        return "Falta machine"
    drone = manager.drones.get(machine) if machine is not None else None
    if drone is not None and action not in drone.actions:
        return f"El dron {machine} no admite {action}"
    try:
        fields = command_fields(info, action)
    except ValueError as error:
        return f"Invalid fields: {error}"
    sender = user.get("name")
    if action == "iniciar_mision":
        return await start_mission(drone, machine, sender, fields)
    if drone is not None:
        size = len(json.dumps(manager.command(action, sender, fields)).encode("utf-8"))
        if size > drone.max_message:
            return f"Invalid fields: command too large for {machine} ({size} B > {drone.max_message} B)"
    sent = await manager.send_command(action, sender, machine, fields)
    return f"Enviado a {sent} dron(es)" if sent else "Ningún dron conectado"


def check_drone_position(drone: drone_conn, home: dict):
    """Geocerca al despegar: telemetría de hace ≤ telemetry_max_age_s, con fix GPS y a no más de
    mapa_bm.geocerca_radio_m del home del plan. Lanza ValueError con el motivo."""
    if drone.last_telemetry_t is None or time.monotonic() - drone.last_telemetry_t > telemetry_max_age_s:
        raise ValueError(f"no recent telemetry from {drone.name} (needs one at most {telemetry_max_age_s:g} s old)")
    gps = drone_gps(drone)
    if gps is None:
        raise ValueError(f"{drone.name} has no GPS fix")
    distance = mapa_bm.distancia_m(home, gps)
    if distance > mapa_bm.geocerca_radio_m:
        raise ValueError(f"{drone.name} is {distance:.0f} m from the plan home (max {mapa_bm.geocerca_radio_m} m)")


def load_plan(number: int) -> tuple[dict, list[dict]]:
    """(home, waypoints) del plan guardado, revalidados con mapa_bm.validar_plan. Bloquea (pymongo):
    se llama con asyncio.to_thread. Lanza ValueError si no existe o no es válido."""
    plan = db.mission_plans.find_one({"number": number}, {"_id": 0, "home": 1, "coordinates_list": 1})
    if plan is None:
        raise ValueError(f"mission plan {number} not found")
    home, points = plan.get("home"), plan.get("coordinates_list")
    if not isinstance(home, dict) or not isinstance(points, list) or not all(isinstance(p, dict) for p in points):
        raise ValueError(f"mission plan {number} is damaged")
    home = {"latitude": home.get("latitude"), "longitude": home.get("longitude")}
    points = [{key: point[key] for key in ("latitude", "longitude", "altitude") if point.get(key) is not None}
              for point in points]
    errors = mapa_bm.validar_plan(home, points)
    if errors:
        more = f" (+{len(errors) - 1} more)" if len(errors) > 1 else ""
        raise ValueError(f"mission plan {number} is not valid: {errors[0]['mensaje']}{more}")
    return home, points


async def start_mission(drone: drone_conn | None, machine: str, sender: str, fields: dict) -> str:
    """iniciar_mision con geocerca (contrato "Geocerca en iniciar_mision", auditoría L2-02/03/12).

    1. Plan guardado (plan_number) revalidado; o modo banco {"demostracion": true} sin waypoints.
    2. Con plan: telemetría reciente con fix GPS dentro de la geocerca del home del plan.
    3. El comando completo cabe en lo que lee el dron (drone.max_message).
    4. Se registra la misión ANTES de mandarla y su número va en el comando (mission_number).
    """
    if drone is None:
        return "Ningún dron conectado"
    request = fields["mision"]
    mission = {"mission_number": 0, "tipo": request["tipo"]}
    try:
        if request.get("demostracion"):
            mission["demostracion"] = True
            mission.update(geocerca_m=mapa_bm.geocerca_radio_m, altura_max_m=mapa_bm.altura_max_m)
        else:
            home, points = await asyncio.to_thread(load_plan, request["plan_number"])
            check_altitudes(machine, points, drone.altitude_range)
            check_distances(machine, home, points, drone.max_distance, distance_reference(drone))
            check_drone_position(drone, home)
            mission.update(plan_number=request["plan_number"], home=home,
                           geocerca_m=mapa_bm.geocerca_radio_m, altura_max_m=mapa_bm.altura_max_m,
                           coordinates_list=points)
        #El tamaño se mide con el número de misión más largo que se espera (9 cifras)
        size = len(json.dumps(manager.command("iniciar_mision", sender,
                                              {"mision": {**mission, "mission_number": 999_999_999}})).encode("utf-8"))
        if size > drone.max_message:
            raise ValueError(f"mission too large for {machine} ({size} B > {drone.max_message} B): use fewer "
                             f"waypoints, or the drone must declare a bigger estado_dron.max_mensaje")
        record = await asyncio.to_thread(misiones_bm.crear_mision, machine, mission, sender)
    except ValueError as error:
        return f"Invalid fields: {error}"
    except PyMongoError:
        return "Base de datos no disponible"
    mission["mission_number"] = record["number"]
    sent = await manager.send_command("iniciar_mision", sender, machine, {"mision": mission})
    if not sent:
        try:
            await asyncio.to_thread(misiones_bm.marcar_no_entregada, record["number"])
        except PyMongoError:
            pass
        return "Ningún dron conectado"
    return f"Enviado a {sent} dron(es)"


async def panel_watchdog(websocket: WebSocket, panel: panel_conn, user: dict):
    """Cada panel_watch_s vuelve a leer el rol en la base, aunque el panel solo mire (sin mandar nada).
    Token revocado (token_version cambiada) o usuario borrado -> {"message": "Unauthorized"} y cierre
    1008 "Unauthorized"; rol que ya no alcanza -> {"message": "Role insuficiente"} y cierre 1008
    "Role insuficiente". Así deja de recibir la telemetría que ya no le toca ver. Con Mongo caído decide con
    la caché de security_bm (rol_sin_base, R9A-03)."""
    while True:
        await asyncio.sleep(panel_watch_s)
        try:
            role = await security_bm.rol_efectivo_async(user)
        except PyMongoError:
            #Mongo caído: no se expulsa a nadie por la caída, pero sí si lo último que supo la API es que ese token
            #se revocó (rol bajado, contraseña cambiada o usuario borrado por HTTP, R9A-03). Un JWT que la base
            #nunca leyó sigue con su rol: con la base caída no hay cómo saber más y el PARO debe poder llegar
            role = security_bm.rol_sin_base(user)
        if role in panel_roles:
            continue
        reason = "Unauthorized" if role is None else "Role insuficiente"
        panel.push_event({"message": reason})
        await asyncio.sleep(0.2)            # deja que sender() lo entregue antes de cerrar
        try:
            await asyncio.wait_for(websocket.close(code=status.WS_1008_POLICY_VIOLATION, reason=reason),
                                   send_timeout_s)
        except Exception:       # noqa: S110 - el panel ya se fue: no hay a quién avisar
            pass
        return


#"" bajo prefix="/ws" -> la ruta final es exactamente /ws (sin barra final)
@router.websocket("")
async def panel_endpoint(websocket: WebSocket):
    await websocket.accept()
    user = await panel_auth(websocket)
    if user is None:
        return
    panel = panel_conn(websocket, user.get("name"))
    manager.add_panel(panel)
    try:
        await ws_bm.run_until_first_done(panel.sender(), panel_receiver(websocket, panel, user),
                                         panel_watchdog(websocket, panel, user))
    finally:
        manager.remove_panel(panel)


@router.get("/drones")
async def drones_status(token: dict = Depends(security_bm.verify_role_Depends_4)):
    return manager.status()
