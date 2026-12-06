import asyncio
import logging
import secrets
import time
from contextlib import asynccontextmanager
from fastapi import FastAPI,HTTPException,status,Depends,Request,WebSocket
from fastapi.responses import JSONResponse
from jose import JWTError
from pymongo.errors import ConnectionFailure, DuplicateKeyError, PyMongoError
from fastapi.security import OAuth2PasswordRequestForm
from  fastapi.middleware.cors import CORSMiddleware
from Library import base_model_bm
from Library import def_bm
from Library import security_bm
from datetime import datetime,timezone
from Library.base_model_bm import db
from Routers_BM.user_rt import user
from Routers_BM import user_rt
from Routers_BM.machine_rt import router as machine_rt
from Routers_BM.engineer_log_rt import engineer
from Routers_BM.machine_telemetry_rt import router as machine_telemetry_rt
from Routers_BM.camera_rt import router as camera_rt
from Routers_BM import drone_ws_rt as drone_ws
from Routers_BM.ota_rt import router as ota_rt
from Routers_BM.mission_rt import router as mission_rt
from pathlib import Path
from types import SimpleNamespace
from Routers_BM import mapa_rt
from Routers_BM.mission_plan_rt import router as mission_plan_rt
from Library import db_bm
from Library import notificaciones_bm
from Library.escritor_bm import escritor_global, preparar_coleccion_telemetria


#lifespan: lo que corre una vez al arrancar la API (antes del yield) y al apagarla (después).
#Al arrancar: índices únicos, colección de telemetría y el escritor de fondo que guarda en Mongo
#lo que llega por los WebSockets. Al apagar: guarda lo que quedó pendiente en la cola.
log = logging.getLogger("samati.api")
reintento_base_s = 15


#Hora de arranque de ESTE proceso: un aviso "enviando" de antes quedó a medias (R7A-10)
arranque_api = datetime.now(timezone.utc)


def preparar_base():
    db_bm.crear_indices()
    preparar_coleccion_telemetria()
    try:
        notificaciones_bm.retomar_al_arrancar(arranque_api)
    except ConnectionFailure:
        raise
    except PyMongoError:
        #Una escritura rechazada no impide arrancar: esas alertas siguen con su reenvío manual
        log.exception("No se pudieron retomar los avisos a medio enviar")


async def preparar_base_cuando_vuelva():
    #Si Mongo estaba apagado al arrancar, la API arranca igual (responde 503 en lo que usa la base)
    #y aquí se reintenta hasta que vuelva, para crear los índices y la colección de telemetría.
    while True:
        await asyncio.sleep(reintento_base_s)
        try:
            await asyncio.to_thread(preparar_base)
            log.warning("MongoDB volvió: índices y telemetría listos")
            return
        except ConnectionFailure:
            pass


@asynccontextmanager
async def lifespan(app: FastAPI):
    pendiente = None
    try:
        await asyncio.to_thread(preparar_base)
    except ConnectionFailure as error:
        #Antes esto tumbaba el arranque: sin Mongo la API ni siquiera abría el puerto 8001
        log.error("MongoDB no responde al arrancar (%s). La API arranca y responde 503 hasta que vuelva.",
                  type(error).__name__)
        pendiente = asyncio.create_task(preparar_base_cuando_vuelva())
    escritor_global.iniciar()
    yield
    if pendiente is not None:
        pendiente.cancel()
    await escritor_global.detener()


app = FastAPI(lifespan=lifespan)


#Mongo caído (servicio MongoDB detenido, disco con errores...): en lugar de un 500 con ~150 líneas de
#traceback por petición, un 503 corto que el panel y el dron entienden como "reintenta más tarde".
#ConnectionFailure cubre ServerSelectionTimeoutError, AutoReconnect y NetworkTimeout.
ultimo_aviso_mongo = 0.0


@app.exception_handler(ConnectionFailure)
async def mongo_no_disponible(conexion: Request | WebSocket, error: ConnectionFailure):
    global ultimo_aviso_mongo
    if time.monotonic() - ultimo_aviso_mongo > 60:     # una línea por minuto, no una por petición
        ultimo_aviso_mongo = time.monotonic()
        log.error("MongoDB no disponible (%s): respondiendo 503. Revisa el servicio MongoDB.",
                  type(error).__name__)
    if isinstance(conexion, WebSocket):
        #1013 = "Try Again Later" (RFC 6455): el cliente debe reconectar más tarde
        try:
            await conexion.close(code=1013, reason="Base de datos no disponible")
        except RuntimeError:
            pass
        return None
    return JSONResponse(status_code=status.HTTP_503_SERVICE_UNAVAILABLE,
                        content={"detail": "Base de datos no disponible"},
                        headers={"Retry-After": str(reintento_base_s)})


