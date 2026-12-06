"""
Rutas HTTP de telemetría y misiones "legacy" de las máquinas (antes del WebSocket).

    POST /machine_telemetry_rt/test                    autoprueba (máquina o rol 4)
    GET  /machine_telemetry_rt/tests                   autopruebas: una máquina solo ve las suyas
    GET  /machine_telemetry_rt/sensor_data             telemetría (limit 1–5000): una máquina solo ve la suya
    POST /machine_telemetry_rt/sensor_data             telemetría por HTTP
    POST /machine_telemetry_rt/mision                  misión legacy (guarda qué máquina la creó)
    POST /machine_telemetry_rt/mision_new_cordenates   agrega un punto (máx. max_coordenadas)
    GET  /machine_telemetry_rt/mision_coordinates      puntos de una misión legacy
    GET  /machine_telemetry_rt/mision_list             nombres de las misiones legacy (limit 1–1000)

Auditoría L2-06/L2-11: limit con ge=1 (en pymongo limit(0) es "sin límite"); un token de máquina solo
ve y modifica lo suyo (las misiones legacy guardan "machine" = la máquina que las creó; las viejas
sin dueño solo las tocan usuarios de rol 4); NaN e Infinity se rechazan con 422 antes de Mongo.
El sistema nuevo de misiones es Routers_BM/mission_rt.py + el WebSocket del panel.
"""
import math

from fastapi import APIRouter, HTTPException, Depends, Query
from Library import base_model_bm, mapa_bm, security_bm
from Library.base_model_bm import db
from Library.db_bm import siguiente_numero
from datetime import datetime, timezone



router = APIRouter(
    prefix="/machine_telemetry_rt",
    tags=["Machine Telemetry RT"]
)

max_coordenadas = 500           # puntos por misión legacy


def es_maquina(token: dict) -> bool:
    return token.get("type") == "machine"


def todo_finito(valor) -> bool:
    """False si en algún nivel hay un float NaN o infinito (JSON estricto no los admite)."""
    if isinstance(valor, float):
        return math.isfinite(valor)
    if isinstance(valor, dict):
        return all(todo_finito(v) for v in valor.values())
    if isinstance(valor, (list, tuple)):
        return all(todo_finito(v) for v in valor)
    return True


def exigir_finito(valor):
    if not todo_finito(valor):
        raise HTTPException(status_code=422, detail="NaN and Infinity are not valid numbers")


def exigir_punto(punto: dict):
    if not mapa_bm.coordenada_valida(punto.get("latitude"), punto.get("longitude")):
        raise HTTPException(status_code=422, detail="latitude must be in [-90, 90] and longitude in [-180, 180]")
    altitude = punto.get("altitude")
    if altitude is not None and not mapa_bm.es_numero(altitude):
        raise HTTPException(status_code=422, detail="altitude must be a finite number")


def mision_legacy(name: str, token: dict) -> dict:
    """La misión legacy por nombre, si el token puede verla (404 si no: no se revela que existe)."""
    filtro = {"name": name}
    if es_maquina(token):
        filtro["machine"] = token.get("name")
    mision = db.machine_mision.find_one(filtro)
    if not mision:
        raise HTTPException(status_code=404, detail="Mission not found")
    return mision


def origen(token: dict) -> dict:
    """Quién publica (R7A-17): una máquina publica con su nombre; un usuario rol 4 (pruebas desde el
    panel) queda marcado como usuario y SIN nombre de máquina. Antes un usuario llamado como un dron
    guardaba telemetría y autopruebas que no se distinguían de las de ese dron."""
    if es_maquina(token):
        return {"fuente": "maquina"}
    return {"fuente": "usuario", "usuario": token.get("name")}


@router.post("/test")
def post_machine_telemetry_test(test: base_model_bm.auto_test_machine , token: dict = Depends(security_bm.verify_machine_or_role_4)):
    test.date = datetime.now(timezone.utc)
    test.name = token.get("name") if es_maquina(token) else None
    db.machine_telemetry_init.insert_one({**test.model_dump(), **origen(token)})
    return {"message": "Machine telemetry data inserted"}

