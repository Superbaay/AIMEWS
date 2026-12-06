"""
Actualización del firmware del dron por OTA (Over The Air).

Flujo:
    1. Un O5-1 sube el .bin compilado (build/Dron_telemetria_ws.bin) con POST /ota/upload.
       La API lo valida leyendo la cabecera de imagen de ESP-IDF: así se rechaza un
       archivo que no sea firmware de ESP32-S3 y la versión sale del propio binario
       (PROJECT_VER del CMakeLists), no de lo que escriba el usuario.
    2. El O5-1 elige firmware y dron y llama POST /ota/deploy. La API le manda al dron
       por su WebSocket: {"tipo": "comando", "action": "ota", "url": "/ota/firmware/3",
       "version": "0.3.0", "size": 1070384, "from": "superbaay"}
    3. El dron descarga GET /ota/firmware/{number} con SU token de máquina, lo escribe
       en la partición OTA libre y reporta el avance como {"tipo": "ota", ...}, que el
       router del WebSocket reenvía a los paneles.
    4. Reinicia con la versión nueva. Si en 2 minutos no logra conectarse a la API, el
       bootloader vuelve solo a la versión anterior (rollback).

Todo es solo para O5-1, salvo la descarga, que también acepta el token de la máquina a la que se
le desplegó ese firmware (en los últimos permiso_descarga_s segundos). Otra máquina recibe 403: el
.bin lleva compiladas credenciales (auditoría L3-01).

Seguridad (auditoría R1, L3):
    - El rol de un usuario se vuelve a leer en la base al descargar (un O5-1 degradado ya no baja .bin).
    - Antes de mandar la orden y al descargar se comprueba que el archivo en disco siga teniendo el
      sha256 que se guardó al subirlo.
    - No se despliega una versión menor que la que reporta el dron, salvo con "force": true.
    - X-OTA-Key solo se acepta desde esta PC (no por el túnel) y, si ota_deploy_key.txt está vacía o
      es corta, queda deshabilitada.
    - Las subidas autentican ANTES de recibir el cuerpo y rechazan por Content-Length lo que no cabe.

Despliegue desde la PC sin usuario (enbedded/tools/ota_subir.py, lo usa Claude): upload, all,
deploy y status aceptan también la cabecera X-OTA-Key con la clave de API/ota_deploy_key.txt.
Ese archivo se genera solo, está en .gitignore y nunca sale de la PC: el script lo lee del
disco, así nadie tiene que escribir (ni ver) una contraseña.
"""
import asyncio
import hashlib
import ipaddress
import logging
import re
import secrets
import struct
import time
import uuid
import os
from datetime import datetime, timezone
from pathlib import Path

import aiofiles
from fastapi import APIRouter, Depends, Header, HTTPException, Request, status
from fastapi.responses import FileResponse
from pydantic import BaseModel

from Library import db_bm, security_bm, ws_bm
from Library.def_bm import esquema_multipart, leer_formulario
from Library.db_bm import db
from Routers_BM.drone_ws_rt import manager

ota_collection = db.ota_firmware
upload_dir = Path(__file__).resolve().parent.parent / "uploads" / "ota"
disk_name_pattern = re.compile(r"[0-9a-f]{32}\.bin")
#Partición ota_0/ota_1 de 4 MB en el firmware (partitions.csv): un .bin mayor no cabe
max_size = 4 * 1024 * 1024
chunk_size = 256 * 1024

#Cabecera de imagen de ESP-IDF (esp_image_format.h / esp_app_format.h)
image_magic = 0xE9
chip_id_esp32s3 = 9
app_desc_offset = 24 + 8          # cabecera de imagen + cabecera del primer segmento
app_desc_magic = 0xABCD5432
header_len = app_desc_offset + 256

log = logging.getLogger("samati.ota")
#Margen para las cabeceras del multipart y el campo notes sobre el tamaño máximo del .bin
margen_multipart = 64 * 1024
#Tras POST /ota/deploy, la máquina destino puede bajar ese firmware durante este tiempo
permiso_descarga_s = 15 * 60
#nombre de máquina -> {"number": n, "expira": time.monotonic()}. En memoria: si la API se reinicia
#también se corta el WebSocket del dron y la orden de OTA se pierde, así que no hace falta guardarlo
permisos_descarga: dict[str, dict] = {}

#Igual que secret_key.txt: fuera de git, se crea sola. SAMATI_OTA_KEY_FILE la cambia (pruebas)
ruta_clave_ota = Path(os.environ.get("SAMATI_OTA_KEY_FILE")
                      or Path(__file__).resolve().parent.parent / "ota_deploy_key.txt")


