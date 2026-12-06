"""
Video de la ESP32-CAM por WebSocket (ejemplo enbedded/Examples/Camara_12fps).

Protocolo
---------
Camara  ->  ws://<api>/camera_rt/ws/machine
    1. Primer mensaje (texto):  {"token": "<token de /machine_rt/token_machine>"}
    2. Cada frame: mensaje BINARIO con el JPEG tal cual sale de fb->buf / fb->len.
    3. Opcional (texto): el JSON de esp32cam_status_json(); se reenvia a los visores.
    La API le puede mandar comandos (texto) que vienen del panel:
        {"type": "set", "name": "quality", "value": 20, "from": "superbaay"}
        {"type": "flash", "value": 0..255, "from": "superbaay"}

Panel   ->  ws://<api>/camera_rt/ws/view
    1. Primer mensaje (texto):  {"token": "<token de /token>", "machine": "kanan_01"}
    2. Recibe frames BINARIOS (JPEG) y eventos de texto:
        {"type": "stats", "fps": 12.0, "kbps": 640, "dropped": 0}
        {"type": "status", ...}        estado que mando la camara
        {"type": "camera_online"} / {"type": "camera_offline"}
    3. Puede mandar comandos: {"set": "quality", "value": 20} o {"flash": 128}

Si el primer mensaje no llega en auth_timeout_s segundos o el token no sirve,
se cierra con 1008 (policy violation) sin aceptar nada mas.

Lo comun con el WebSocket del dron/panel (token inicial, reject, machine_exists,
cola de un solo escritor) vive en Library/ws_bm.py.
"""
import asyncio
import json
import time
from fastapi import APIRouter, WebSocket, WebSocketDisconnect, HTTPException, Depends, status
from fastapi.responses import Response
from pymongo.errors import PyMongoError
from Library import security_bm
from Library import ws_bm

router = APIRouter(
    prefix="/camera_rt",
    tags=["Camera RT"]
)

fps_target = 12                     # FPS_OBJETIVO del ejemplo
fps_ceiling = fps_target + 3        # tolera el "recupero" de plazos absolutos del firmware
auth_timeout_s = ws_bm.auth_timeout_s
max_frame_bytes = 256 * 1024        # TAM_COPIA_MAX del ejemplo; un UXGA q12 ronda 55 KB
jpeg_soi = b"\xff\xd8"              # todo JPEG empieza con Start Of Image

#Ajustes que acepta esp32cam_set() (esp32cam.h) + framesize, con el rango de valores de
#esp32-camera (sensor.h); cualquier otro nombre o un valor fuera de rango se rechaza aqui (auditoría L3-17)
camera_settings = {
    "framesize": (0, 30), "quality": (0, 63), "brightness": (-3, 3), "contrast": (-3, 3),
    "saturation": (-4, 4), "sharpness": (-3, 3), "denoise": (0, 8), "special_effect": (0, 6),
    "wb_mode": (0, 4), "awb": (0, 1), "awb_gain": (0, 1), "aec": (0, 1), "aec2": (0, 1),
    "ae_level": (-2, 2), "aec_value": (0, 1200), "agc": (0, 1), "agc_gain": (0, 30),
    "gainceiling": (0, 6), "bpc": (0, 1), "wpc": (0, 1), "raw_gma": (0, 1), "lenc": (0, 1),
    "hmirror": (0, 1), "vflip": (0, 1), "dcw": (0, 1), "colorbar": (0, 1),
}
max_status_bytes = 4096             # el JSON de esp32cam_status_json() ronda 600 B
viewer_roles = ("4", "O5-1")
role_check_s = 10                   # cada cuanto se vuelve a leer el rol de un visor abierto
#Cubeta de fichas por visor: rafaga de 10 comandos y luego 5 por segundo
command_burst = 10
command_rate_s = 5.0


