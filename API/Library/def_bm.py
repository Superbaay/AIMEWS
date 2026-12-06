import secrets
from Library.db_bm import db, siguiente_numero
from pymongo.errors import DuplicateKeyError
from fastapi import status,HTTPException,Request
from starlette.datastructures import UploadFile
from Library import base_model_bm
from datetime import datetime, timezone
from pydantic import ValidationError
import logging

log = logging.getLogger("samati.api")


#Busca un documento y lo devuelve como modelo. Sin error_404 devuelve None si no existe;
#con error_404 lanza 404 con ese texto. quitar_password borra el campo antes de crear el modelo
def _buscar_uno(coleccion, filtro:dict, modelo, quitar_password:bool = False, error_404:str | None = None):
    documento = coleccion.find_one(filtro)
    if documento is None :
        if error_404 is None :
            return None
        raise HTTPException(status.HTTP_404_NOT_FOUND,detail=error_404)
    documento.pop("_id", None)
    if quitar_password :
        documento.pop("password", None)
    return modelo(**documento)

def search_username(username:str):
    return _buscar_uno(db.user, {"name" : username}, base_model_bm.user)

#Para el login: el documento con el hash, o None si no existe (sin modelo: un documento viejo o
#incompleto no debe tumbar el login con un 500)
def buscar_usuario_login(username:str):
    return db.user.find_one({"name" : username}, {"_id": 0})

def search_username_exception(username:str):
    return _buscar_uno(db.user, {"name" : username}, base_model_bm.user, error_404="User dont found")

def search_username_not_password(username:str):
    return _buscar_uno(db.user, {"name" : username}, base_model_bm.user_not_password,
                       quitar_password=True, error_404="User dont found")

# Busqueda de maquinas por numero

def search_machine_rt_by_number(number:int):
    return _buscar_uno(db.machine_rt.user, {"number" : number}, base_model_bm.machine_not_password,
                       error_404="Machine dont found")

def nombre_de_maquina(nombre: str) -> bool:
    return db.machine_rt.user.find_one({"name": nombre}, {"_id": 1}) is not None


def nombre_de_usuario(nombre: str) -> bool:
    return db.user.find_one({"name": nombre}, {"_id": 1}) is not None


def new_machine_rt(machine_data: base_model_bm.machine_new):
    machine = db.machine_rt.user.find_one({"name" : machine_data.name})
    if machine is not None :
        raise HTTPException(status.HTTP_409_CONFLICT,detail="Machine already exists")
    #Usuarios y máquinas no comparten nombre (R7A-17)
    if nombre_de_usuario(machine_data.name):
        raise HTTPException(status.HTTP_409_CONFLICT,detail="Name in use by a user")
    #Número que nunca se reutiliza (ver db_bm.siguiente_numero)
    number = siguiente_numero("machine_rt", db.machine_rt.user)
    new_machine = machine_data.model_dump()
    #Import local: evita un ciclo de imports si security_bm vuelve a importar def_bm
    from Library import security_bm
    new_machine["password"] = security_bm.encode_password(machine_data.password)
    new_machine["number"] = number
    new_machine["role"] = "4"
    #Versión inicial al azar, como main.new_user (R4A-03): borrar una máquina y crearla de nuevo con el
    #mismo nombre no revive los tokens de la anterior
    new_machine["token_version"] = secrets.randbelow(2**31 - 1) + 1
    new_machine["date_creation"] = datetime.now(timezone.utc)
    try:
        db.machine_rt.user.insert_one(new_machine)
    except DuplicateKeyError:
        #Dos altas con el mismo nombre al mismo tiempo: el índice único deja pasar solo una
        raise HTTPException(status.HTTP_409_CONFLICT,detail="Machine already exists") from None
    del new_machine["_id"]
    from Library import ws_bm
    ws_bm.recordar_maquina(new_machine["name"], new_machine)    # borra un "no existe" anterior de ese nombre
    machine_bm = base_model_bm.machine_not_password(**new_machine)
    return machine_bm

def search_machine_rt_not_password(name:str):
    return _buscar_uno(db.machine_rt.user, {"name" : name}, base_model_bm.machine_not_password,
                       quitar_password=True, error_404="Machine dont found")

#Un documento incompleto (insertado a mano, versión vieja) se salta y se avisa en el registro, en
#vez de tumbar todo el listado con un 500 (auditoría L1-16)
def search_all_machine_rt_not():
    machines_list = []
    for machine in db.machine_rt.user.find({}, {"_id": 0, "password": 0}):
        try:
            machines_list.append(base_model_bm.machine_not_password(**machine))
        except ValidationError:
            log.warning("Máquina con datos incompletos en la base, no se lista: %r", machine.get("name"))
    return machines_list