def cargar_clave_ota(ruta: Path) -> str | None:
    """Clave X-OTA-Key, o None si está deshabilitada. Si el archivo no existe se genera (escritura
    atómica). Si existe pero está vacío o es corto, la clave queda DESHABILITADA: con clave vacía,
    una cabecera X-OTA-Key vacía daba acceso O5-1 a la OTA (auditoría L3-03). Para volver a
    habilitarla, borrar el archivo y reiniciar la API."""
    if not ruta.exists():
        security_bm.escribir_clave_nueva(ruta, 32, reemplazar=False)
    clave = ruta.read_text(encoding="utf-8").strip()
    if len(clave) < security_bm.largo_minimo_clave:
        log.warning("%s vacía o corta: X-OTA-Key deshabilitada (bórrala y reinicia la API para generar otra)", ruta)
        return None
    return clave


clave_ota = cargar_clave_ota(ruta_clave_ota)

router = APIRouter(
    prefix="/ota",
    tags=["OTA"]
)


class deploy_request(BaseModel):
    number: int
    machine: str
    #Permite instalar una versión MENOR que la que corre el dron (volver atrás a propósito)
    force: bool = False
    #Contraseña del O5-1 cuando entra con JWT (R3A-02); con X-OTA-Key (script local) no hace falta
    password_actual: str | None = None


async def confirmar_si_es_usuario(request: Request, token: dict, password_actual) -> None:
    """Subir o desplegar firmware con un JWT de O5-1 pide su contraseña (auditoría R3A-02): con un token
    robado se instalaba un firmware propio en el dron (que solo compara el sha256 que le da la API).
    La X-OTA-Key solo vale desde esta PC y no pasa por aquí."""
    if token.get("type") != "user":
        return
    from Routers_BM.user_rt import confirmar_password_actual
    await asyncio.to_thread(confirmar_password_actual, request, token,
                            password_actual if isinstance(password_actual, str) else None)


def version_tupla(texto) -> tuple[int, ...] | None:
    """"1.2.3", "v0.3", "0.3.0-dirty" -> (1, 2, 3), (0, 3), (0, 3, 0). None si no empieza con números
    (por ejemplo "SIM-0.3" del simulador): entonces no se puede comparar.
    R10A-09: texto de hasta 32 caracteres (acota int(): una "version" de 4400 cifras del dron daba 500 en POST
    /ota/deploy). R11A-01: hasta 8 partes de hasta 12 cifras ("1.2.3.4.5", "20261206"); antes, con más de 4 partes
    o 6 cifras daba None y el anti-downgrade se apagaba sin avisar."""
    if not isinstance(texto, str) or len(texto) > 32:
        return None
    encontrado = re.match(r"\s*[vV]?(\d{1,12}(?:\.\d{1,12}){0,7})(?![\d.]*\d)", texto)
    if not encontrado:
        return None
    return tuple(int(parte) for parte in encontrado.group(1).split("."))


def version_texto(valor) -> str | None:
    """La versión que reporta el dron, solo si es texto corto (R10A-09); si no, None."""
    return valor if isinstance(valor, str) and len(valor) <= 32 else None


def es_downgrade(nueva, actual) -> bool:
    a, b = version_tupla(nueva), version_tupla(actual)
    if a is None or b is None:
        return False
    largo = max(len(a), len(b))
    return a + (0,) * (largo - len(a)) < b + (0,) * (largo - len(b))


def sha256_archivo(ruta: Path) -> str:
    resumen = hashlib.sha256()
    with open(ruta, "rb") as archivo:
        while trozo := archivo.read(chunk_size):
            resumen.update(trozo)
    return resumen.hexdigest()


def revisar_integridad(firmware: dict) -> Path:
    """Ruta del .bin en disco si existe y su sha256 coincide con el guardado al subirlo.
    404 si falta; 409 si cambió en disco (nunca se manda ni se despliega un archivo alterado)."""
    disk_name = (firmware or {}).get("disk_name", "")
    disk_path = upload_dir / disk_name
    if not firmware or not disk_name_pattern.fullmatch(disk_name) or not disk_path.is_file():
        raise HTTPException(status.HTTP_404_NOT_FOUND, detail="Firmware not found")
    guardado = firmware.get("sha256")
    if guardado and sha256_archivo(disk_path) != guardado:
        log.error("El firmware %s cambió en disco (sha256 distinto al de la subida)", firmware.get("number"))
        raise HTTPException(status.HTTP_409_CONFLICT, detail="Firmware file changed on disk (sha256 mismatch)")
    return disk_path