#Sin token: el lanzador, el túnel o el dron pueden saber si la API y Mongo están vivos
_salud_cache = {"t": 0.0, "mongo": False}
_salud_lock = asyncio.Lock()


@app.get("/salud")
async def salud():
    #Una sola consulta a la vez y el resultado vale 2 s (auditoría R10A-01): sin esto, con Mongo caído, muchas
    #peticiones anónimas ocupaban todos los hilos (cada una espera el timeout de Mongo) y retrasaban el PARO
    async with _salud_lock:
        if time.monotonic() - _salud_cache["t"] > 2.0:
            _salud_cache["mongo"] = await asyncio.to_thread(db_bm.mongo_responde)
            _salud_cache["t"] = time.monotonic()
        mongo = _salud_cache["mongo"]
    return JSONResponse(status_code=200 if mongo else 503,
                        content={"api": "ok", "mongo": "ok" if mongo else "caido"})
app.include_router(user)
app.include_router(machine_rt)
app.include_router(engineer)
app.include_router(machine_telemetry_rt)
app.include_router(camera_rt)
app.include_router(drone_ws.router)
app.include_router(ota_rt)
app.include_router(mission_rt)
app.include_router(mapa_rt.router)
app.include_router(mission_plan_rt)
#Mapa offline (sitio_web/mapas, junto a API/): Range -> 206 para el .pmtiles, sin token (datos de OSM).
#check_dir=False: la API arranca aunque la carpeta aún no exista (mientras tanto responde 404)
app.mount("/mapas", mapa_rt.archivos_mapa(directory=Path(__file__).resolve().parent.parent / "sitio_web" / "mapas", check_dir=False), name="mapas")



#Cabeceras defensivas en todas las respuestas de la API (auditoría L3-13): el navegador no adivina
#tipos (nosniff), ninguna página ajena la mete en un iframe y no se filtra la URL en el Referer
cabeceras_seguridad = {
    "X-Content-Type-Options": "nosniff",
    "X-Frame-Options": "DENY",
    "Referrer-Policy": "no-referrer",
}


class poner_cabeceras_seguridad:
    """Middleware ASGI puro (sin BaseHTTPMiddleware): solo agrega cabeceras al empezar la respuesta
    HTTP; los WebSockets pasan sin tocarse."""

    def __init__(self, app):
        self.app = app
        self.extra = [(k.lower().encode(), v.encode()) for k, v in cabeceras_seguridad.items()]

    async def __call__(self, scope, receive, send):
        if scope["type"] != "http":
            return await self.app(scope, receive, send)

        async def enviar(mensaje):
            if mensaje["type"] == "http.response.start":
                presentes = {k.lower() for k, _ in mensaje.get("headers", [])}
                mensaje["headers"] = list(mensaje.get("headers", [])) + [
                    (k, v) for k, v in self.extra if k not in presentes]
            await send(mensaje)

        await self.app(scope, receive, enviar)


#Cuerpos antes de autenticar (R7A-03, R8A-02, R8A-03)
#---------------------------------------------------
#FastAPI lee y parsea el JSON ANTES de correr los Depends que piden el token: sin cuenta, cualquiera mandaba
#cuerpos de hasta 100 MB por el túnel (unas 6 veces su tamaño en memoria antes del 401). Este middleware ASGI
#corre antes de FastAPI: con cuerpo, exige un JWT con firma y fecha válidas (salvo el login y X-OTA-Key, que
#se revisan en su ruta) y acota TODO cuerpo, sea cual sea su Content-Type:
#  - el login (/token, /machine_rt/token_machine), sin token: max_login_bytes (R8A-03). Antes un multipart
#    de 100 MB se volcaba entero a disco antes del 401.
#  - las subidas multipart que leen el archivo a mano DESPUÉS de autenticar (firmware OTA y evidencia de la
#    bitácora, rutas_multipart): su tope propio, por Content-Length y contando en stream lo que se lee.
#  - el resto (también multipart, R8A-02): max_cuerpo_bytes, leído aquí antes de entregarlo a FastAPI.
max_cuerpo_bytes = 1_000_000
max_login_bytes = 16_384
rutas_sin_token = frozenset({"/token", "/machine_rt/token_machine"})
metodos_con_cuerpo = frozenset({"POST", "PUT", "PATCH", "DELETE"})


def _tope_ota() -> int:
    from Routers_BM import ota_rt
    return ota_rt.max_size + ota_rt.margen_multipart


def _tope_evidencia() -> int:
    from Routers_BM import engineer_log_rt
    return engineer_log_rt.max_size + engineer_log_rt.margen_multipart