class viewer_conn(ws_bm.single_writer):
    """Un visor. Un solo escritor por socket: todo lo que se le manda pasa por sender()."""
    max_events = 50                         # un visor colgado no acumula memoria sin limite

    def __init__(self, websocket: WebSocket, name: str, token: dict | None = None):
        super().__init__(websocket, name)
        self.frame: bytes | None = None     # solo el MAS RECIENTE: si el visor va lento, se saltan frames
        self.token = token or {}
        self.tokens = float(command_burst)
        self.tokens_t = time.monotonic()

    def allow_command(self) -> bool:
        now = time.monotonic()
        self.tokens = min(float(command_burst), self.tokens + (now - self.tokens_t) * command_rate_s)
        self.tokens_t = now
        if self.tokens < 1:
            return False
        self.tokens -= 1
        return True

    def push_frame(self, frame: bytes):
        self.frame = frame
        self.wakeup.set()

    async def flush(self, events: list[dict]):
        await super().flush(events)
        frame, self.frame = self.frame, None
        if frame is not None:
            await self.websocket.send_bytes(frame)


class camera_channel:
    """Una camara (por nombre de maquina) y quienes la estan viendo."""

    def __init__(self, name: str):
        self.name = name
        self.source: WebSocket | None = None
        self.source_lock = asyncio.Lock()   # varios visores pueden mandar comandos a la vez
        self.viewers: set[viewer_conn] = set()
        self.last_frame: bytes | None = None
        self.last_status: dict | None = None
        self.window_start = time.monotonic()
        self.window_frames = 0
        self.window_bytes = 0
        self.window_dropped = 0

    def broadcast_event(self, event: dict):
        for viewer in self.viewers:
            viewer.push_event(event)

    def accept_frame(self, frame: bytes) -> bool:
        """Cuenta el frame, aplica el tope de fps y cada segundo publica estadisticas."""
        now = time.monotonic()
        elapsed = now - self.window_start
        if elapsed >= 1.0:
            self.broadcast_event({
                "type": "stats",
                "fps": round(self.window_frames / elapsed, 1),
                "kbps": round(self.window_bytes / elapsed / 1024),
                "dropped": self.window_dropped,
            })
            self.window_start, self.window_frames, self.window_bytes, self.window_dropped = now, 0, 0, 0
        if self.window_frames >= fps_ceiling:
            self.window_dropped += 1
            return False
        self.window_frames += 1
        self.window_bytes += len(frame)
        return True

    def broadcast_frame(self, frame: bytes):
        self.last_frame = frame
        for viewer in self.viewers:
            viewer.push_frame(frame)

    async def send_to_source(self, command: dict) -> bool:
        if self.source is None:
            return False
        async with self.source_lock:
            try:
                await self.source.send_text(json.dumps(command))
                return True
            except (WebSocketDisconnect, RuntimeError):
                return False


channels: dict[str, camera_channel] = {}


def get_channel(name: str) -> camera_channel:
    if name not in channels:
        channels[name] = camera_channel(name)
    return channels[name]


async def receive_first_message(websocket: WebSocket) -> tuple[dict, dict] | None:
    """Verificacion inicial: primer mensaje con el token. Devuelve (token decodificado, mensaje) o None."""
    return await ws_bm.receive_token(websocket, "type")


async def reject(websocket: WebSocket, reason: str):
    """{"type": "error", "message": reason} y cierre 1008."""
    await ws_bm.reject(websocket, reason, "type")