def leer_texto_c(datos: bytes) -> str:
    """Cadena de C de tamaño fijo: hasta el primer byte 0."""
    return datos.split(b"\0", 1)[0].decode("utf-8", "replace")


def leer_descripcion(cabecera: bytes) -> dict:
    """Valida que sea una app de ESP32-S3 y devuelve versión, proyecto y fecha de compilación.
    Lanza HTTPException 415 si no lo es."""
    if len(cabecera) < header_len or cabecera[0] != image_magic:
        raise HTTPException(status.HTTP_415_UNSUPPORTED_MEDIA_TYPE, detail="Not an ESP-IDF app image (.bin)")
    chip_id = struct.unpack_from("<H", cabecera, 12)[0]
    if chip_id != chip_id_esp32s3:
        raise HTTPException(status.HTTP_415_UNSUPPORTED_MEDIA_TYPE, detail="Image is not for ESP32-S3")
    magic = struct.unpack_from("<I", cabecera, app_desc_offset)[0]
    if magic != app_desc_magic:
        raise HTTPException(status.HTTP_415_UNSUPPORTED_MEDIA_TYPE,
                            detail="Missing app description (use build/<project>.bin, not the bootloader)")
    d = app_desc_offset
    return {
        "version": leer_texto_c(cabecera[d + 16:d + 48]),
        "project_name": leer_texto_c(cabecera[d + 48:d + 80]),
        "build_time": leer_texto_c(cabecera[d + 80:d + 96]),
        "build_date": leer_texto_c(cabecera[d + 96:d + 112]),
        "idf_version": leer_texto_c(cabecera[d + 112:d + 144]),
    }


#Cabeceras que pone un proxy (cloudflared, servidor_sitio.py): si vienen, la petición no nació en esta PC
cabeceras_proxy = ("cf-connecting-ip", "cf-ray", "cdn-loop", "x-forwarded-for", "forwarded", "x-real-ip")


def origen_local(request: Request) -> bool:
    """True si la petición viene de esta misma PC sin pasar por el túnel. cloudflared también se
    conecta desde 127.0.0.1, por eso no basta con la IP: se miran también sus cabeceras (auditoría L3-08)."""
    if any(cabecera in request.headers for cabecera in cabeceras_proxy):
        return False
    host = request.client.host if request.client else ""
    try:
        return ipaddress.ip_address(host).is_loopback
    except ValueError:
        #No es una IP (TestClient usa "testclient"): no es la red, es el propio proceso
        return bool(host)


#O5-1 con su JWT, o el script de la PC con X-OTA-Key. Devuelve un "token" con el nombre para el registro
async def verify_O5_or_ota_key(request: Request, x_ota_key: str | None = Header(None),
                               authorization: str | None = Header(None)):
    if x_ota_key is not None:
        if clave_ota is None or not x_ota_key:
            raise HTTPException(status.HTTP_401_UNAUTHORIZED, detail="Invalid OTA key")
        #La clave es para el script de esta PC (ota_subir.py va a 127.0.0.1:8001), no para Internet
        if not origen_local(request):
            raise HTTPException(status.HTTP_403_FORBIDDEN, detail="X-OTA-Key is only accepted from this PC")
        #compare_digest: tarda lo mismo acierte o no, así no se adivina la clave por tiempos
        if not secrets.compare_digest(x_ota_key.encode(), clave_ota.encode()):
            raise HTTPException(status.HTTP_401_UNAUTHORIZED, detail="Invalid OTA key")
        return {"name": "clave_ota", "role": "O5-1", "type": "ota_key"}
    if not authorization or not authorization.lower().startswith("bearer "):
        raise HTTPException(status.HTTP_401_UNAUTHORIZED, detail="Not authenticated")
    token = await security_bm.verify_token(authorization[7:].strip())
    return await security_bm.requiere_rol("O5-1")(await security_bm.verify_user_Depends(token))


#El dron descarga con su token de máquina; un O5-1 también puede bajarlo desde el panel.
#El rol del usuario se vuelve a leer en la base: un O5-1 degradado o borrado ya no baja firmware
#con su token viejo (auditoría L1-07 / L3-02). Qué máquina puede bajar qué número lo decide la ruta
async def verify_machine_or_O5(token: dict = Depends(security_bm.verify_token_Depends)):
    if token.get("type") == "machine" and token.get("role") == "4":
        return token
    if token.get("type") == "user":
        rol = await security_bm.rol_efectivo_async(token)
        if rol is None:
            raise HTTPException(status.HTTP_401_UNAUTHORIZED, detail="User not found")
        if rol == "O5-1":
            return {**token, "role": rol}
    raise HTTPException(status.HTTP_403_FORBIDDEN, detail="Role insuficiente")


