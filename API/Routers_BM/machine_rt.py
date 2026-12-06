from fastapi import APIRouter, Depends, Header, HTTPException, Query, Request, status
from Library import base_model_bm, def_bm, security_bm
from datetime import datetime, timezone
from Library.base_model_bm import db
from fastapi.security import OAuth2PasswordRequestForm
from pymongo import ReturnDocument


router = APIRouter(
    prefix="/machine_rt",
    tags=["machine_rt"]
)

#El cuerpo o los parametros van sin valor por defecto; Depends solo entrega el token
#Mismo 401 si la máquina no existe o la contraseña está mal, con límite de intentos (como /token)
@router.post("/token_machine")
def token_machine(request: Request, requestform: OAuth2PasswordRequestForm = Depends()):
    true_machine = db.machine_rt.user.find_one({"name": requestform.username})
    #"machine:" en la clave del límite: una máquina y un usuario con el mismo nombre no comparten contador
    security_bm.autenticar_login(request, "machine:" + requestform.username, requestform.password,
                                 (true_machine or {}).get("password"))
    token = security_bm.create_token(base_model_bm.machine(**true_machine))
    return {"token": token}

@router.get("/get_machine_rt", response_model=base_model_bm.machine_not_password)
def get_machine_rt(number: int, token: dict = Depends(security_bm.verify_role_Depends_4)):
    return def_bm.search_machine_rt_by_number(number)

#Alta, clave y borrado de máquinas piden la contraseña del O5-1 (R3A-02): con un token robado no se
#crean credenciales que duran más que el token (una máquina propia, o la clave de un dron conocida)
def confirmar_o5(request: Request, token: dict, password_actual: str | None):
    from Routers_BM.user_rt import confirmar_password_actual     # import local: user_rt importa routers
    confirmar_password_actual(request, token, password_actual)

@router.post("/new_machine_rt", response_model=base_model_bm.machine_not_password)
def new_machine_rt(request: Request, machine: base_model_bm.machine_new,
                   token: dict = Depends(security_bm.verify_role_Depends_O5)):
    confirmar_o5(request, token, machine.password_actual)
    return def_bm.new_machine_rt(machine)

@router.get("/search_machine_rt_not_password", response_model=base_model_bm.machine_not_password)
def search_machine_rt_not_password(name: str = Query(..., min_length=1), token: dict = Depends(security_bm.verify_role_Depends_4)):
    return def_bm.search_machine_rt_not_password( name)

@router.get("/search_all_machine_rt_not", response_model=list[base_model_bm.machine_not_password])
def search_all_machine_rt_not(token: dict = Depends(security_bm.verify_role_Depends_4)):
    return def_bm.search_all_machine_rt_not()

#Solo O5-1 (antes rol 4): el nombre es la identidad del dron (token, WebSocket, telemetría, misiones)
#y el firmware inicia sesión con su nombre fijo; renombrarlo lo deja sin poder conectarse (auditoría L1-08)
@router.patch("/update_machine_rt", response_model=base_model_bm.machine_not_password)
def update_machine_rt(request: Request, machine: base_model_bm.machine_update,
                      token: dict = Depends(security_bm.verify_role_Depends_O5)):
    #Renombrar cambia la identidad del dron: con un token robado se intercambiaban dos drones (R4A-02)
    actual = db.machine_rt.user.find_one({"number": machine.number}, {"name": 1})
    if actual is not None and actual.get("name") != machine.name.strip():
        confirmar_o5(request, token, machine.password_actual)
    return def_bm.update_machine_rt(machine)

@router.delete("/delete_machine_rt")
def delete_machine_rt(request: Request, data: base_model_bm.machine_number,
                      token: dict = Depends(security_bm.verify_role_Depends_O5)):
    confirmar_o5(request, token, data.password_actual)
    return def_bm.delete_machine_rt(data.number)

#Lo mismo sin cuerpo: algunos clientes y proxies descartan el cuerpo de un DELETE (auditoría L1-17)
@router.delete("/by_number/{number}")
def delete_machine_rt_by_number(request: Request, number: int, x_password_actual: str | None = Header(None),
                                token: dict = Depends(security_bm.verify_role_Depends_O5)):
    confirmar_o5(request, token, x_password_actual)
    return def_bm.delete_machine_rt(number)

#POST porque recibe un cuerpo; un GET con cuerpo lo descartan muchos clientes y proxies

#Rotar la contraseña de una máquina sin borrarla y recrearla (por ejemplo, si se filtró la del firmware,
#auditoría L1-08 / L3-01). Solo O5-1. El firmware tiene que recibir la clave nueva (NVS o recompilar).
#Sube token_version: los tokens de máquina anteriores dejan de valer en las rutas, en /ws/machine y en la
#cámara (también con Mongo caído, por la caché de ws_bm, R8A-01)
@router.patch("/update_machine_password")
def update_machine_password(request: Request, data: base_model_bm.machine_password,
                            token: dict = Depends(security_bm.verify_role_Depends_O5)):
    confirmar_o5(request, token, data.password_actual)
    guardada = db.machine_rt.user.find_one_and_update(
        {"number": data.number},
        {"$set": {"password": security_bm.encode_password(data.password),
                  "date_updated": datetime.now(timezone.utc)},
         "$inc": {"token_version": 1}},
        projection={"name": 1, "token_version": 1}, return_document=ReturnDocument.AFTER)
    if guardada is None:
        raise HTTPException(status.HTTP_404_NOT_FOUND, detail="Machine dont found")
    #R8A-01: con la base caída justo después, el token anterior a la rotación ya no entra
    from Library import ws_bm       # import local, como confirmar_o5
    ws_bm.recordar_maquina(guardada.get("name"), guardada)
    return {"detail": "Machine password updated", "number": data.number}
