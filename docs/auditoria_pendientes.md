# Auditoría de seguridad y lógica de SAMATI — pendientes (6-dic-2026)

Rondas independientes: app R1–R10, firmware real R1–R7. La última de cada una cerró **sin BLOQUEANTE ni ALTO**.
Informes completos (scratchpad de la sesión, temporal): auditoria_r10_app.md, auditoria_r7_firmware.md.

## App (R10)
Todos corregidos (sin pendientes de la app):
- R10A-01: /salud con caché de 2 s y una consulta a la vez.
- R10A-02: calibrar_motores_camara.py solo usa telemetría y eventos de la máquina elegida; sin telemetría reciente
  (≤ 3 s), DESARMADA y en banco de ESE dron no manda probar_motor (se revisa antes de cada motor).
- R10A-03: el "pid" del dron se limpia eje por eje: eje conocido en null se reenvía como null (el panel conserva la
  pestaña), ejes desconocidos/inválidos se quitan, "error" llega como texto ≤ 200; sin ejes y sin error se descarta.
- R10A-04: credenciales_dron.py generar arma el binario en una carpeta temporal dentro de la carpeta privada.
- R10A-05: evidencia con actualización atómica ($set [] solo si es null y luego $push); si falla, se borra el archivo.
- R10A-06: tokens/secretos recortados; token de Telegram validado (<id>:<clave>, si no, Telegram apagado);
  _limpiar_error tapa repr/URL-encoding del secreto y cualquier /bot…; GET /alerts, /missions/{n}, PATCH de alerta y
  POST /notificar solo devuelven el tipo de error.
- R10A-07: el lanzador marca "conflicto" una API con SAMATI_* de prueba (aunque no cambie SAMATI_DB_NOMBRE) y no abre
  el túnel si en :5500 no corre servidor_sitio.py.
- R10A-08: enteros gigantes.
- R10A-09: "ota" del dron por lista blanca (estado/version/version_actual ≤ 32, porcentaje 0..100, detalle/error ≤ 200);
  version del estado_dron solo texto ≤ 32; version_tupla acotada (4 partes de ≤ 6 cifras). /ota/status y /ota/deploy
  ya no dan 500.
- Notas menores: rotar --maquina X sobre el archivo de Y guarda la contraseña de Y en maq_pass_anteriores (nuevo
  'recuperar --maquina Y'); decodeURIComponent con try en sitio_web/main.js; lecturas obj[clave] con Object.hasOwn
  (Control_dron, ota, user_settings); cambiar_ejes_pid compara con los ejes filtrados.
Pruebas: API/tests/test_auditoria_r10.py, test_auditoria_r10_herramientas.py, sitio_web/pruebas/r10_correcciones.test.mjs,
lanzador_aimews/pruebas_lanzador.py (r10a07_*).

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