@router.post("/upload", status_code=status.HTTP_201_CREATED, openapi_extra=esquema_multipart(True))
async def upload_firmware(request: Request, token: dict = Depends(verify_O5_or_ota_key)):
    formulario, file = await leer_formulario(request, max_size + margen_multipart)
    await confirmar_si_es_usuario(request, token, formulario.get("password_actual"))
    notes = formulario.get("notes")
    notes = notes if isinstance(notes, str) else None
    disk_path = None
    try:
        cabecera = await file.read(header_len)
        descripcion = leer_descripcion(cabecera)
        upload_dir.mkdir(parents=True, exist_ok=True)
        disk_name = f"{uuid.uuid4().hex}.bin"
        disk_path = upload_dir / disk_name
        sha256 = hashlib.sha256(cabecera)
        size = len(cabecera)
        async with aiofiles.open(disk_path, "wb") as out:
            await out.write(cabecera)
            while chunk := await file.read(chunk_size):
                size += len(chunk)
                if size > max_size:
                    raise HTTPException(status.HTTP_413_CONTENT_TOO_LARGE, detail="Firmware larger than the OTA partition (4 MB)")
                sha256.update(chunk)
                await out.write(chunk)
        #El número no se reutiliza al borrar (ni siquiera el último): un contador aparte que solo sube.
        #Así una orden de OTA vieja nunca apunta a otro archivo
        #async por los await del archivo: Mongo va en otro hilo para no frenar los WebSockets
        number = await asyncio.to_thread(db_bm.siguiente_numero, "ota_firmware")
        documento = {
            "number": number,
            **descripcion,
            "size": size,
            "sha256": sha256.hexdigest(),
            "filename": file.filename or disk_name,
            "disk_name": disk_name,
            "notes": (notes or "").strip()[:500] or None,
            "owner": token.get("name"),
            "date": datetime.now(timezone.utc),
        }
        await asyncio.to_thread(ota_collection.insert_one, documento)
    except BaseException:
        #Cualquier fallo (413, Mongo caído, cliente que cortó): no queda un .bin huérfano (L3-14)
        if disk_path is not None:
            disk_path.unlink(missing_ok=True)
        raise
    finally:
        await formulario.close()
    documento.pop("_id", None)
    documento.pop("disk_name")
    return documento


@router.get("/all")
def get_firmwares(token: dict = Depends(verify_O5_or_ota_key)):
    return list(ota_collection.find({}, {"_id": 0, "disk_name": 0}).sort("number", -1))


@router.delete("/number")
def delete_firmware(request: Request, number: int, x_password_actual: str | None = Header(None),
                    token: dict = Depends(security_bm.verify_role_Depends_O5)):
    #Borrar un firmware corta una OTA en curso (el dron vuelve atrás): pide la contraseña (R4A-02)
    from Routers_BM.user_rt import confirmar_password_actual
    confirmar_password_actual(request, token, x_password_actual)
    borrado = ota_collection.find_one_and_delete({"number": number})
    if not borrado:
        raise HTTPException(status.HTTP_404_NOT_FOUND, detail="Firmware not found")
    disk_name = borrado.get("disk_name", "")
    if disk_name_pattern.fullmatch(disk_name):
        try:
            (upload_dir / disk_name).unlink(missing_ok=True)
        except OSError:
            pass
    return {"message": "Firmware deleted", "number": number}


