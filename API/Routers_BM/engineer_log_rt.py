from fastapi import APIRouter, Depends, HTTPException, Request, status
from fastapi.responses import FileResponse
from Library import base_model_bm,security_bm
from datetime import datetime, timezone
from Library.base_model_bm import db
from Library.db_bm import siguiente_numero
from pathlib import Path
import asyncio
import re
import uuid
import aiofiles
import filetype
from Library.def_bm import esquema_multipart, leer_formulario

engineer_log_collection = db.engineer_log

#Evidencia: el archivo va a disco (API/uploads/engineer_log) y en Mongo solo se guarda el BaseModel media
upload_dir = Path(__file__).resolve().parent.parent / "uploads" / "engineer_log"
#video/quicktime (.mov) es el formato de video del iPhone; image/webp lo usan varias galerias de Android
allowed_types = {"image/jpeg": "jpg", "image/png": "png", "image/webp": "webp", "video/mp4": "mp4", "video/quicktime": "mov", "application/pdf": "pdf"}
#Solo nombres generados por upload_evidence: uuid hex + extension permitida, sin rutas
file_name_pattern = re.compile(rf"[0-9a-f]{{32}}\.({'|'.join(allowed_types.values())})")
#95 MB: el túnel de Cloudflare (plan gratuito) corta cualquier petición de más de 100 MB con un 413
#en HTML que el panel no entiende; antes el límite de aquí (200 MB) nunca se alcanzaba (auditoría L3-15)
max_size = 95 * 1024 * 1024
margen_multipart = 64 * 1024
#Cabeceras de los archivos servidos: el navegador no adivina el tipo y, si alguien abre la URL
#directamente, el contenido queda aislado (sin scripts ni acceso al origen de la API)
cabeceras_evidencia = {"X-Content-Type-Options": "nosniff", "Content-Security-Policy": "sandbox"}
chunk_size = 1024 * 1024

engineer = APIRouter(
    prefix="/engineer_log",
    tags=["engineer Log"]
)

@engineer.post("/new", status_code=status.HTTP_201_CREATED)
def read_engineer_log(body:base_model_bm.engineer_log_in , token: dict = Depends(security_bm.verify_role_Depends_4)):
    #Número que nunca se reutiliza (ver db_bm.siguiente_numero)
    number = siguiente_numero("engineer_log", engineer_log_collection)
    #La evidencia, el dueño, el número y las fechas los pone el servidor: una evidencia mandada por el
    #cliente podía apuntar al archivo de otro registro y borrarlo al eliminar este (auditoría L3-04)
    registro = base_model_bm.engineer_log(**body.model_dump(), owner=token.get("name"), number=number,
                                          date_creation=datetime.now(timezone.utc), evidence=None,
                                          date_update=None)
    engineer_log_collection.insert_one(registro.model_dump())
    return {"message": "Engineer log created", "number": number}

#{"_id": 0} excluye el ObjectId de Mongo, que FastAPI no puede convertir a JSON
@engineer.get("/all")
def get_engineer_logs(token: dict = Depends(security_bm.verify_role_Depends_3)):
    logs = list(engineer_log_collection.find({}, {"_id": 0}))
    return logs

@engineer.get("/number")
def get_engineer_log(number: int, token: dict = Depends(security_bm.verify_role_Depends_3)):
    log = engineer_log_collection.find_one({"number": number}, {"_id": 0})
    if not log:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Engineer log not found")
    return log

@engineer.delete("/number")
def delete_engineer_log(number: int, token: dict = Depends(security_bm.verify_role_Depends_O5)):
    #find_one_and_delete devuelve el documento borrado, asi se sabe que evidencia tenia
    deleted_log = engineer_log_collection.find_one_and_delete({"number": number})
    if not deleted_log:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Engineer log not found")
    #Ya no se renumeran los demás logs: el número es fijo (una referencia a log 5 sigue siendo el log 5)
    #Solo se borran nombres generados por upload_evidence: un url_path manipulado no puede apuntar fuera de upload_dir
    files_deleted = 0
    for media in deleted_log.get("evidence") or []:
        url_path = media.get("url_path", "") if isinstance(media, dict) else ""
        file_name = Path(url_path).name
        if not file_name_pattern.fullmatch(file_name):
            continue
        #Registros viejos pudieron guardar una evidencia copiada de otro: si otro registro todavía
        #usa el archivo, no se borra
        if engineer_log_collection.find_one({"evidence.url_path": url_path}, {"_id": 1}) is not None:
            continue
        try:
            (upload_dir / file_name).unlink(missing_ok=True)
            files_deleted += 1
        except OSError:
            #En Windows falla si el archivo esta abierto; el log ya se borro, el archivo queda huerfano
            pass
    return {"message": "Engineer log deleted", "files_deleted": files_deleted}

