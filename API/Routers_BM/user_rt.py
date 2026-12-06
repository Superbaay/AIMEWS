from types import SimpleNamespace
from pymongo import ReturnDocument
from fastapi import APIRouter, Depends, Header, HTTPException, Request, status
from pydantic import ValidationError
from Library import base_model_bm, def_bm, security_bm
from Library.base_model_bm import db


user = APIRouter(
    prefix="/user",
    tags=["user"]
)

#Un usuario de nivel superior se responde igual que uno inexistente (404) para no revelar que existe
def search_visible_user(name:str, token:dict):
    found = def_bm.search_username_not_password(name)
    if not security_bm.can_see_user(token, found.role):
        raise HTTPException(status.HTTP_404_NOT_FOUND,detail="User dont found")
    return found

def check_can_manage(target:base_model_bm.user_not_password, token:dict):
    if not security_bm.can_manage_user(token, target.role):
        raise HTTPException(status.HTTP_403_FORBIDDEN,detail="Role insuficiente")

def is_own_account(target:base_model_bm.user_not_password, token:dict):
    return target.name == token.get("name")

#El rol 1 entra a las rutas de su propia cuenta (cambiar su contraseña o su perfil, auditoría L1-10);
#para tocar a otro usuario hace falta al menos rol 2, como antes
def check_puede_tocar_a_otros(token:dict):
    if security_bm.rank_of(token.get("role")) < security_bm.role_rank["2"]:
        raise HTTPException(status.HTTP_403_FORBIDDEN,detail="Role insuficiente")

def es_o5(rol) -> bool:
    return rol == "O5-1"

#Confirmar con la contraseña ACTUAL de quien hace el cambio (auditoría L1-06 y L1-09). Con un token
#robado (24 h) ya no se puede cambiar la contraseña y quedarse con la cuenta, ni tomar la de otro O5-1.
#Usa el mismo límite de intentos que el login (por IP + nombre): no sirve para adivinar contraseñas.
#403 (no 401) si no coincide: el panel toma un 401 como "sesión terminada" y cerraría la sesión.
def confirmar_password_actual(request:Request, token:dict, password_actual:str | None):
    if not password_actual:
        raise HTTPException(status.HTTP_422_UNPROCESSABLE_CONTENT,
                            detail="Falta password_actual: la contraseña actual de quien hace el cambio")
    nombre = token.get("name") or ""
    documento = def_bm.buscar_usuario_login(nombre)
    try:
        security_bm.autenticar_login(request, nombre, password_actual, (documento or {}).get("password"))
    except HTTPException as error:
        if error.status_code == status.HTTP_401_UNAUTHORIZED:
            raise HTTPException(status.HTTP_403_FORBIDDEN, detail="La contraseña actual no es correcta") from None
        raise

#Sube la versión de credenciales: los tokens emitidos antes dejan de servir (security_bm.rol_efectivo).
#Lo guardado queda también en la caché de "Mongo caído" (R8A-01): si la base cae justo después, el token
#viejo no recupera el panel, las palancas ni el video con lo que la caché decía antes de la revocación
def invalidar_tokens(nombre:str, cambios:dict | None = None):
    actualizacion = {"$inc": {"token_version": 1}}
    if cambios:
        actualizacion["$set"] = cambios
    guardado = db.user.find_one_and_update({"name": nombre}, actualizacion,
                                           projection={"role": 1, "token_version": 1},
                                           return_document=ReturnDocument.AFTER)
    security_bm.recordar_rol(nombre, guardado)

#response_model: FastAPI filtra la respuesta con ese modelo, así nunca sale un password aunque
#alguien devuelva el documento completo por error
@user.get("/get_user", response_model=base_model_bm.user_not_password)
def get_user_not_password(name:str, token:dict = Depends(security_bm.verify_role_Depends_1)):
    if name != token.get("name"):
        check_puede_tocar_a_otros(token)
    return search_visible_user(name, token)

#Solo cambia los datos de perfil; nombre, fecha y rol no se tocan aqui
@user.patch("/update_user", response_model=base_model_bm.user_not_password)
def update_user(request:Request, data:base_model_bm.user_update,
                token:dict = Depends(security_bm.verify_role_Depends_1)):
    target = search_visible_user(data.name, token)
    if not is_own_account(target, token):
        check_puede_tocar_a_otros(token)
        check_can_manage(target, token)
        #El perfil de otro O5-1 pide la contraseña de quien lo edita (R3A-04)
        if es_o5(target.role):
            confirmar_password_actual(request, token, data.password_actual)
    changes = {"company" : data.company, "email" : data.email, "phone_number" : data.phone_number}
    db.user.update_one({"name" : data.name},{"$set" : changes})
    return target.model_copy(update=changes)