#Ruta exacta -> tope (función: lo lee al momento, así un cambio del tope de la ruta también vale aquí)
rutas_multipart = {"/ota/upload": _tope_ota, "/engineer_log/evidence": _tope_evidencia}


class cuerpo_demasiado_grande(HTTPException):
    """La lanza el receive que cuenta bytes: FastAPI deja pasar las HTTPException al leer el cuerpo
    (las demás las convierte en 400), así que termina en un 413 normal."""

    def __init__(self):
        super().__init__(status.HTTP_413_CONTENT_TOO_LARGE, detail="Body too large")


class limitar_cuerpo:
    def __init__(self, app, max_bytes: int = max_cuerpo_bytes):
        self.app = app
        self.max_bytes = max_bytes

    @staticmethod
    async def responder(scope, receive, send, codigo: int, detalle: str, cabeceras: dict | None = None):
        await JSONResponse(status_code=codigo, content={"detail": detalle}, headers=cabeceras)(scope, receive, send)

    @staticmethod
    def autorizado(ruta: str, cabeceras: dict) -> bool:
        if ruta in rutas_sin_token:
            return True
        if ruta.startswith("/ota/") and b"x-ota-key" in cabeceras:
            return True         # ota_rt.verify_O5_or_ota_key: solo desde esta PC y con la clave
        autorizacion = cabeceras.get(b"authorization", b"").decode("latin-1")
        tipo, _, token = autorizacion.partition(" ")
        if tipo.lower() != "bearer" or not token.strip():
            return False
        try:
            security_bm.decodificar(token.strip())
        except JWTError:
            return False
        return True

    def tope(self, ruta: str, tipo: bytes) -> tuple[int, bool]:
        """(bytes máximos, en_stream). en_stream: la ruta lee el cuerpo a mano tras autenticar y se le pasa
        tal cual, contando; si no, se lee aquí completo (como mucho el tope)."""
        if ruta in rutas_sin_token:
            return max_login_bytes, False
        if tipo == b"multipart/form-data" and ruta in rutas_multipart:
            return rutas_multipart[ruta](), True
        return self.max_bytes, False

    async def __call__(self, scope, receive, send):
        if scope["type"] != "http" or scope.get("method") not in metodos_con_cuerpo:
            return await self.app(scope, receive, send)
        cabeceras = {k.lower(): v for k, v in scope.get("headers", [])}
        largo = cabeceras.get(b"content-length", b"").strip()
        en_trozos = b"chunked" in cabeceras.get(b"transfer-encoding", b"").lower()
        if not en_trozos and largo in (b"", b"0"):
            return await self.app(scope, receive, send)
        ruta = scope.get("path", "")
        if not self.autorizado(ruta, cabeceras):
            return await self.responder(scope, receive, send, status.HTTP_401_UNAUTHORIZED, "Not authenticated",
                                        {"WWW-Authenticate": "Bearer"})
        tipo = cabeceras.get(b"content-type", b"").split(b";")[0].strip().lower()
        maximo, en_stream = self.tope(ruta, tipo)
        if largo:
            try:
                declarado = int(largo)
            except ValueError:
                return await self.responder(scope, receive, send, status.HTTP_400_BAD_REQUEST, "Bad Content-Length")
            if declarado > maximo:
                return await self.responder(scope, receive, send, status.HTTP_413_CONTENT_TOO_LARGE, "Body too large")
        if en_stream:
            #La ruta autentica antes de leer (leer_formulario): aquí solo se cuenta, sin guardar nada. Un
            #Content-Length falso o un envío en trozos sin largo se corta al pasar el tope
            leidos = 0

            async def contar():
                nonlocal leidos
                mensaje = await receive()
                if mensaje["type"] == "http.request":
                    leidos += len(mensaje.get("body", b""))
                    if leidos > maximo:
                        raise cuerpo_demasiado_grande()
                return mensaje

            return await self.app(scope, contar, send)
        #Se lee aquí (como mucho el tope) y se le entrega a FastAPI de una vez: también corta un
        #Content-Length falso o un envío en trozos sin largo
        cuerpo = bytearray()
        while True:
            mensaje = await receive()
            if mensaje["type"] == "http.disconnect":
                return None
            cuerpo += mensaje.get("body", b"")
            if len(cuerpo) > maximo:
                return await self.responder(scope, receive, send, status.HTTP_413_CONTENT_TOO_LARGE, "Body too large")
            if not mensaje.get("more_body", False):
                break
        entregado = False

        async def recibir():
            nonlocal entregado
            if not entregado:
                entregado = True
                return {"type": "http.request", "body": bytes(cuerpo), "more_body": False}
            return await receive()

        await self.app(scope, recibir, send)