#multipart/form-data: el archivo llega en el campo "file" y el numero del log en la query (?number=1).
#La ruta no declara File(): así FastAPI autentica (Depends) ANTES de recibir el cuerpo, y el tamaño se
#rechaza por Content-Length sin leerlo (auditoría L3-07). Antes el cuerpo entero se volcaba a disco
#temporal aunque no hubiera token
@engineer.post("/evidence", status_code=status.HTTP_201_CREATED, openapi_extra=esquema_multipart(False))
async def upload_evidence(request: Request, number: int, token: dict = Depends(security_bm.verify_role_Depends_4)):
    #Esta ruta es async (lee el archivo con await): Mongo va en un hilo aparte con to_thread
    #para no detener el event loop, que es el mismo que atiende los WebSockets del dron
    log = await asyncio.to_thread(engineer_log_collection.find_one, {"number": number}, {"evidence": 1})
    if not log:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Engineer log not found")
    formulario, file = await leer_formulario(request, max_size + margen_multipart)
    try:
        return await guardar_evidencia(number, file, token)
    finally:
        await formulario.close()


def agregar_evidencia(number: int, media: dict):
    """R10A-05: atómico. Antes se leía evidence antes de recibir el archivo y, si era null, se hacía $set con una
    lista de uno: dos subidas a la vez respondían 201 y solo quedaba una (la otra, huérfana en disco). Ahora una
    evidencia null pasa a [] solo si sigue null, y luego siempre $push."""
    engineer_log_collection.update_one({"number": number, "evidence": None}, {"$set": {"evidence": []}})
    return engineer_log_collection.update_one(
        {"number": number}, {"$push": {"evidence": media}, "$set": {"date_update": datetime.now(timezone.utc)}})


async def guardar_evidencia(number: int, file, token: dict):
    #El tipo se lee de los primeros bytes; file.content_type y file.filename los envia el cliente y no son fiables
    head = await file.read(261)
    kind = filetype.guess(head)
    if kind is None or kind.mime not in allowed_types:
        raise HTTPException(status_code=status.HTTP_415_UNSUPPORTED_MEDIA_TYPE, detail="File type not allowed")
    #Nombre en disco con uuid: el nombre original podria traer rutas como ../../main.py
    upload_dir.mkdir(parents=True, exist_ok=True)
    disk_name = f"{uuid.uuid4().hex}.{allowed_types[kind.mime]}"
    disk_path = upload_dir / disk_name
    size = len(head)
    #nombre original: solo para mostrar, recortado (puede traer rutas o ser enorme)
    filename = Path((file.filename or disk_name).replace("\\", "/")).name[:200] or disk_name
    try:
        async with aiofiles.open(disk_path, "wb") as out:
            await out.write(head)
            while chunk := await file.read(chunk_size):
                size += len(chunk)
                if size > max_size:
                    raise HTTPException(status_code=status.HTTP_413_CONTENT_TOO_LARGE, detail="File too large")
                await out.write(chunk)
        media = base_model_bm.media(
            filename=filename,
            content_type=kind.mime,
            url_path=f"/engineer_log/files/{disk_name}",
            owner=token.get("name"),
        )
        resultado = await asyncio.to_thread(agregar_evidencia, number, media.model_dump())
        #El registro se borró mientras subía el archivo: no se responde 201 con un archivo huérfano
        if resultado.matched_count != 1:
            raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Engineer log not found")
    except BaseException:
        #Cualquier fallo (413, Mongo caído, cliente que cortó): no queda el archivo en disco (L3-14)
        disk_path.unlink(missing_ok=True)
        raise
    return media

#Protegido con token: la web lo pide con fetch (un <img src> no puede enviar Authorization)
@engineer.get("/files/{file_name}")
def get_evidence_file(file_name: str, token: dict = Depends(security_bm.verify_role_Depends_3)):
    disk_path = upload_dir / file_name
    if not file_name_pattern.fullmatch(file_name) or not disk_path.is_file():
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="File not found")
    return FileResponse(disk_path, headers=cabeceras_evidencia)

