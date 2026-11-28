# Revisión de la Fase 2 (R · revisor): 28-nov-2026

**Veredicto: APROBADO CON CAMBIOS.** No encontré nada BLOQUEANTE para cerrar la fase. Hay 4 hallazgos MENORES (M1–M4). M1 es un riesgo de seguridad que **bloquea volar el dron real**, pero no bloquea cerrar esta fase.
Todo lo de abajo lo corrí yo; no me basé en los informes de D, E y F. El navegador fue siempre headless. Mis servidores usaron los puertos 8071/5571 y la base `SAMATI_sim_mapa_r2`, y al terminar apagué los servidores y borré la base. No toqué 8001 ni 5500: en el navegador aborté todo pedido a :8001 y hubo 0.

## Cómo se verificó
- **Suite de la API:** `cd AIMEWS/API && SAMATI_simulador/.venv/Scripts/python.exe -m pytest tests -q -p no:cacheprovider` → **186 passed**, 1 warning de anyio, 4.9 s.
- **e2e de F:** `cd SAMATI_simulador && .venv/Scripts/python.exe -m pytest pruebas -q` → **3 corridas, 4 passed en cada una** (60.9 s, 61.3 s y 61.1 s; ninguna falló). Lo que informa la primera corrida (`-s`):
  - marcador a 20.9 Hz con red y 11.2 Hz sin red;
  - el plan de 3 waypoints se guarda (#1 y #2) y el simulador responde `iniciada` con 4 waypoints;
  - la misión aparece en `/missions` con `creada_por` = el usuario del panel;
  - el marcador se desplazó 8.3 m y 9.8 m, con un rastro de 94 y 39 puntos;
  - la alerta se dibuja como zona en 9.1 s, sin recargar la página;
  - el fondo es PMTiles (respuestas 206) y no hubo ningún pedido a OSM. Sin red, el único pedido bloqueado fue a fonts.googleapis.com (contrato §0.10).
- **Script propio** `scratchpad/r2/r2_headless.py` (Playwright con `channel=chrome` y headless). Sembré 3 alertas de 0.20, 0.45 y 0.80 m y recorrí `misiones/` y la pestaña Mapa de `Control_dron/`, a 1366×768 y a 360×740 (táctil).
- **Paridad de la validación:** comparé `validar_plan_mision`, extraído de `mapa_vivo.js:27-86` y corrido en Node 24, con `mapa_bm.validar_plan` en Python 3.12. Usé 403 casos: geocerca, el borde exacto de 457 m, altitud 0, 122, 122.0001, -3, null y ausente, coordenadas fuera de rango, home inválido, y 50 y 51 waypoints. Hubo 1024 errores esperados y **0 diferencias** en indice, campo, mensaje y valor.
- **Dueños:** reconstruí el estado previo al mapa (`git show HEAD:<archivo>` + `git apply AIMEWS_respaldo_antes_mapa_2026-11-28.patch`) y lo comparé con el actual con `diff -u --strip-trailing-cr`.

## Criterios "Terminado"
| Tarea | Criterio | Estado | Evidencia |
|---|---|---|---|
| D | El marcador se mueve a la frecuencia de la telemetría (≥ 1 Hz) | Cumple | e2e: `#estado_posicion` marcó 20.9 Hz y 11.2 Hz. `mapa_vivo.js:273-312` llama a `capa_dron_actualizar` (setData) en cada mensaje |
| D | Un waypoint fuera de la geocerca se marca en rojo y no se envía | Cumple | Headless, en los 2 tamaños: el waypoint 4, a 600 m, queda con la fila `fila_waypoint_invalido` y el punto en estado `invalido`; aparece el error "El waypoint 4 está a 600 m del home (máx. 457 m)"; Guardar y Enviar quedan desactivados; `mission_plans` sigue en 0. Al quitarlo, el plan se guarda (#1 y #2) |
| D | La misión aparece en `/missions` | Cumple | e2e: `/missions/{n}` trae los mismos waypoints que el plan, `tipo` seco y `total_waypoints` 3 |
| E | Cada alerta pendiente se ve como zona con su profundidad | Cumple | Headless: 3 zonas `(1, 0.2)`, `(2, 0.45)` y `(3, 0.8)`, con fill `step` en #f2c46b / 0.3 #ff9f5a / 0.6 #ff8a78 (contrato §3). El clic en la zona abre "Alerta #2 · 45 cm · … radio 40 m" |
| E | Al atenderla en el panel desaparece del mapa sin recargar | Cumple | Clic en "Atendida" del detalle: en 0.41 s las zonas pasan a `[1, 3]`, la página no se recargó y en la base quedó `estado` = atendida (`misiones/main.js:125-140`) |
| F | Pasa 3 veces seguidas con el simulador local | Cumple | Las 3 corridas de arriba |
| F | …y también con el cable de red desconectado | **Pendiente (Baay)** | La variante `sin_red` la simula Playwright con `route.abort`. La prueba con el cable desconectado de verdad está descrita en `pruebas/README.md` (sección "Prueba REAL") y no se ha hecho (M2) |

## Lista del revisor
- **Atribución OSM en todas las vistas:** cumple. En `misiones/` y en `Control_dron/` (pestaña Mapa), a 1366 y a 360, el texto es "Protomaps | © OpenStreetMap contributors", no compacto, visible, dentro del contenedor y abajo a la derecha. En `misiones/` a 360×740 queda bajo el pliegue: se ve al desplazarse (I2). La página de prueba `mapa/` no cambió desde la Fase 1.
- **`tile.openstreetmap.org` solo con `?dev=1`:** cumple. `grep -rn` en sitio_web, API y pruebas → solo `mapa_samati.js:225`, dentro de `if (modo_dev)` (`:221`, `modo_dev` en `:32`). En el navegador hubo 0 pedidos a OSM, en el e2e y en mi script.
- **Versiones y licencias en `SAMATI_mapas/LICENCIAS.md`:** cumple. La Fase 2 no agregó librerías: D y E cargan las mismas `vendor/` fijadas (`Control_dron/index.html:11,688-691`).
- **[lon, lat]:** cumple. En `mapa_vivo.js` (`:303`, `:611`, `:653`) y en `misiones/main.js` (`:337`) toda conversión pasa por `a_lng_lat`. `misiones/main.js:188` usa `geometry.coordinates` tal como viene del GeoJSON, sin convertir. Los únicos lng/lat sueltos son lecturas de `evento.lngLat` hacia `{latitude, longitude}` (`mapa_vivo.js:262`), en la dirección contraria. El e2e comprueba el orden de los puntos (< 3 m del clic).
- **Archivos de otro dueño:** cumple.
  - **Control_dron:** respecto del estado del respaldo, `main.js` tiene +34 líneas y 0 quitadas, `styless.css` +123 y 0, e `index.html` +131 y 2. Las 2 líneas quitadas son solo cambios de versión de caché (`styless.css?v=8`→`9` y `main.js?v=6`→`7`). Es decir, D solo agregó.
  - **Archivos del plan del dron:** `drone_ws_rt.py` y `test_drone_ws.py` son idénticos al respaldo. `main.py` y `db_bm.py` solo traen lo de B y §0.9, con fecha 10:33–10:46, antes de la Fase 2.
  - **Desde las 10:57:** en AIMEWS solo cambiaron `Control_dron/*` y `misiones/*` (`find -newermt`), y en el simulador solo `pruebas/*`. Los cambios de `.gitignore`, `README.md` y `LEEME.md` del simulador son del 18-nov.
- **Secretos:** cumple.
  - No hay commits nuevos: el HEAD de AIMEWS sigue en 6d00bcf y el del simulador en 15327ce.
  - `git ls-files | grep secret|.env|clave|ota_deploy|.pem|.key` → nada. `git check-ignore` confirma que `secret_key.txt`, `ota_deploy_key.txt` y `cancun.pmtiles` están ignorados.
  - El grep de password/secret/token/clave con un literal en los archivos nuevos → nada.
  - El e2e genera las claves al azar en un directorio temporal y las borra (`conftest.py:150-176, 213-215`).

## Seguridad: envío de `iniciar_mision`
- **La validación del cliente coincide con `mapa_bm.validar_plan`:** 0 diferencias en 403 casos (ver arriba). Las constantes son 457 / 122 / 3 / 50 / 80 (`mapa_vivo.js:28-32` = `mapa_bm.py:26-30`), y la haversine es la misma, con R = 6 371 000.
- **No se puede enviar un plan inválido desde la interfaz:**
  - `motivo_bloqueo` (`mapa_vivo.js:430-445`) exige máquina, enlace, 0 errores del cliente, 0 errores de la API, **el plan guardado con la misma firma** (home + waypoints, `:178-185`; o sea, la API ya lo aceptó), que el dron admita `iniciar_mision`, que esté armado y que esté a ≤ 457 m del home.
  - Cualquier edición llama a `plan_cambiado`, que recalcula y cancela la confirmación (`:339-348`).
- **No se puede enviar sin confirmación:**
  - El botón solo abre el diálogo (`:468-480`), que caduca a los 15 s.
  - El envío real solo sale de "Sí, enviar" (`:482-497`), que vuelve a revisar el bloqueo y la máquina y manda la lista congelada al pedir la confirmación.
  - No hay otro `iniciar_mision` en la página (`grep`: `main.js:106` es la etiqueta y `:713` la respuesta).

## Hallazgos
- **M1 · MENOR (riesgo de seguridad; dueño: coordinador o plan del dron; BLOQUEA volar el dron real):** la geocerca solo se hace cumplir en el navegador y en `POST /mission_plans`. El comando `iniciar_mision` por `/ws` pasa por `drone_ws_rt.check_mision`/`check_point`, que solo revisan la forma y los rangos: no revisan distancia, altura ≤ 122 m ni cantidad. Un cliente del panel autenticado que no use esta página puede mandar cualquier ruta. Además, `grep -rniE "geocerca|geofence|457"` en `enbedded/Dron` (archivos .c, .h y .md) no encuentra nada, así que el firmware tampoco tiene geocerca. El comentario de `mapa_vivo.js:19-21` ("su geocerca usa su propio punto de despegue") es inexacto. Propuesta: que `check_mision` aplique `mapa_bm.validar_plan` (exigiendo `plan_number` o `home`) y/o que el firmware tenga geocerca, antes de cualquier vuelo real (plan §9).
- **M2 · MENOR (criterio F pendiente; dueño: Baay):** falta la corrida con el cable de red desconectado de verdad, 3 veces (`pruebas/README.md`, sección "Prueba REAL"), y anotar el resultado en la bitácora.
- **M3 · MENOR (D):** sin fix GPS se permite enviar sin comprobar la distancia dron–home (`mapa_vivo.js:441` exige `posicion_dron`). Conviene bloquear el envío sin fix, o al menos avisarlo en la confirmación.
- **M4 · MENOR (D, ya marcado [NO VERIFICADO]):** el rumbo del marcador sale de `acelerometer_gyroscope.yaw_angle` (`mapa_vivo.js:292-293`). Si ese ángulo no es absoluto (respecto del norte), la flecha engaña. Hay que confirmarlo en la placa o mostrarlo como "rumbo relativo".
- I1 · info: en el Mongo local quedó la base `SAMATI_sim_mapa_c` (de C, Fase 1). No la borré porque no es mía.
- I2 · info: en `misiones/` a 360×740, el mapa mide como mínimo 360 px (`misiones/styless.css:76`), así que la atribución queda bajo el pliegue hasta desplazarse. Sigue visible dentro del mapa.
- I3 · info: E también dibuja los waypoints de la misión elegida ("Ver en mapa", `misiones/main.js:324-342`). Solo lo revisé en el código; no lo probé en el navegador.

## Pedidos al coordinador
1. M1: decidir con Baay dónde se hace cumplir la geocerca del lado del servidor y/o del firmware antes de volar. Corregir el comentario de `mapa_vivo.js:19-21` (dueño: D).
2. M2: que Baay corra el e2e 3 veces con el cable desconectado y anote los resultados.
3. M3 y M4 (dueño: D): se pueden hacer después de cerrar la fase.
