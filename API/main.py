import asyncio
import logging
import time
from contextlib import asynccontextmanager
from fastapi import FastAPI,HTTPException,status,Depends,Request,WebSocket
from fastapi.responses import JSONResponse
from pymongo.errors import ConnectionFailure, DuplicateKeyError
from fastapi.security import OAuth2PasswordRequestForm
from  fastapi.middleware.cors import CORSMiddleware
from Library import base_model_bm
from Library import def_bm
from Library import segurity_bm
from datetime import datetime,timezone
from Library.base_model_bm import db
from Routers_BM.user_rt import user
from Routers_BM.machine_rt import router as machine_rt
from Routers_BM.enginer_log_rt import engineer
from Routers_BM.machine_telemetry_rt import router as machine_telemetry_rt
from Routers_BM.camera_rt import router as camera_rt
from Routers_BM import drone_ws_rt as drone_ws
from Routers_BM.ota_rt import router as ota_rt
from Routers_BM.mission_rt import router as mission_rt
from pathlib import Path
from Routers_BM import mapa_rt
from Routers_BM.mission_plan_rt import router as mission_plan_rt
from Library import db_bm
from Library.escritor_bm import escritor_global, preparar_coleccion_telemetria


#lifespan: lo que corre una vez al arrancar la API (antes del yield) y al apagarla (después).
#Al arrancar: índices únicos, colección de telemetría y el escritor de fondo que guarda en Mongo
#lo que llega por los WebSockets. Al apagar: guarda lo que quedó pendiente en la cola.
log = logging.getLogger("samati.api")
reintento_base_s = 15


def preparar_base():
    db_bm.crear_indices()
    preparar_coleccion_telemetria()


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
@app.get("/salud")
async def salud():
    mongo = await asyncio.to_thread(db_bm.mongo_responde)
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



app.add_middleware(
    CORSMiddleware,
    #Subdominios de superbaay.org y superbaay.dev (el sitio se publica por el tunel en superbaay.dev)
    #y el sitio servido en cualquier puerto de esta PC (pruebas e2e del mapa en :5512, etc.). El JWT viaja
    #en la cabecera Authorization, no en cookies, así que abrir los puertos locales no expone la sesión.
    allow_origin_regex=r"^(https:\/\/([a-z0-9-]+\.)*superbaay\.(org|dev)|http:\/\/(127\.0\.0\.1|localhost)(:\d+)?)$",
    allow_origins=[
        "https://superbaay.org",
        "https://superbaay.dev",
        "http://127.0.0.1:5500",
        "http://localhost:5500"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)

@app.post("/token")
def post_token(fomrdata:OAuth2PasswordRequestForm = Depends()):
    user = def_bm.search_username_exception(fomrdata.username)
    segurity_bm.verify_password(fomrdata.password,user.password)
    return segurity_bm.create_token(user)

@app.post("/user", response_model=base_model_bm.user_not_password)
def new_user(user:base_model_bm.user, token:dict  = Depends(segurity_bm.verify_role_Depends_O5)):
    if not segurity_bm.can_assign_role(token, user.role):
        raise HTTPException(status.HTTP_403_FORBIDDEN,detail="Role insuficiente")
    if def_bm.search_username(user.name)  != None:
        raise HTTPException(status.HTTP_409_CONFLICT,detail="User exist")
    user.date = datetime.now(timezone.utc)
    user.password = segurity_bm.encode_password(user.password)
    user_dict = user.model_dump()
    try:
        db.user.insert_one(user_dict)
    except DuplicateKeyError:
        #Dos altas con el mismo nombre a la vez: el índice único de user.name deja pasar solo una
        raise HTTPException(status.HTTP_409_CONFLICT,detail="User exist")
    #Se responde sin la contraseña para no devolver el hash
    return base_model_bm.user_not_password(**user_dict)

#Los WebSockets viven en sus routers: panel (/ws) y dron (/ws/machine) en
#Routers_BM/drone_ws_rt.py, camara en Routers_BM/camera_rt.py; lo comun en Library/ws_bm.py.