# ---------------------------------------------------------------------------
# Camara (ESP32-CAM)
# ---------------------------------------------------------------------------
@router.websocket("/ws/machine")
async def camera_source(websocket: WebSocket):
    await websocket.accept()
    first = await receive_first_message(websocket)
    if first is None:
        return
    token, _ = first
    name = token.get("name")
    if token.get("type") != "machine" or token.get("role") != "4" or not name:
        await reject(websocket, "Only machine tokens can stream")
        return
    #El token dura 24 h: si la maquina se borro en ese tiempo, ya no puede transmitir
    if not await ws_bm.machine_exists_o_cache(name):
        await reject(websocket, "Machine not found")
        return

    channel = get_channel(name)
    #Si la camara se reconecta (WiFi caido) antes de que se detecte el corte, gana la conexion nueva
    old_source = channel.source
    channel.source = websocket
    #Un frame de la conexión anterior (quizá revocada) no sirve de evidencia de esta (R4A-09)
    channel.last_frame = None
    channel.last_status = None      # el estado de la anterior tampoco se muestra a visores nuevos (R6A-05)
    if old_source is not None:
        try:
            await old_source.close(code=4000, reason="Replaced by a new connection")
        except RuntimeError:
            pass
    await websocket.send_text(json.dumps({
        "type": "auth_ok", "machine": name, "fps": fps_target, "max_frame_bytes": max_frame_bytes,
    }))
    channel.broadcast_event({"type": "camera_online"})

    async def recibir():
        try:
            while True:
                message = await websocket.receive()
                if message["type"] == "websocket.disconnect":
                    break
                #Una fuente ya reemplazada no escribe last_frame ni estado (R5A-08): su frame sería la foto de
                #la próxima alerta. Se corta
                if channel.source is not websocket:
                    break
                frame = message.get("bytes")
                if frame is not None:
                    #Se descarta en silencio: cortar el stream por un frame raro seria peor
                    if len(frame) > max_frame_bytes or not frame.startswith(jpeg_soi):
                        channel.window_dropped += 1
                        continue
                    if channel.accept_frame(frame):
                        channel.broadcast_frame(frame)
                    continue
                text = message.get("text")
                #Un estado enorme se guardaria y se reenviaria a cada visor: se descarta
                if text and len(text) <= max_status_bytes:
                    try:
                        #NaN/Infinity -> None (R7A-16): un NaN guardado en last_status rompía el auth_ok de
                        #cada visor nuevo (JSON.parse del navegador no lo acepta, patrón L2-01)
                        camera_status = ws_bm.loads_finite(text)
                    except ValueError:
                        continue
                    if isinstance(camera_status, dict):
                        channel.last_status = camera_status
                        #"type" al final: el estado de la camara no puede hacerse pasar por otro evento
                        channel.broadcast_event({**camera_status, "type": "status"})
        except (WebSocketDisconnect, RuntimeError):
            pass

    async def revocar():
        #Clave rotada, maquina borrada o token vencido (R3A-01): la camara con la credencial vieja se corta
        if channel.source is websocket:
            channel.source = None
            channel.last_frame = None
            channel.last_status = None
            channel.broadcast_event({"type": "camera_offline"})
        await reject(websocket, "Unauthorized")

    try:
        await ws_bm.run_until_first_done(recibir(), ws_bm.vigilar_maquina(token, revocar))
    finally:
        #Solo limpia si sigue siendo la fuente; una reconexion ya pudo haberla reemplazado
        if channel.source is websocket:
            channel.source = None
            channel.last_frame = None
            channel.last_status = None
            channel.broadcast_event({"type": "camera_offline"})


# ---------------------------------------------------------------------------
# Visores (panel de control)
# ---------------------------------------------------------------------------
def build_command(message: dict) -> dict | None:
    """Traduce lo que manda el panel a un comando valido para la camara, o None si no lo es."""
    value = message.get("value") if "set" in message else message.get("flash")
    if not isinstance(value, int) or isinstance(value, bool):
        return None
    if "set" in message:
        rango = camera_settings.get(message["set"]) if isinstance(message["set"], str) else None
        if rango is None or not rango[0] <= value <= rango[1]:
            return None
        return {"type": "set", "name": message["set"], "value": value}
    if "flash" in message and 0 <= value <= 255:
        return {"type": "flash", "value": value}
    return None


async def viewer_role_ok(viewer: viewer_conn, permitir_sin_base: bool = False) -> bool:
    """Rol vigente en la base (el del token puede ser viejo): bajar de rol o borrar a un usuario
    corta su visor, igual que el /ws del panel (auditoría L1-07 / L3-05). Con Mongo caído lanza
    PyMongoError, salvo con permitir_sin_base (security_bm.rol_sin_base, R7A-01)."""
    role, _ = await security_bm.rol_tolerante_async(viewer.token, permitir_sin_base)
    return role in viewer_roles


async def viewer_role_watch(websocket: WebSocket, viewer: viewer_conn):
    """Vuelve a leer el rol cada role_check_s; si ya no alcanza, avisa y cierra el visor.
    Mongo caído no cierra el visor por la caída (R7A-01), pero sí si la caché ya sabe que ese token se revocó
    (rol bajado, contraseña cambiada o usuario borrado por HTTP justo antes, R9A-03): security_bm.rol_sin_base."""
    while True:
        await asyncio.sleep(role_check_s)
        try:
            ok = await viewer_role_ok(viewer)
        except PyMongoError:
            ok = security_bm.rol_sin_base(viewer.token) in viewer_roles
        if not ok:
            await reject(websocket, "Role insuficiente")
            return