@router.post("/deploy")
async def deploy_firmware(request: Request, body: deploy_request, token: dict = Depends(verify_O5_or_ota_key)):
    await confirmar_si_es_usuario(request, token, body.password_actual)
    firmware = await asyncio.to_thread(ota_collection.find_one, {"number": body.number}, {"_id": 0})
    if not firmware:
        raise HTTPException(status.HTTP_404_NOT_FOUND, detail="Firmware not found")
    drone = manager.drones.get(body.machine)
    if drone is None:
        raise HTTPException(status.HTTP_409_CONFLICT, detail=f"Drone {body.machine} is not connected")
    #Solo los firmwares con OTA declaran "ota" en estado_dron.acciones; a uno viejo no se le manda
    if "ota" not in drone.actions:
        raise HTTPException(status.HTTP_409_CONFLICT, detail=f"Drone {body.machine} firmware does not support OTA")
    #Anti-downgrade (auditoría L3-09): volver a una versión con fallos ya corregidos pide "force"
    version_actual = version_texto((drone.state or {}).get("version"))
    if not body.force and es_downgrade(firmware.get("version"), version_actual):
        raise HTTPException(status.HTTP_409_CONFLICT,
                            detail=f"Downgrade: the drone runs {version_actual} and the firmware is "
                                   f"{firmware.get('version')}. Send \"force\": true to install it anyway")
    #El archivo en disco sigue siendo el que se subió (sha256)
    await asyncio.to_thread(revisar_integridad, firmware)
    #Plano y corto: el lector JSON del firmware solo acepta mensajes de menos de 512 bytes
    command = {
        "tipo": "comando", "action": "ota",
        "url": f"/ota/firmware/{firmware['number']}",
        "version": firmware["version"],
        "size": firmware["size"],
        "from": token.get("name"),
    }
    #El dron (ota_dron.c, PROTOCOLO.md) compara el sha256 de lo descargado antes de arrancar la imagen nueva.
    #Un firmware viejo ignora la clave; el mensaje sigue muy por debajo de 512 B
    if firmware.get("sha256"):
        command["sha256"] = firmware["sha256"]
    #Permiso de descarga ANTES de mandar la orden: el dron puede pedir el .bin enseguida
    permisos_descarga[body.machine] = {"number": firmware["number"], "expira": time.monotonic() + permiso_descarga_s}
    if not await drone.send(command):
        permisos_descarga.pop(body.machine, None)
        raise HTTPException(status.HTTP_409_CONFLICT, detail=f"Drone {body.machine} disconnected")
    evento = {"tipo": "ota", "estado": "enviado", "machine": body.machine,
              "version": firmware["version"], "from": token.get("name")}
    drone.last_ota = evento   # borra el "confirmado" de una OTA anterior para GET /ota/status
    manager.broadcast_event(evento)
    return {"message": "OTA sent", "machine": body.machine, "version": firmware["version"]}


#def (no async): solo consulta Mongo y disco, FastAPI la corre en un hilo aparte
@router.get("/firmware/{number}")
def download_firmware(request: Request, number: int, x_password_actual: str | None = Header(None),
                      token: dict = Depends(verify_machine_or_O5)):
    #Un O5-1 con JWT también confirma su contraseña (auditoría R4A-01): el .bin puede llevar la clave del
    #dron y la del WiFi (sdkconfig), así que un token robado no debe bastar para bajarlo
    if token.get("type") == "user":
        from Routers_BM.user_rt import confirmar_password_actual
        confirmar_password_actual(request, token, x_password_actual)
    if token.get("type") == "machine":
        #Igual que en el WebSocket: una máquina borrada no puede seguir bajando firmware con un token viejo
        #...ni con uno emitido antes de rotar su clave (token_version, auditoría R2A-03)
        if not ws_bm.machine_token_current(token):
            raise HTTPException(status.HTTP_401_UNAUTHORIZED, detail="Machine token revoked or machine not found")
        #Solo la máquina a la que se le desplegó ESTE firmware, y por tiempo limitado (auditoría L3-01)
        permiso = permisos_descarga.get(token.get("name"))
        if not permiso or permiso["number"] != number or permiso["expira"] < time.monotonic():
            raise HTTPException(status.HTTP_403_FORBIDDEN, detail="No OTA deployment of this firmware for this machine")
    firmware = ota_collection.find_one({"number": number}, {"disk_name": 1, "version": 1, "sha256": 1, "number": 1})
    disk_path = revisar_integridad(firmware)
    return FileResponse(disk_path, media_type="application/octet-stream",
                        filename=f"firmware_{firmware.get('version', number)}.bin")


@router.get("/status")
def ota_status(machine: str, token: dict = Depends(verify_O5_or_ota_key)):
    """Para el script de la PC: versión que reporta el dron y su último aviso de OTA."""
    drone = manager.drones.get(machine)
    if drone is None:
        return {"machine": machine, "connected": False, "version": None, "ota": None}
    #R10A-09: el "ota" ya llega limpio (drone_ws_rt.clean_ota); se copia por si acaso y la versión solo como texto
    ota = drone.last_ota if isinstance(drone.last_ota, dict) else None
    return {"machine": machine, "connected": True, "version": version_texto((drone.state or {}).get("version")),
            "acciones": sorted(drone.actions), "ota": dict(ota) if ota else None}