#Contraseña: la propia pide la actual; la de otro pide la de quien la cambia, salvo un O5-1 cambiando
#la de alguien de menor rango (reseteo normal de administración). Los tokens viejos del usuario dejan
#de servir. Al cambiar la propia se devuelve un token nuevo para no sacarlo del panel
@user.patch("/update_user_password")
def update_user_password(request:Request, data:base_model_bm.name_password,
                         token:dict = Depends(security_bm.verify_role_Depends_1)):
    target = search_visible_user(data.name, token)
    propia = is_own_account(target, token)
    if not propia:
        check_puede_tocar_a_otros(token)
        check_can_manage(target, token)
    #Siempre se confirma con la contraseña de quien hace el cambio (R2A-01): antes un O5-1 reseteaba
    #a rangos menores sin ella y un token O5 robado bastaba para quedarse con esas cuentas
    confirmar_password_actual(request, token, data.password_actual)
    invalidar_tokens(data.name, {"password" : security_bm.encode_password(data.password)})
    respuesta = {"detail" : "Password updated"}
    if propia:
        guardado = db.user.find_one({"name": data.name}, {"role": 1, "token_version": 1})
        respuesta["token"] = security_bm.create_token(SimpleNamespace(
            name=data.name, role=guardado.get("role"), type="user",
            token_version=guardado.get("token_version") or 0))
    return respuesta

@user.patch("/update_user_role")
def update_user_role(request:Request, data:base_model_bm.name_role,
                     token:dict = Depends(security_bm.verify_role_Depends_2)):
    target = search_visible_user(data.name, token)
    if is_own_account(target, token):
        raise HTTPException(status.HTTP_403_FORBIDDEN,detail="No puedes cambiar tu propio rol")
    check_can_manage(target, token)
    if not security_bm.can_assign_role(token, data.role):
        raise HTTPException(status.HTTP_403_FORBIDDEN,detail="Role insuficiente")
    #Bajar a otro O5-1 o ASCENDER a alguien a O5-1 pide la contraseña propia: con un token O5 robado
    #no se fabrica otro O5-1 con el que tomar las demás cuentas (R2A-01)
    #Todo cambio de rol pide la contraseña de quien lo hace (R4A-06): con un token O5 robado se subía
    #una cuenta propia a rol 4 (PARO, misiones, motores) de forma permanente
    confirmar_password_actual(request, token, data.password_actual)
    invalidar_tokens(data.name, {"role" : data.role})
    return {"detail" : "Role updated"}

def borrar_usuario(request:Request, nombre:str, password_actual:str | None, token:dict):
    target = search_visible_user(nombre, token)
    if is_own_account(target, token):
        raise HTTPException(status.HTTP_403_FORBIDDEN,detail="No puedes eliminar tu propia cuenta")
    check_can_manage(target, token)
    #Borrar cualquier cuenta pide la contraseña de quien borra (R3A-04): un token robado no basta
    confirmar_password_actual(request, token, password_actual)
    db.user.delete_one({"name" : nombre})
    security_bm.recordar_rol(nombre, None)      # R8A-01: sin base, sus tokens tampoco entran
    return {"detail" : "User deleted"}

#DELETE con cuerpo JSON: lo usa el panel. Algunos clientes y proxies descartan el cuerpo de un DELETE,
#por eso existe también DELETE /user/by_name/{name} (auditoría L1-17)
@user.delete("/delete_user")
def delete_user(request:Request, data:base_model_bm.name, token:dict = Depends(security_bm.verify_role_Depends_2)):
    return borrar_usuario(request, data.name, data.password_actual, token)

#Por esta ruta la contraseña propia va en la cabecera X-Password-Actual
#(nunca en la URL: quedaría en los registros)
@user.delete("/by_name/{name}")
def delete_user_by_name(request:Request, name:str, x_password_actual:str | None = Header(None),
                        token:dict = Depends(security_bm.verify_role_Depends_2)):
    return borrar_usuario(request, name, x_password_actual, token)

#Solo devuelve usuarios del mismo nivel o inferior al de quien consulta. Un documento incompleto
#(sin fecha, por ejemplo) se salta en vez de tumbar todo el listado con un 500 (auditoría L1-16)
@user.get("/get_user_all", response_model=list[base_model_bm.user_not_password])
def get_user_all(token:dict = Depends(security_bm.verify_role_Depends_2)):
    user_list = []
    for user in db.user.find({}, {"_id": 0, "password": 0}):
        if not security_bm.can_see_user(token, user.get("role")):
            continue
        try:
            user_list.append(base_model_bm.user_not_password(**user))
        except ValidationError:
            def_bm.log.warning("Usuario con datos incompletos en la base, no se lista: %r", user.get("name"))
    return user_list
