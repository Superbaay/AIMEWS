"""
Mapa del panel (contrato docs/mapa/contratos_mapa.md §2.1 y §2.3).

    GET /mapa/zonas      FeatureCollection con las alertas pendientes como círculos   rol 3+
    /mapas/...           teselas y archivos del mapa (sitio_web/mapas), sin token: los monta
                         main.py con archivos_mapa; soporta Range (206) para el .pmtiles

def (no async): consulta Mongo y FastAPI la corre en un hilo aparte.
"""
from fastapi import APIRouter, Depends, HTTPException, status
from fastapi.staticfiles import StaticFiles

from Library import mapa_bm, security_bm

router = APIRouter(tags=["Mapa"])


@router.get("/mapa/zonas")
def get_zonas(token: dict = Depends(security_bm.verify_role_Depends_3)):
    return mapa_bm.zonas_activas()


class archivos_mapa(StaticFiles):
    """StaticFiles que responde 404 (y no 500) mientras la carpeta sitio_web/mapas no exista.

    StaticFiles revisa la carpeta en la primera petición y, si falta, lanza RuntimeError en cada
    petición. Aquí se convierte en 404 y se vuelve a revisar en la siguiente, así en cuanto se
    descarga el mapa empieza a servirse sin reiniciar la API. El panel, con 404, usa fondo liso.
    """

    async def check_config(self) -> None:
        try:
            await super().check_config()
        except RuntimeError:
            raise HTTPException(status.HTTP_404_NOT_FOUND, detail="Map files not found") from None
