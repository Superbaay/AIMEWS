# Estado al 28-nov-2026

Resuelto (ver el plan "SAMATI: plan de mejoras de la API y el sitio" y docs/mapa/):
- Clave JWT: fuera del código, en API/secret_key.txt (gitignored). La del archivo es nueva (64 caracteres generados por secrets), así que la clave vieja que quedó en el historial de git ya no sirve.
- Contraseñas de máquinas con bcrypt, 403 en rol insuficiente, Depends de machine_rt, bitácora registrada, WebSocket panel/dron con ConnectionManager (drone_ws_rt.py), CORS restringido, un solo MongoClient (db_bm.py), base SAMATI.
- pymongo ya no frena el WebSocket: las rutas que solo consultan Mongo son def (FastAPI las corre en otro hilo); en las async, Mongo va con asyncio.to_thread; lo que guardan los WebSockets pasa por Library/escritor_bm.py.
- Números que nunca se repiten (db_bm.siguiente_numero) en máquinas, bitácora, OTA, misiones, alertas y planes de misión. Ya no se renumera al borrar.
- Índices únicos (user.name, nombre y número de máquina, números de bitácora, OTA, misiones, alertas y mission_plans). Revisar duplicados: python -m Library.revisar_duplicados
- Telemetría del WebSocket guardada (hasta 5 Hz por dron) en machine_telemetry_data (time series si Mongo >= 5.0).
- Misiones, lecturas por waypoint y alertas con foto: Library/misiones_bm.py, Routers_BM/mission_rt.py, página panel_control/misiones/.
- El rol se vuelve a leer en la base en cada ruta con rol y en el WebSocket del panel (bajar de rol tiene efecto inmediato).
- response_model en rutas de usuarios y máquinas.
- Evidencia (fotos y videos) con límite de tamaño y tipo en la bitácora (aiofiles + filetype).
- 28-nov: mapa offline (GET /mapa/zonas, /mapas/samati.pmtiles con Range), planes de misión (/mission_plans con geocerca de 8 km, 122 m, 3-50 waypoints) y CORS para 127.0.0.1/localhost en cualquier puerto. Ver docs/mapa/contratos_mapa.md.
- 187 pruebas en API/tests (cd API && python -m pytest tests -q).

Pendiente:
- **Antes de volar el dron real:** la geocerca solo se revisa en el panel y en POST /mission_plans. El comando iniciar_mision por /ws (drone_ws_rt.check_mision) no revisa distancia, altura ni cantidad de waypoints, y el firmware enbedded/Dron no tiene geocerca. Decidir: que iniciar_mision lleve plan_number y la API lo valide con mapa_bm.validar_plan, y/o geocerca en el firmware respecto al despegue (docs/mapa/revision_fase2.md, M1).
- Renombrar campos mal escritos (onwer, hipothesis, segurity, shetings): después del 26-feb, porque requiere migrar documentos. Hoy: segurity en casi todos los routers, onwer en ingineer_log, shetings en sesion_panel.js.
- Enviar las alertas a Protección Civil fuera del panel (correo o mensajería): hoy solo se ven en el panel.
- Ruff: no hay configuración (ruff.toml o pyproject.toml) en el repo.
- phone_number debería ser str (base_model_bm.py: hoy es int | None).

Las "notas originales" de la revisión inicial ya están todas resueltas; quedan en el historial de git de este archivo.
