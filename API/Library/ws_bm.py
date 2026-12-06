"""
Piezas comunes de los tres WebSockets de la API:

    /ws                    panel de control      (Routers_BM/drone_ws_rt.py)
    /ws/machine            dron ESP32-S3         (Routers_BM/drone_ws_rt.py)
    /camera_rt/ws/machine  ESP32-CAM             (Routers_BM/camera_rt.py)
    /camera_rt/ws/view     visor de la camara    (Routers_BM/camera_rt.py)

Los protocolos NO cambian por estar aqui: cada router sigue mandando sus mismos
JSON. La unica diferencia entre ellos es la clave del tipo de mensaje: el dron y
el panel usan "tipo" y la camara "type", por eso reject() la recibe como parametro.
"""
import asyncio
import json
import math
import threading
import time
from fastapi import WebSocket, WebSocketDisconnect, HTTPException, status
from pymongo.errors import PyMongoError
from Library import security_bm
from Library.db_bm import db

auth_timeout_s = 5      # segundos para mandar el primer mensaje con el token


def machine_exists(name: str) -> bool:
    """El token de maquina dura 24 h: comprueba que la maquina siga registrada."""
    return db.machine_rt.user.find_one({"name": name}, {"_id": 1}) is not None


machine_watch_s = 5.0   # cada cuánto se revisa el token de un dron o cámara conectados (R3A-01)


def token_vencido(token: dict) -> bool:
    """El "exp" del token ya pasó. Un WebSocket se autentica una vez: sin esto, un socket abierto con
    un token de 24 h seguía sirviendo días después (auditoría R3A-05)."""
    exp = token.get("exp")
    return isinstance(exp, (int, float)) and exp <= time.time()


def machine_token_vigente(token: dict) -> bool:
    """Token de máquina sin vencer y con la token_version de la base. Bloquea (pymongo)."""
    return not token_vencido(token) and machine_token_current(token)


async def vigilar_maquina(token: dict, al_revocar) -> None:
    """Cada machine_watch_s revisa que el token del dron/cámara conectado siga vigente. Rotar la clave
    (update_machine_password), borrar la máquina o que venza el token cierra la conexión: antes el
    socket abierto con la clave filtrada seguía recibiendo comandos y bloqueaba al dron real con
    "Already connected" (auditoría R3A-01). al_revocar: corrutina sin argumentos que cierra."""
    while True:
        await asyncio.sleep(machine_watch_s)
        try:
            vigente = await asyncio.to_thread(machine_token_vigente, token)
        except PyMongoError:
            #Mongo caído: no se corta a nadie por la caída, pero sí si la caché ya sabe que la clave se rotó, que la
            #máquina se borró o renombró, o que el token venció (R9A-03)
            vigente = machine_token_sin_base(token)
        if not vigente:
            await al_revocar()
            return


def machine_token_current(token: dict) -> bool:
    """El token de maquina sigue vigente: la maquina existe y su token_version es la del token ("tv").
    PATCH /machine_rt/update_machine_password sube token_version (auditoria L1-08): los tokens emitidos
    con la clave vieja dejan de servir en /ws/machine y en la camara. Sin el campo (maquinas y tokens
    de antes) cuenta como 0. Bloquea (pymongo): se llama con asyncio.to_thread."""
    desde = generacion_maquinas()
    guardada = db.machine_rt.user.find_one({"name": token.get("name")}, {"token_version": 1})
    recordar_maquina(token.get("name"), guardada, desde)
    return guardada is not None and (token.get("tv") or 0) == (guardada.get("token_version") or 0)


#Mongo caído (R7A-01): un dron o cámara que se reconecta (un corte de WiFi) durante la caída se acepta si lo
#último que dijo la base de esa máquina coincide con su token, o si la base nunca se leyó para ella (la firma
#y la fecha del JWT ya se validaron). Sin esto el PARO no llegaba al dron que se reconectó con la base caída.
#R8A-01: rotar la clave, renombrar o borrar la máquina por HTTP también escribe aquí lo que se guardó, así el
#token anterior no entra si la base cae justo después. La generación evita que una lectura que empezó antes
#de ese cambio lo pise con el dato viejo. Entrada: (token_version o None si no existe, generación).
maquinas_confirmadas: dict[str, tuple[int | None, int]] = {}
max_maquinas_confirmadas = 2000
candado_maquinas = threading.Lock()
_generacion_maquinas = 0


def generacion_maquinas() -> int:
    with candado_maquinas:
        return _generacion_maquinas


def recordar_maquina(nombre, guardada: dict | None, desde: int | None = None):
    global _generacion_maquinas
    if not isinstance(nombre, str):
        return
    version = None if guardada is None else (guardada.get("token_version") or 0)
    with candado_maquinas:
        previa = maquinas_confirmadas.get(nombre)
        if desde is not None and previa is not None and previa[1] > desde:
            return
        _generacion_maquinas += 1
        maquinas_confirmadas.pop(nombre, None)
        maquinas_confirmadas[nombre] = (version, _generacion_maquinas)
        while len(maquinas_confirmadas) > max_maquinas_confirmadas:
            maquinas_confirmadas.pop(next(iter(maquinas_confirmadas)))


def _version_confirmada(nombre) -> tuple[bool, int | None]:
    """(hay dato de la base, token_version o None si la base dijo que no existe)."""
    with candado_maquinas:
        entrada = maquinas_confirmadas.get(nombre)
    return (False, None) if entrada is None else (True, entrada[0])