@router.get("/tests")
def get_machine_telemetry_rt(limit: int = Query(100, ge=1, le=1000),
                             token: dict = Depends(security_bm.verify_machine_or_role_4)):
    #Una máquina solo ve sus autopruebas (L2-11); un usuario rol 4 ve todas
    filtro = {"name": token.get("name")} if es_maquina(token) else {}
    data = list(db.machine_telemetry_init.find(filtro, {"_id": 0}).sort("date", -1).limit(limit))
    if not data:
        raise HTTPException(status_code=404, detail="No machine telemetry data found")
    return {"data": mapa_bm.limpiar_json(data)}

@router.get("/sensor_data")
def get_machine_telemetry_sensor_data(machine_name: str | None = None, limit: int = Query(100, ge=1, le=5000),
                                      token: dict = Depends(security_bm.verify_machine_or_role_4)):
    filtro = {}
    if es_maquina(token):
        filtro["machine_name"] = token.get("name")      # un dron solo ve lo suyo
    elif machine_name:
        filtro["machine_name"] = machine_name
    #ge=1: en pymongo limit(0) quita el tope (L2-06)
    data = list(db.machine_telemetry_data.find(filtro, {"_id": 0}).sort("date", -1).limit(limit))
    #limpiar_json: un NaN guardado antes de la corrección no debe dar 500 para siempre (L2-01)
    return {"data": mapa_bm.limpiar_json(data)}


@router.post("/sensor_data")
def post_machine_telemetry_rt(data: base_model_bm.sensor_data, token: dict = Depends(security_bm.verify_machine_or_role_4)):
    data.date = datetime.now(timezone.utc)
    data.machine_name = token.get("name") if es_maquina(token) else None
    documento = {**data.model_dump(), **origen(token)}
    exigir_finito(documento)
    db.machine_telemetry_data.insert_one(documento)
    return {"message": "Machine telemetry data inserted "}

@router.post("/mision")
def post_machine_mision_data(data: base_model_bm.machine_mision_data, token: dict = Depends(security_bm.verify_machine_or_role_4)):
    name = db.machine_mision.find_one({"name": data.name})
    if name is not None:
        raise HTTPException(status_code=400, detail="Mission with this name already exists")
    if len(data.coordinates_list) > max_coordenadas:
        raise HTTPException(status_code=422, detail=f"At most {max_coordenadas} coordinates")
    data.last_update = datetime.now(timezone.utc)
    #Número del contador (antes random: se podía repetir)
    data.number = siguiente_numero("machine_mision", db.machine_mision)
    documento = data.model_dump()
    exigir_finito(documento)
    for punto in documento.get("coordinates_list") or []:
        exigir_punto(punto)
    #Dueño: la máquina que la creó (un usuario la deja sin dueño de máquina)
    documento["machine"] = token.get("name") if es_maquina(token) else None
    db.machine_mision.insert_one(documento)
    return {"message": "Machine mision data inserted "}

@router.post("/mision_new_cordenates")
def post_mision_new_cordenates(number: base_model_bm.coordinates,name:str, token: dict = Depends(security_bm.verify_machine_or_role_4)):
    mision = mision_legacy(name, token)
    punto = number.model_dump()
    exigir_punto(punto)
    if len(mision.get("coordinates_list") or []) >= max_coordenadas:
        raise HTTPException(status_code=409, detail=f"Mission already has {max_coordenadas} coordinates")
    db.machine_mision.update_one({"_id": mision["_id"]}, {"$push": {"coordinates_list": punto}})
    mision = db.machine_mision.find_one({"_id": mision["_id"]})
    return {"coordinates": mapa_bm.limpiar_json(mision.get("coordinates_list", []))}

@router.get("/mision_coordinates")
def get_mision_coordinates(name: str, token: dict = Depends(security_bm.verify_machine_or_role_4)):
    mision = mision_legacy(name, token)
    return {"coordinates": mapa_bm.limpiar_json(mision.get("coordinates_list", []))}

@router.get("/mision_list")
def get_mision_list(limit: int = Query(1000, ge=1, le=1000),
                    token: dict = Depends(security_bm.verify_machine_or_role_4)):
    filtro = {"machine": token.get("name")} if es_maquina(token) else {}
    mision_list = db.machine_mision.find(filtro, {"_id": 0, "name": 1}).limit(limit)
    return {"missions": [m.get("name") for m in mision_list]}
