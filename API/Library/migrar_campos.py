"""Migra a sus nombres corregidos los campos mal escritos que quedaron en la base SAMATI.

Uso (desde la carpeta API):
    python -m Library.migrar_campos             simulacro (--dry-run, por defecto): solo cuenta
    python -m Library.migrar_campos --aplicar   hace los cambios

ANTES de --aplicar, respaldo de la base:   mongodump --db SAMATI --out respaldo_SAMATI_AAAAMMDD
(se restaura con: mongorestore --drop respaldo_SAMATI_AAAAMMDD). Usa la misma base que la API
(SAMATI_MONGO_URL y SAMATI_DB_NOMBRE, ver db_bm.py).

Es idempotente: correrlo dos veces deja la base igual (la segunda vez todos los conteos salen en 0).
La API ya lee los nombres viejos y los nuevos (base_model_bm con AliasChoices, el panel con
owner ?? onwer), así que no importa si la API está encendida; los registros nuevos ya se guardan bien.

Cambios:
- engineer_log: onwer -> owner, hipothesis -> hypothesis ($rename)
- engineer_log.evidence[].onwer -> owner (update con pipeline: MongoDB >= 4.2)
- ota_firmware: onwer -> owner ($rename)
- user.phone_number: número (int/long/double) -> texto, igual que base_model_bm.telefono_a_texto
Si un documento ya tenía el nombre nuevo Y el viejo, se conserva el nuevo y se borra el viejo.
"""
import argparse

#(colección, nombre viejo, nombre nuevo)
renombres = [
    ("engineer_log", "onwer", "owner"),
    ("engineer_log", "hipothesis", "hypothesis"),
    ("ota_firmware", "onwer", "owner"),
]

#Documentos con alguna evidencia que todavía trae onwer
filtro_evidencia = {"evidence": {"$elemMatch": {"onwer": {"$exists": True}}}}

#Cada elemento de evidence se rehace con los campos del BaseModel media (filename, content_type,
#url_path, owner): owner = owner si ya estaba, si no onwer. La API solo guarda media.model_dump(), así que no
#hay otros campos que perder. Se arma campo por campo y no con $objectToArray porque mongomock (las pruebas)
#no lo resuelve sobre una variable de $map
pipeline_evidencia = [{"$set": {"evidence": {"$map": {
    "input": "$evidence",
    "as": "e",
    "in": {
        "filename": "$$e.filename",
        "content_type": "$$e.content_type",
        "url_path": "$$e.url_path",
        "owner": {"$ifNull": ["$$e.owner", "$$e.onwer"]},
    },
}}}}]

#Teléfonos guardados como número (antes phone_number era int). bool es otro tipo en Mongo: no entra
filtro_telefono = {"$or": [{"phone_number": {"$type": tipo}} for tipo in ("int", "long", "double")]}


def telefono_texto(valor) -> str:
    return str(int(valor))


def migrar(db, aplicar: bool = False) -> dict[str, int]:
    """Devuelve {descripción: documentos afectados}. Sin aplicar solo cuenta (no escribe nada)."""
    conteos: dict[str, int] = {}

    for coleccion, viejo, nuevo in renombres:
        col = db[coleccion]
        solo_viejo = {viejo: {"$exists": True}, nuevo: {"$exists": False}}
        ambos = {viejo: {"$exists": True}, nuevo: {"$exists": True}}
        clave = f"{coleccion}: {viejo} -> {nuevo}"
        clave_ambos = f"{coleccion}: {viejo} sobrante (ya tenía {nuevo})"
        if aplicar:
            conteos[clave] = col.update_many(solo_viejo, {"$rename": {viejo: nuevo}}).modified_count
            conteos[clave_ambos] = col.update_many(ambos, {"$unset": {viejo: ""}}).modified_count
        else:
            conteos[clave] = col.count_documents(solo_viejo)
            conteos[clave_ambos] = col.count_documents(ambos)

    clave = "engineer_log: evidence[].onwer -> owner"
    if aplicar:
        conteos[clave] = db.engineer_log.update_many(filtro_evidencia, pipeline_evidencia).modified_count
    else:
        conteos[clave] = db.engineer_log.count_documents(filtro_evidencia)

    clave = "user: phone_number número -> texto"
    cambiados = 0
    for documento in db.user.find(filtro_telefono, {"phone_number": 1}):
        if aplicar:
            #El filtro repite el valor leído: si otro proceso lo cambió entre medio, no se pisa
            resultado = db.user.update_one(
                {"_id": documento["_id"], "phone_number": documento["phone_number"]},
                {"$set": {"phone_number": telefono_texto(documento["phone_number"])}})
            cambiados += resultado.modified_count
        else:
            cambiados += 1
    conteos[clave] = cambiados
    return conteos


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python -m Library.migrar_campos",
                                     description="Renombra onwer/hipothesis y pasa phone_number a texto.")
    modo = parser.add_mutually_exclusive_group()
    modo.add_argument("--aplicar", action="store_true", help="hace los cambios (haz mongodump antes)")
    modo.add_argument("--dry-run", action="store_true", help="solo cuenta (es lo que hace sin opciones)")
    args = parser.parse_args(argv)

    from Library.db_bm import db
    print(f"Base: {db.name} | modo: {'APLICAR' if args.aplicar else 'simulacro (--dry-run), no se escribe nada'}")
    conteos = migrar(db, aplicar=args.aplicar)
    verbo = "cambiados" if args.aplicar else "por cambiar"
    for descripcion, cantidad in conteos.items():
        print(f"  {descripcion}: {cantidad} {verbo}")
    total = sum(conteos.values())
    if args.aplicar:
        print(f"Listo: {total} cambios. Correrlo otra vez debe dar 0.")
    elif total:
        print(f"{total} cambios pendientes. Haz mongodump y corre: python -m Library.migrar_campos --aplicar")
    else:
        print("Nada que migrar.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
