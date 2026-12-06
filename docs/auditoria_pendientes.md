# Auditoría de seguridad y lógica de SAMATI — pendientes (6-dic-2026)

Rondas independientes: app R1–R10, firmware real R1–R7. La última de cada una cerró **sin BLOQUEANTE ni ALTO**.
Informes completos (scratchpad de la sesión, temporal): auditoria_r10_app.md, auditoria_r7_firmware.md.

## App (R10)
Corregidos: R10A-01 (/salud con caché de 2 s y una consulta a la vez), R10A-08 (enteros gigantes).
Pendientes:
- R10A-02 MEDIO: enbedded/tools/calibrar_motores_camara.py valida DESARMADO/banco con la telemetría de otro dron.
- R10A-03 BAJO: un "pid" del firmware con un eje null se descarta entero (drone_ws_rt.py ~666).
- R10A-04 BAJO: credenciales_dron.py generar falla si SAMATI_CRED_DIR está en otra unidad (os.replace desde %TEMP%).
- R10A-05 BAJO: dos subidas de evidencia simultáneas: una se pierde y deja archivo huérfano.
- R10A-06 BAJO: token de Telegram con "\r" al final aparece en GET /alerts (solo si se copió mal).
- R10A-07 BAJO: el lanzador abre el túnel a una API de prueba en :8001 que no cambió SAMATI_DB_NOMBRE.
- R10A-09 BAJO: mensaje "ota" y version del dron sin validar → /ota/status y /ota/deploy dan 500.

## Firmware real (R7, enbedded/Dron)
- R7F-01 MEDIO: baro congelado con ruido mínimo o puerto tapado pasa como "sano".
- R7F-02 MEDIO: el baro solo se exige al armar; si muere antes de despegar, despega.
- R7F-03 MEDIO: sin flotar aprendido, la bajada fija parte del acelerador del piloto (puede subir 13–54 m).
- R7F-04 MEDIO: toque sin baro real = mediana 4.4 m/s, máx. ~10.8 m/s (ya corregido en PROTOCOLO.md).
- R7F-05 MEDIO: una falla de 0.4 s del baro en failsafe lo deja en bajada fija.
- R7F-06 MEDIO: Kalman en órbita sostenida 12–38° de error → ajustar con registro de vuelo (PROTOCOLO.md).
- R7F-07..10 BAJO: deriva térmica con acelerómetro descalibrado, NaN apaga la confianza adaptativa,
  "from" vacío en el aviso de abortar ajeno, rangos NVS del Kalman.

## En la placa (por USB)
1. `idf.py -p COMx flash` y `python enbedded/tools/credenciales_dron.py grabar COMx` (la clave de la máquina ya se rotó).
2. Prueba sin hélices: failsafe, vibración por eje, baro; registro de vuelo para el Kalman.
3. Cambiar las contraseñas del WiFi (iban en claro en firmwares viejos) y regenerar cred.bin.
