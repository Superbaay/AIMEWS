# Estado al 4-dic-2026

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
- 4-dic (P1) Geocerca antes de volar: iniciar_mision por /ws exige plan_number (plan guardado en /mission_plans, revalidado con mapa_bm.validar_plan; los waypoints los pone la API) o modo banco {"demostracion": true} sin waypoints, y revisa con telemetría reciente con fix GPS que el dron esté dentro de geocerca_radio_m del home (drone_ws_rt.check_mision / check_drone_position). También en el panel (plan_mision.js), en el simulador (control.py, enlace_api.py) y en el firmware (enbedded/Dron: armado.c, vuelo_estado.c, tarea_vuelo.c; geocerca respecto al despegue).
- 4-dic (P2) Nombres corregidos: campos owner (antes onwer) en engineer_log, evidence[] y ota_firmware; hypothesis (antes hipothesis); módulo Library/security_bm.py (antes segurity_bm.py, sin shim) y su variable security; router Routers_BM/engineer_log_rt.py (antes enginer_log_rt.py; las rutas HTTP /engineer_log/... no cambian); carpetas del panel machine_settings, user_settings y engineer_log (antes machine_shetings, user_shetings, ingineer_log). Compatibilidad: base_model_bm lee los dos nombres (AliasChoices) y escribe solo los nuevos; el panel lee owner ?? onwer; las carpetas viejas solo tienen un index.html que redirige a la nueva conservando el #fragmento (panel_control/redirigir_carpeta.js + meta refresh). Migración de la base: python -m Library.migrar_campos (ver Pendiente).
- 4-dic (P3) Alertas fuera del panel: Library/notificaciones_bm.py manda la alerta por correo (SMTP con STARTTLS) y/o bot de Telegram. Apagado por defecto: se activa con API/notificaciones.json (copia de API/notificaciones.ejemplo.json, en .gitignore) o variables SAMATI_SMTP_* / SAMATI_TELEGRAM_*. Estado en GET /notificaciones/estado (solo O5-1).
- 4-dic (P4) Ruff: ruff.toml en AIMEWS y en SAMATI_simulador (python -m ruff check . da 0 avisos).
- 4-dic (P5) phone_number es str (base_model_bm: telefono_guardado / telefono_nuevo, solo dígitos con "+" opcional); los int viejos se leen como texto y migrar_campos los convierte en la base.
- 331 pruebas en API/tests (cd API && python -m pytest tests -q), 4 de ellas de la migración con mongomock (tests/test_migrar_campos.py).

Pendiente (acciones del usuario):
- **Migrar la base SAMATI** (una vez, con la API ya actualizada):
  1. Respaldo: mongodump --db SAMATI --out respaldo_SAMATI_AAAAMMDD (se restaura con mongorestore --drop respaldo_SAMATI_AAAAMMDD).
  2. Desde la carpeta API: python -m Library.migrar_campos (simulacro, solo muestra conteos) y luego python -m Library.migrar_campos --aplicar.
  3. Volver a correr python -m Library.migrar_campos: todos los conteos deben salir en 0 (es idempotente). Necesita MongoDB >= 4.2 (update con pipeline para evidence[]).
- Configurar las notificaciones: copiar API/notificaciones.ejemplo.json a API/notificaciones.json y poner SMTP y/o bot de Telegram (o las variables SAMATI_SMTP_* / SAMATI_TELEGRAM_*). Sin eso siguen apagadas.
- Rotar las contraseñas del WiFi y de la máquina del dron: ya viajaron dentro de .bin de firmware anteriores.
- Grabar la partición cred por USB con las credenciales nuevas.
- Generar la clave de firma OTA (y guardarla fuera del repo).
- Reiniciar la API para que tome todos los cambios (lanzador_aimews).
- Probar en la placa, SIN hélices: el vigía de los ESC, una OTA real y el corte de WiFi (failsafe).
- Decidir brazo_barra_mm en SAMATI_cad/parametros.yaml: hoy 3.4 y los cálculos piden >= 4.2.

Historial de nombres (para buscar en commits viejos): onwer -> owner, hipothesis -> hypothesis, segurity_bm -> security_bm, enginer_log_rt -> engineer_log_rt, machine_shetings / user_shetings / ingineer_log -> machine_settings / user_settings / engineer_log.

Las "notas originales" de la revisión inicial ya están todas resueltas; quedan en el historial de git de este archivo.