async def viewer_receiver(websocket: WebSocket, channel: camera_channel, viewer: viewer_conn):
    while True:
        message = await websocket.receive()
        if message["type"] == "websocket.disconnect":
            return
        try:
            data = json.loads(message.get("text") or "")
        except ValueError:
            continue
        if not viewer.allow_command():
            viewer.push_event({"type": "error", "message": "Too many commands"})
            continue
        command = build_command(data) if isinstance(data, dict) else None
        if command is None:
            viewer.push_event({"type": "error", "message": "Invalid command"})
            continue
        #Antes de mover la camara: el rol sigue vigente. Mover la cámara no es una acción de seguridad:
        #con Mongo caído se responde el error sin cerrar el visor (R7A-01)
        try:
            ok = await viewer_role_ok(viewer)
        except PyMongoError:
            viewer.push_event({"type": "error", "message": "Base de datos no disponible"})
            continue
        if not ok:
            await reject(websocket, "Role insuficiente")
            return
        command["from"] = viewer.name
        if not await channel.send_to_source(command):
            viewer.push_event({"type": "error", "message": "Camera offline"})


async def machine_known(machine: str) -> bool:
    """La máquina está registrada. Con Mongo caído vale la que tenga la cámara conectada ahora (su token
    se validó contra la base al conectarse)."""
    try:
        return await asyncio.to_thread(ws_bm.machine_exists, machine)
    except PyMongoError:
        channel = channels.get(machine)
        return channel is not None and channel.source is not None


@router.websocket("/ws/view")
async def camera_viewer(websocket: WebSocket):
    await websocket.accept()
    first = await receive_first_message(websocket)
    if first is None:
        return
    token, message = first
    #Mismos permisos que el /ws del panel: personas con rol 4 u O5-1, con el rol leido en la base.
    #Mongo caído (R7A-01): el video sigue con el rol confirmado antes o el del JWT (rol_sin_base)
    if token.get("type") != "user" or \
            (await security_bm.rol_tolerante_async(token, permitir_sin_base=True))[0] not in viewer_roles:
        await reject(websocket, "Role insuficiente")
        return
    machine = message.get("machine")
    if not isinstance(machine, str) or not await machine_known(machine):
        await reject(websocket, "Machine not found")
        return

    channel = get_channel(machine)
    viewer = viewer_conn(websocket, token.get("name"), token)
    auth_ok = {"type": "auth_ok", "machine": machine, "online": channel.source is not None,
               "fps": fps_target, "status": channel.last_status}
    #JSON estándar siempre (R7A-16): si el estado no se puede serializar sin NaN, va sin estado
    await websocket.send_text(ws_bm.dumps_strict(auth_ok) or ws_bm.dumps_strict({**auth_ok, "status": None}))
    channel.viewers.add(viewer)
    #El ultimo frame conocido: el visor ve imagen al instante y no espera al siguiente
    if channel.last_frame is not None and channel.source is not None:
        viewer.push_frame(channel.last_frame)

    try:
        #Cuando una de las dos termina (desconexion o error al enviar) se cancela la otra
        await ws_bm.run_until_first_done(viewer.sender(), viewer_receiver(websocket, channel, viewer),
                                         viewer_role_watch(websocket, viewer))
    finally:
        channel.viewers.discard(viewer)


# ---------------------------------------------------------------------------
# HTTP: estado y foto fija
# ---------------------------------------------------------------------------
@router.get("/status")
async def camera_status(token: dict = Depends(security_bm.verify_role_Depends_4)):
    return [
        {"machine": c.name, "online": c.source is not None, "viewers": len(c.viewers),
         "last_frame_bytes": len(c.last_frame) if c.last_frame else 0}
        for c in channels.values()
    ]


@router.get("/snapshot")
async def camera_snapshot(machine: str, token: dict = Depends(security_bm.verify_role_Depends_4)):
    channel = channels.get(machine)
    if channel is None or channel.source is None or channel.last_frame is None:
        raise HTTPException(status.HTTP_404_NOT_FOUND, detail="No frame available")
    return Response(content=channel.last_frame, media_type="image/jpeg")
