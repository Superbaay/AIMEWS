"""
Escritor de fondo: todo lo que los WebSockets necesitan guardar en Mongo pasa por aquí.

Por qué existe
--------------
pymongo es síncrono: cada insert_one espera a que Mongo responda. Si eso se hace dentro del
WebSocket del dron, el event loop (el único hilo que atiende a TODOS los clientes por turnos)
se queda parado esperando, y mientras tanto no se reenvía telemetría ni comandos. Es el mismo
problema que poner un delay() dentro del loop() del ESP32.

La solución es separar "recibir" de "guardar":
    WebSocket  --encolar()-->  cola en memoria  --tarea de fondo-->  hilo aparte  -->  Mongo
El WebSocket solo deja el trabajo en la cola (instantáneo) y sigue. Una tarea de fondo lo saca
y lo ejecuta con asyncio.to_thread, en un hilo que sí puede esperar a Mongo sin frenar a nadie.

Telemetría por lotes
--------------------
La telemetría llega varias veces por segundo. En vez de un insert por mensaje, se acumula y
cada `intervalo_telemetria_s` se guarda todo junto con un solo insert_many (menos viajes a Mongo).
Se guardan como máximo `max_guardar_hz` mensajes por segundo y dron (la meta del Anexo es >= 1 Hz).

Límites
-------
Si Mongo se cae, la cola no crece sin límite: con más de `max_trabajos` pendientes se descartan
los trabajos nuevos y se cuenta cuántos (estado()). Perder telemetría es mejor que quedarse sin RAM.
También se cuentan (auditoría L2-13):
    - la telemetría que se tira porque la cola de telemetría ya tenía max_telemetria mensajes,
    - los trabajos "pesados" (fotos de alertas) que no caben en max_bytes_pendientes,
    - los mensajes de un lote de telemetría que Mongo no aceptó (BulkWriteError: solo los no insertados).
Cada vuelta procesa como mucho max_trabajos_por_vuelta trabajos, así el lote de telemetría se
guarda a tiempo aunque sigan llegando trabajos. Al apagar, el vaciado dura como mucho
max_apagado_s y, si Mongo no responde, no se intenta (cada intento esperaría el timeout de Mongo).
"""
import asyncio
import logging
import time
from collections import deque
from datetime import datetime, timezone
from typing import Callable

from pymongo.errors import BulkWriteError, CollectionInvalid, OperationFailure, PyMongoError

from Library import db_bm
from Library.db_bm import db

log = logging.getLogger("samati.escritor")

max_trabajos = 10_000           # trabajos pendientes como máximo
max_telemetria = 20_000         # mensajes de telemetría pendientes como máximo
intervalo_telemetria_s = 1.0    # cada cuánto se guarda el lote de telemetría
max_guardar_hz = 5              # mensajes de telemetría por segundo y dron que se guardan
max_trabajos_por_vuelta = 200   # luego se revisa si toca guardar el lote de telemetría
max_bytes_pendientes = 32 * 1024 * 1024     # fotos de alertas retenidas en la cola (32 MB)
max_apagado_s = 10.0            # tope del vaciado al apagar la API

coleccion_telemetria = "machine_telemetry_data"


