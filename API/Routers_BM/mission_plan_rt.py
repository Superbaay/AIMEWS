"""
Planes de misión guardados desde el editor de waypoints del panel
(contrato docs/mapa/contratos_mapa.md §2.2; colección mission_plans, índice único en number).

    POST   /mission_plans            guarda un plan validado (geocerca, altura, cantidad)   rol 4+
    GET    /mission_plans            lista, del más nuevo al más viejo (limit 1–500)        rol 3+
    GET    /mission_plans/{number}   un plan                                                rol 3+
    DELETE /mission_plans/{number}   lo borra (el número no se reutiliza)                   rol 4+

Un plan no es una misión: la misión nace cuando el panel manda iniciar_mision por el WebSocket
(ver Routers_BM/mission_rt.py). Errores de validación: 422 con detail = lista de
{indice, campo, mensaje, valor} (ver Library/mapa_bm.validar_plan).
"""
from datetime import datetime, timezone

from fastapi import APIRouter, Depends, HTTPException, Query, Response, status
from pydantic import BaseModel
from pymongo import DESCENDING

from Library import mapa_bm, segurity_bm
from Library.base_model_bm import coordinates
from Library.db_bm import db, siguiente_numero

router = APIRouter(tags=["Mission plans"])

sin_id = {"_id": 0}


#Sin límites en los modelos: los rangos los revisa mapa_bm para responder con el formato del contrato
class punto_home(BaseModel):
    latitude: float
    longitude: float


class plan_nuevo(BaseModel):
    nombre: str
    home: punto_home
    coordinates_list: list[coordinates]


def plan_respuesta(plan: dict) -> dict:
    plan["date"] = mapa_bm.fecha_iso(plan.get("date"))
    return plan


@router.post("/mission_plans", status_code=status.HTTP_201_CREATED)
def create_mission_plan(plan: plan_nuevo, token: dict = Depends(segurity_bm.verify_role_Depends_4)):
    home = plan.home.model_dump()
    #altitude es opcional: si no vino, no se guarda
    waypoints = [punto.model_dump(exclude_none=True) for punto in plan.coordinates_list]
    errores = mapa_bm.validar_nombre(plan.nombre) + mapa_bm.validar_plan(home, waypoints)
    if errores:
        raise HTTPException(422, detail=errores)
    documento = {
        "nombre": plan.nombre.strip(),
        "home": home,
        "coordinates_list": waypoints,
        "number": siguiente_numero("mission_plans", db.mission_plans),
        "creado_por": token.get("name"),
        "date": datetime.now(timezone.utc),
    }
    db.mission_plans.insert_one(documento)
    documento.pop("_id", None)
    return plan_respuesta(documento)


@router.get("/mission_plans")
def list_mission_plans(limit: int = Query(100, ge=1, le=500),
                       token: dict = Depends(segurity_bm.verify_role_Depends_3)):
    planes = db.mission_plans.find({}, sin_id).sort("number", DESCENDING).limit(limit)
    return [plan_respuesta(plan) for plan in planes]


@router.get("/mission_plans/{number}")
def get_mission_plan(number: int, token: dict = Depends(segurity_bm.verify_role_Depends_3)):
    plan = db.mission_plans.find_one({"number": number}, sin_id)
    if plan is None:
        raise HTTPException(status.HTTP_404_NOT_FOUND, detail="Mission plan not found")
    return plan_respuesta(plan)


@router.delete("/mission_plans/{number}", status_code=status.HTTP_204_NO_CONTENT)
def delete_mission_plan(number: int, token: dict = Depends(segurity_bm.verify_role_Depends_4)):
    if db.mission_plans.delete_one({"number": number}).deleted_count == 0:
        raise HTTPException(status.HTTP_404_NOT_FOUND, detail="Mission plan not found")
    return Response(status_code=status.HTTP_204_NO_CONTENT)