async def machine_exists_o_cache(name: str) -> bool:
    """machine_exists; con Mongo caído, la máquina cuenta como registrada salvo que la base ya haya dicho
    que no existe (R7A-01)."""
    try:
        return await asyncio.to_thread(machine_exists, name)
    except PyMongoError:
        conocida, version = _version_confirmada(name)
        return not conocida or version is not None


async def machine_token_vigente_o_cache(token: dict) -> bool:
    try:
        return await asyncio.to_thread(machine_token_vigente, token)
    except PyMongoError:
        return machine_token_sin_base(token)


def machine_token_sin_base(token: dict) -> bool:
    """Decisión sin Mongo para un token de máquina con firma y fecha ya validadas."""
    if token_vencido(token):
        return False
    conocida, version = _version_confirmada(token.get("name"))
    if not conocida:
        return True
    return version is not None and (token.get("tv") or 0) == version


async def reject(websocket: WebSocket, reason: str, clave_tipo: str):
    """Avisa {clave_tipo: "error", "message": reason} y cierra con 1008 (policy violation)."""
    try:
        await websocket.send_text(json.dumps({clave_tipo: "error", "message": reason}))
        await websocket.close(code=status.WS_1008_POLICY_VIOLATION, reason=reason)
    except (WebSocketDisconnect, RuntimeError):
        pass


async def read_first_message(websocket: WebSocket) -> tuple[str, dict]:
    """Espera el primer mensaje {"token": "...", ...}. Devuelve (token sin decodificar, mensaje).

    No captura nada; quien llama decide que hacer con cada error:
        WebSocketDisconnect   el cliente se fue
        asyncio.TimeoutError  no mando nada en auth_timeout_s
        ValueError            no era JSON, no era un objeto o faltaba el token
        KeyError              mando binario en vez de texto
    """
    first = await asyncio.wait_for(websocket.receive_json(), auth_timeout_s)
    if not isinstance(first, dict):
        raise ValueError("first message must be a JSON object")
    token = first.get("token")
    if not isinstance(token, str):
        raise ValueError("missing token")
    return token, first


async def receive_token(websocket: WebSocket, clave_tipo: str) -> tuple[dict, dict] | None:
    """Verificacion inicial de dron y camara. Devuelve (token decodificado, primer mensaje) o None.

    Si falla, ya rechazo la conexion con "Unauthorized" (salvo si el cliente se desconecto).
    """
    try:
        token, first = await read_first_message(websocket)
        decoded = await security_bm.verify_token(token)
    except WebSocketDisconnect:
        return None
    #HTTPException: token invalido o vencido; el resto, ver read_first_message
    except (asyncio.TimeoutError, ValueError, KeyError, HTTPException):
        await reject(websocket, "Unauthorized", clave_tipo)
        return None
    #Token de maquina con token_version vieja (clave rotada): fuera. Mongo caido: se decide con lo último
    #que dijo la base (machine_token_sin_base, R7A-01) en vez de cerrar con 1013; vigilar_maquina lo vuelve
    #a revisar cuando la base responda
    if decoded.get("type") == "machine":
        try:
            vigente = await asyncio.to_thread(machine_token_current, decoded)
        except PyMongoError:
            vigente = machine_token_sin_base(decoded)
        if not vigente:
            await reject(websocket, "Unauthorized", clave_tipo)
            return None
    return decoded, first


def dumps_strict(message) -> str | None:
    """JSON estándar (sin NaN ni Infinity, que JSON.parse del navegador no acepta). None si no se puede.

    Auditoría L2-01: json.dumps manda el literal NaN por defecto y el panel tiraba el mensaje entero.
    """
    try:
        return json.dumps(message, allow_nan=False)
    except (ValueError, TypeError):
        return None


def _finite_float(text: str):
    value = float(text)
    return value if math.isfinite(value) else None


def loads_finite(text: str):
    """json.loads que cambia NaN, Infinity, -Infinity y floats desbordados (1e400) por None.

    Lo usa todo lo que llega de un dron: un NaN guardado en Mongo haría fallar (500) cada GET
    que lo devuelva, porque Starlette serializa con allow_nan=False (auditoría L2-01).
    Lanza ValueError si el texto no es JSON.
    """
    return json.loads(text, parse_constant=lambda _constant: None, parse_float=_finite_float)


class single_writer:
    """Un cliente con un solo escritor por socket: todo lo que se le manda pasa por sender().

    Los eventos se entregan todos, hasta max_events pendientes (un cliente colgado no
    acumula memoria sin limite). Cada subclase define flush() para mandar ademas su
    dato "solo el mas reciente" (telemetria en el panel, frame en el visor).
    """
    max_events = 100

    def __init__(self, websocket: WebSocket, name: str):
        self.websocket = websocket
        self.name = name
        self.events: list[dict] = []
        self.wakeup = asyncio.Event()
        self.dropped = 0        # eventos que no se pudieron serializar como JSON estándar

    def push_event(self, event: dict):
        if len(self.events) < self.max_events:
            self.events.append(event)
        self.wakeup.set()

    async def flush(self, events: list[dict]):
        for event in events:
            text = dumps_strict(event)
            if text is None:
                self.dropped += 1
                continue
            await self.websocket.send_text(text)

    async def sender(self):
        while True:
            await self.wakeup.wait()
            self.wakeup.clear()
            events, self.events = self.events, []
            await self.flush(events)


async def run_until_first_done(*coros):
    """Corre las corrutinas (sender + receiver) hasta que una termine y cancela el resto."""
    tasks = {asyncio.create_task(coro) for coro in coros}
    try:
        #Cuando una termina (el cliente cerro o recargo la pestaña) se cancela la otra
        done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
        for task in done:
            task.exception()    # marca la excepcion como vista; la desconexion es el fin normal
    finally:
        for task in tasks:
            task.cancel()