class escritor:
    def __init__(self):
        self.trabajos: deque = deque()
        self.telemetria: deque = deque(maxlen=max_telemetria)
        self.despertar = asyncio.Event()
        self.tarea: asyncio.Task | None = None
        self.ultimo_guardado: dict[str, float] = {}     # dron -> instante del último mensaje aceptado
        self.descartados = 0
        self.descartados_telemetria = 0
        self.errores = 0
        self.guardados_telemetria = 0
        self.bytes_pendientes = 0               # suma de los "peso" de los trabajos en cola

    # ---- lo que llaman los WebSockets (en el event loop, nunca bloquea)
    def cabe(self, peso: int) -> bool:
        """¿Cabe un trabajo que retiene peso bytes (una foto) sin pasar max_bytes_pendientes?"""
        return self.bytes_pendientes + peso <= max_bytes_pendientes

    def encolar(self, funcion: Callable, *args, al_terminar: Callable | None = None, peso: int = 0) -> bool:
        """Ejecuta funcion(*args) en un hilo aparte. al_terminar(resultado) corre luego en el
        event loop (ahí sí se puede tocar el manager del WebSocket, que no es seguro entre hilos).
        peso: bytes que el trabajo retiene en memoria (la foto de una alerta). False si se descartó."""
        if len(self.trabajos) >= max_trabajos or not self.cabe(peso):
            self.descartados += 1
            return False
        self.bytes_pendientes += peso
        self.trabajos.append((funcion, args, al_terminar, peso))
        self.despertar.set()
        return True

    def telemetria_recibida(self, machine: str, datos: dict):
        """Guarda una copia de la telemetría (a lo más max_guardar_hz por dron)."""
        ahora = time.monotonic()
        if ahora - self.ultimo_guardado.get(machine, 0.0) < 1.0 / max_guardar_hz:
            return
        self.ultimo_guardado[machine] = ahora
        if len(self.telemetria) == self.telemetria.maxlen:
            #El deque tira el más viejo en silencio: se cuenta (L2-13)
            self.descartados_telemetria += 1
        #Misma forma que POST /machine_telemetry_rt/sensor_data, así GET /sensor_data lee las dos fuentes
        self.telemetria.append({**datos, "machine_name": machine,
                                "date": datetime.now(timezone.utc), "fuente": "ws"})

    # ---- tarea de fondo
    async def correr(self):
        proximo_lote = time.monotonic() + intervalo_telemetria_s
        while True:
            espera = max(0.0, proximo_lote - time.monotonic())
            try:
                await asyncio.wait_for(self.despertar.wait(), espera)
            except asyncio.TimeoutError:
                pass
            self.despertar.clear()
            await self.vaciar_trabajos(max_trabajos_por_vuelta)
            if self.trabajos:
                self.despertar.set()        # quedan trabajos: otra vuelta enseguida, tras el lote
            if time.monotonic() >= proximo_lote:
                await self.guardar_telemetria()
                proximo_lote = time.monotonic() + intervalo_telemetria_s

    async def vaciar_trabajos(self, limite: int | None = None):
        #En orden: la misión se crea antes de guardar sus lecturas
        hechos = 0
        while self.trabajos and (limite is None or hechos < limite):
            funcion, args, al_terminar, peso = self.trabajos.popleft()
            hechos += 1
            try:
                resultado = await asyncio.to_thread(funcion, *args)
            except PyMongoError as error:
                self.errores += 1
                log.warning("Error de Mongo en %s: %s", getattr(funcion, "__name__", funcion), error)
                continue
            except Exception:       # un error de programación no debe matar al escritor
                self.errores += 1
                log.exception("Error en el escritor de fondo")
                continue
            finally:
                self.bytes_pendientes -= peso
            if al_terminar is not None:
                try:
                    al_terminar(resultado)
                except Exception:
                    log.exception("Error en al_terminar")

    async def guardar_telemetria(self):
        if not self.telemetria:
            return
        lote = list(self.telemetria)
        self.telemetria.clear()
        try:
            await asyncio.to_thread(db[coleccion_telemetria].insert_many, lote, ordered=False)
            self.guardados_telemetria += len(lote)
        except BulkWriteError as error:
            #ordered=False: Mongo guarda los buenos; solo se pierden los que fallaron
            insertados = (error.details or {}).get("nInserted", 0)
            self.guardados_telemetria += insertados
            self.descartados_telemetria += len(lote) - insertados
            self.errores += 1
            log.warning("Lote de telemetría: %d de %d mensajes rechazados por Mongo", len(lote) - insertados, len(lote))
        except PyMongoError as error:
            self.errores += 1
            self.descartados_telemetria += len(lote)
            log.warning("No se pudo guardar la telemetría (%d mensajes perdidos): %s", len(lote), error)
        except Exception:           # p. ej. un entero que BSON no admite: no debe matar al escritor
            self.errores += 1
            self.descartados_telemetria += len(lote)
            log.exception("Error guardando la telemetría (%d mensajes perdidos)", len(lote))

    async def vaciar_todo(self):
        """Guarda lo pendiente; se llama al apagar la API y en las pruebas."""
        await self.vaciar_trabajos()
        await self.guardar_telemetria()

    def iniciar(self):
        if self.tarea is None or self.tarea.done():
            self.despertar = asyncio.Event()    # el Event pertenece al loop que lo usa
            self.tarea = asyncio.create_task(self.correr())

    def tirar_pendientes(self):
        """Descarta (y cuenta) lo que quedó en cola."""
        self.descartados += len(self.trabajos)
        self.descartados_telemetria += len(self.telemetria)
        self.trabajos.clear()
        self.telemetria.clear()
        self.bytes_pendientes = 0

    async def detener(self):
        if self.tarea is not None:
            self.tarea.cancel()
            try:
                await self.tarea
            except asyncio.CancelledError:
                pass
            self.tarea = None
        if not self.trabajos and not self.telemetria:
            return
        #Apagado acotado (L2-13): con Mongo caído cada trabajo esperaría el timeout de Mongo (3 s)
        if not await asyncio.to_thread(db_bm.mongo_responde):
            log.warning("Apagando con Mongo caído: se pierden %d trabajos y %d telemetrías",
                        len(self.trabajos), len(self.telemetria))
            self.tirar_pendientes()
            return
        try:
            await asyncio.wait_for(self.vaciar_todo(), max_apagado_s)
        except asyncio.TimeoutError:
            log.warning("El vaciado al apagar pasó de %s s: se pierde lo que quedó", max_apagado_s)
            self.tirar_pendientes()

    def estado(self) -> dict:
        return {"trabajos_pendientes": len(self.trabajos), "telemetria_pendiente": len(self.telemetria),
                "telemetria_guardada": self.guardados_telemetria,
                "descartados": self.descartados, "descartados_telemetria": self.descartados_telemetria,
                "bytes_pendientes": self.bytes_pendientes, "errores": self.errores}


escritor_global = escritor()


def preparar_coleccion_telemetria() -> str:
    """Crea la colección de telemetría como time series si aún no existe.

    Una time series de MongoDB (versión 5.0 o más nueva) está hecha para lecturas de sensores:
    agrupa los documentos por dron y por tiempo y los comprime. Si la colección ya existe como
    colección normal (datos de antes), se deja como está y solo se le pone un índice por fecha.
    Devuelve "time_series", "normal" o "existente".
    """
    if coleccion_telemetria in db.list_collection_names():
        tipo = "existente"
    else:
        try:
            db.create_collection(coleccion_telemetria, timeseries={
                "timeField": "date", "metaField": "machine_name", "granularity": "seconds"})
            return "time_series"
        except (CollectionInvalid, OperationFailure, NotImplementedError, TypeError) as error:
            #Mongo < 5.0 o mongomock (pruebas): colección normal
            log.info("Telemetría en colección normal (sin time series): %s", error)
            tipo = "normal"
    try:
        db[coleccion_telemetria].create_index([("machine_name", 1), ("date", -1)])
    except OperationFailure as error:
        log.warning("No se pudo crear el índice de telemetría: %s", error)
    return tipo