#Solo cambia nombre, modelo y descripcion; contraseña, rol y fechas de alta no se tocan
def update_machine_rt(machine_data: base_model_bm.machine_update):
    machine = db.machine_rt.user.find_one({"number" : machine_data.number})
    if machine is None :
        raise HTTPException(status.HTTP_404_NOT_FOUND,detail="Machine dont found")
    #Se valida y se guarda el MISMO nombre (sin espacios a los lados): antes se validaba recortado y se
    #guardaba con espacios, y "sim_prueba " convivía con "sim_prueba" (R5A-06)
    if machine_data.name != machine.get("name") and machine_data.name.strip() != machine_data.name:
        machine_data = machine_data.model_copy(update={"name": machine_data.name.strip()})
    #El nombre nuevo cumple las reglas de un alta; conservar un nombre viejo que no las cumpla sí se puede
    if machine_data.name != machine.get("name"):
        try:
            base_model_bm.validar_nombre_nuevo(machine_data.name)
        except ValueError as error:
            raise HTTPException(status.HTTP_422_UNPROCESSABLE_CONTENT, detail=str(error)) from None
    same_name = db.machine_rt.user.find_one({"name" : machine_data.name})
    if same_name is not None and same_name["number"] != machine_data.number :
        raise HTTPException(status.HTTP_409_CONFLICT,detail="Machine already exists")
    if machine_data.name != machine.get("name") and nombre_de_usuario(machine_data.name):
        raise HTTPException(status.HTTP_409_CONFLICT,detail="Name in use by a user")
    changes = machine_data.model_dump(exclude={"number"})
    changes["date_updated"] = datetime.now(timezone.utc)
    actualizacion = {"$set": changes}
    #Nombre nuevo: los tokens emitidos con el nombre viejo dejan de servir (R4A-02)
    if machine_data.name != machine.get("name"):
        actualizacion["$inc"] = {"token_version": 1}
    try:
        db.machine_rt.user.update_one({"number" : machine_data.number}, actualizacion)
    except DuplicateKeyError:
        raise HTTPException(status.HTTP_409_CONFLICT,detail="Machine already exists") from None
    #R8A-01: la caché de "Mongo caído" sabe que el nombre viejo ya no existe y la versión del nuevo
    if machine_data.name != machine.get("name"):
        from Library import ws_bm
        ws_bm.recordar_maquina(machine.get("name"), None)
        ws_bm.recordar_maquina(machine_data.name, db.machine_rt.user.find_one(
            {"number": machine_data.number}, {"token_version": 1}))
    machine.update(changes)
    machine.pop("_id", None)
    machine.pop("password", None)
    machine_bm = base_model_bm.machine_not_password(**machine)
    return machine_bm

def delete_machine_rt(number:int):
    machine = db.machine_rt.user.find_one({"number" : number})
    if machine is None :
        raise HTTPException(status.HTTP_404_NOT_FOUND,detail="Machine dont found")
    db.machine_rt.user.delete_one({"number" : number})
    from Library import ws_bm
    ws_bm.recordar_maquina(machine.get("name"), None)       # R8A-01: sin base, su token tampoco entra
    #Ya no se renumeran las demás: el número de una máquina es fijo para siempre, así ninguna
    #referencia guardada (telemetría, misiones, bitácora) termina apuntando a otra máquina
    list_all_machines = search_all_machine_rt_not()
    return {"detail": "Machine deleted successfully", "all_machines": list_all_machines,
            "number_of_machines": len(list_all_machines)}

#funtion for test of machine


#-------------------------------------------------
#Subidas multipart (OTA y evidencias de la bitácora)
#-------------------------------------------------
def revisar_largo(request: Request, limite: int):
    """Rechaza por Content-Length ANTES de leer el cuerpo (auditoría L3-07): 411 sin largo
    (por ejemplo chunked), 400 si no es un número, 413 si pasa del límite."""
    largo = request.headers.get("content-length")
    if largo is None:
        raise HTTPException(status.HTTP_411_LENGTH_REQUIRED, detail="Content-Length required")
    try:
        largo = int(largo)
    except ValueError:
        raise HTTPException(status.HTTP_400_BAD_REQUEST, detail="Invalid Content-Length") from None
    if largo < 0:
        raise HTTPException(status.HTTP_400_BAD_REQUEST, detail="Invalid Content-Length")
    if largo > limite:
        raise HTTPException(status.HTTP_413_CONTENT_TOO_LARGE, detail="Request body too large")


async def leer_formulario(request: Request, limite: int):
    """Formulario multipart con un solo archivo en el campo "file". Se llama DESPUÉS de autenticar:
    la ruta no declara File()/Form(), así FastAPI no lee el cuerpo antes de las dependencias."""
    revisar_largo(request, limite)
    formulario = await request.form(max_files=1, max_fields=10)
    archivo = formulario.get("file")
    if not isinstance(archivo, UploadFile):
        await formulario.close()
        raise HTTPException(status.HTTP_422_UNPROCESSABLE_CONTENT, detail="Missing file field 'file'")
    return formulario, archivo


#Para /docs: la ruta lee el multipart a mano, así que el esquema del cuerpo se declara aparte
def esquema_multipart(con_notas: bool) -> dict:
    propiedades = {"file": {"type": "string", "format": "binary"}}
    if con_notas:
        propiedades["notes"] = {"type": "string"}
    return {"requestBody": {"required": True, "content": {"multipart/form-data": {"schema": {
        "type": "object", "required": ["file"], "properties": propiedades}}}}}