#El primero que se agrega queda más adentro: los 401/413 de limitar_cuerpo también llevan las cabeceras
#de seguridad y las de CORS (el panel puede leerlos)
app.add_middleware(limitar_cuerpo)
app.add_middleware(poner_cabeceras_seguridad)


app.add_middleware(
    CORSMiddleware,
    #superbaay.dev / superbaay.org (con www. o api. delante; el sitio se publica por el túnel en
    #api.superbaay.dev) y el sitio servido en cualquier puerto de esta PC (pruebas e2e del mapa en
    #:5512, etc.). Antes aceptaba cualquier subdominio: uno publicado por error en el mismo túnel
    #podría leer las respuestas de la API (auditoría L1-13).
    #allow_credentials=False: el JWT viaja en la cabecera Authorization, no en cookies; el panel no
    #usa credentials: 'include', así que no hace falta y es una superficie menos.
    allow_origin_regex=r"^(https:\/\/((www|api)\.)?superbaay\.(org|dev)|http:\/\/(127\.0\.0\.1|localhost)(:\d+)?)$",
    allow_credentials=False,
    allow_methods=["*"],
    allow_headers=["*"],
    #El panel lee Retry-After del 429 del límite de intentos para decir cuánto esperar (R3A-09)
    expose_headers=["Retry-After"],
)

#Login. Mismo 401 si el usuario no existe o la contraseña está mal (no revela qué nombres existen),
#con límite de intentos por IP + nombre (429 + Retry-After). Ver security_bm.autenticar_login
@app.post("/token")
def post_token(request: Request, fomrdata:OAuth2PasswordRequestForm = Depends()):
    documento = def_bm.buscar_usuario_login(fomrdata.username)
    security_bm.autenticar_login(request, fomrdata.username, fomrdata.password,
                                 (documento or {}).get("password"))
    #Solo lo que lleva el token; sin pasar por el modelo completo, un documento viejo sin "date" no da 500
    user = SimpleNamespace(name=documento["name"], role=documento.get("role"), type="user",
                           token_version=documento.get("token_version") or 0)
    #El panel espera el token como texto (sitio_web/main.js): el formato OAuth2
    #{"access_token", "token_type"} queda pendiente de cambiar en el panel a la vez
    return security_bm.create_token(user)

@app.post("/user", response_model=base_model_bm.user_not_password)
def new_user(request: Request, user:base_model_bm.user_new,
             token:dict  = Depends(security_bm.verify_role_Depends_O5)):
    if not security_bm.can_assign_role(token, user.role):
        raise HTTPException(status.HTTP_403_FORBIDDEN,detail="Role insuficiente")
    #Toda alta pide la contraseña de quien la hace (R2A-01): con un token O5-1 robado no se crean
    #cuentas (y menos otro O5-1 con el que tomar las demás)
    user_rt.confirmar_password_actual(request, token, user.password_actual)
    if def_bm.search_username(user.name) is not None:
        raise HTTPException(status.HTTP_409_CONFLICT,detail="User exist")
    #Usuarios y máquinas no comparten nombre (R7A-17): los registros que guardan solo el nombre no
    #distinguirían a un usuario de la máquina con el mismo
    if def_bm.nombre_de_maquina(user.name):
        raise HTTPException(status.HTTP_409_CONFLICT,detail="Name in use by a machine")
    user_dict = user.model_dump()           # sin password_actual (exclude=True)
    user_dict.pop("password_actual", None)
    user_dict["date"] = datetime.now(timezone.utc)
    user_dict["type"] = "user"
    user_dict["password"] = security_bm.encode_password(user.password)
    #Versión inicial al azar: si se borra un usuario y se crea otro con el mismo nombre, los tokens
    #del anterior no le sirven al nuevo
    user_dict["token_version"] = secrets.randbelow(2**31 - 1) + 1
    try:
        db.user.insert_one(user_dict)
    except DuplicateKeyError:
        #Dos altas con el mismo nombre a la vez: el índice único de user.name deja pasar solo una
        raise HTTPException(status.HTTP_409_CONFLICT,detail="User exist") from None
    #Un "no existe" anterior de ese nombre en la caché de "Mongo caído" queda reemplazado (R8A-01)
    security_bm.recordar_rol(user_dict["name"], user_dict)
    #Se responde sin la contraseña para no devolver el hash
    return base_model_bm.user_not_password(**user_dict)

#Los WebSockets viven en sus routers: panel (/ws) y dron (/ws/machine) en
#Routers_BM/drone_ws_rt.py, camara en Routers_BM/camera_rt.py; lo comun en Library/ws_bm.py.
