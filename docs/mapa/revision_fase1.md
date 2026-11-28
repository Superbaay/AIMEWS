# Revisión de la Fase 1 (R · revisor) — 28-nov-2026

**Veredicto: APROBADO CON CAMBIOS.** No hay hallazgos BLOQUEANTES. Hay 3 cambios MENORES que conviene hacer antes o durante la Fase 2 (M1–M3).
Todo lo de abajo lo corrí yo. No me basé en los informes de A, B ni C.

## Cómo se verificó
- API: `cd API && SAMATI_simulador/.venv/Scripts/python.exe -m pytest tests -q -p no:cacheprovider` → **185 passed** (antes 158, +27 de `test_mapa.py`).
- API de prueba en :8061 (`SAMATI_DB_NOMBRE=SAMATI_sim_mapa_r`, clave temporal en el scratchpad, OTA y alertas también en temporal) y sitio en :5561 (`python -m http.server`). Al final apagué los dos y borré la base `SAMATI_sim_mapa_r`.
- `curl -H "Range: bytes=0-15" -H "Origin: http://127.0.0.1:5561" :8061/mapas/cancun.pmtiles` → **206**, `content-range: bytes 0-15/3649666`, ACAO = origen del sitio. Con un origen ajeno no sale ACAO. `/mapa/zonas` y `/mission_plans` sin token → 401. Los intentos de path traversal (`/mapas/../../API/secret_key.txt`, también con `%2f` y `--path-as-is`) → 404.
- Playwright headless (`channel="chrome"`, SwiftShader) sobre `panel_control/mapa/index.html`, en 5 corridas: 1366 px y 360 px (móvil táctil) con PMTiles, `?dev=1`, API caída (:8099) y `api_url` por defecto (bloqueé :8001 para no tocar la API real). Script: `scratchpad/pw_mapa.py` y `pw_toque.py`.
- A desde cero: copié `descargar_mapa.ps1` al scratchpad y lo corrí con `-Destino` temporal → exit 0 en unos 10 s. El `cancun.pmtiles` salió con el mismo SHA256 que el de `sitio_web/mapas`. `fuentes/` y `sprites/` son idénticos (`diff -rq`).
- `npm pack` de maplibre-gl@6.18.0, pmtiles@4.5.0 y @protomaps/basemaps@5.7.2: la integridad sha512 coincide con LICENCIAS.md, y los archivos de `vendor/` son idénticos byte a byte (`cmp`) a los del tarball.

## Criterios "Terminado"
| Tarea | Criterio | Estado | Evidencia |
|---|---|---|---|
| A | `cancun.pmtiles` abre con `pmtiles show` | Cumple | spec v3, mvt, bounds -87.12,20.78 – -86.70,21.30, z0–15, version 4.15.2. `pmtiles verify` OK |
| A | README con comandos, versiones, tamaños y ODbL | Cumple | `SAMATI_mapas/datos/README.md` (3 649 666 B en z15, 2 119 503 B en z14, go-pmtiles 1.31.2, build 20261128, assets 028c18f) |
| A | El script corre de cero | Cumple | Corrida aislada en el scratchpad, salida idéntica (ver arriba) |
| B | Las pruebas previas siguen pasando y hay ≥ 12 nuevas (geocerca, círculo, [lon,lat], roles, Range) | Cumple | 185 passed. `test_mapa.py` cubre todas las categorías (líneas 63–325) |
| B | Range → 206 y CORS en `/mapas` | Cumple | curl en vivo + `test_mapa.py:299` |
| C | Carga sin errores en la consola | Cumple | Solo aparecen el ERR_FAILED de Google Fonts (lo bloqueé yo a propósito) y avisos de rendimiento de SwiftShader. Con la API caída sale un único `console.warn` y el fondo queda liso |
| C | Se ven las 3 capas con datos falsos | Cumple | 4 waypoints (el 4.º `invalido`), 3 zonas (amarilla/naranja/roja), dron con rastro. 71 capas base con PMTiles. Las etiquetas se dibujan con glyphs offline |
| C | Atribución visible | Cumple | Con PMTiles: "Protomaps \| © OpenStreetMap contributors". Con dev o fondo liso: "© OpenStreetMap contributors". `compact:false`, abajo a la derecha y dentro del contenedor, en 1366 y en 360 |
| C | Funciona en 360 px y en 1366 px | Cumple | `scrollWidth` = `innerWidth` (sin desborde horizontal) |
| C | Editor de waypoints | Cumple | Ratón: clic agrega (4→5), arrastre mueve, clic derecho borra (5→4). Con el editor apagado, el clic en una zona da "Alerta 3 · 0.80 m…" y no agrega punto. Táctil: el arrastre mueve y actualiza la tabla; mantener 800 ms borra (4→3) |

## Lista del revisor (plan §7)
- **Atribución OSM en todas las vistas:** cumple. En la Fase 1 solo existe la página de prueba, y la revisé en sus 4 modos de fondo.
- **`tile.openstreetmap.org` solo con `?dev=1`:** cumple. `grep -rn` sobre `sitio_web` y `API` → solo `mapa_samati.js:224`, dentro de `if (modo_dev)` (línea 220). En Playwright hubo 0 pedidos a OSM sin `dev` y 46 con `dev=1` (los bloqueé). Sin `dev`, el único dominio externo pedido fue fonts.googleapis.com (contrato §0.10).
- **Versiones fijadas y licencias en `SAMATI_mapas/LICENCIAS.md`:** cumple. Las sha512 se comprobaron contra npm.
- **[lon, lat]:** en Python cumple, porque `a_geojson` (`mapa_bm.py:59`) es la única conversión y `circulo_geojson` la usa. En JS hay dos conversiones sueltas (M2). El orden es correcto en ambas.
- **Archivos de otro dueño:** cumple. El diff actual de `drone_ws_rt.py`, `test_drone_ws.py` y `Control_dron/*` es idéntico al respaldo `AIMEWS_respaldo_antes_mapa_2026-11-28.patch` (`diff` sin líneas `index` → sin diferencias). `main.py` solo trae imports, `include_router`, el `mount` y el CORS (que es §0.9). `db_bm.py` solo trae la línea del índice. `.gitignore` lo cambió el coordinador. Los archivos de `enbedded/Dron` modificados hoy son de las 08:32, antes del respaldo (10:30).
- **Secretos:** cumple. Nada está commiteado (AIMEWS no tiene commits nuevos y SAMATI_mapas no tiene ninguno). `secret_key.txt` y `ota_deploy_key.txt` siguen ignorados. El grep de token/clave/password/secret en los archivos nuevos solo encuentra nombres de variables y la contraseña falsa de la prueba (`test_mapa.py:28`).

## Hallazgos
- **M1 · MENOR (bug):** un `NaN` o `Infinity` en el JSON de `home` o de un waypoint provoca un **500** en `POST /mission_plans` en lugar del 422. `mapa_bm.py:173-174` y `:179-180` meten el valor no finito en `valor`, y la respuesta JSON no se puede serializar. Lo reproduje con TestClient: `home_nan` → 500 y `wp_infinity` → 500. Con `altitude` NaN sí da 422, porque `valor` queda en None. Arreglo: poner `valor` = None (o el número solo si `es_numero`) en los errores de "coordenada", o usar `allow_inf_nan=False` en los modelos, y agregar una prueba. Dueño: B.
- **M2 · MENOR (contrato §3, única conversión en JS):** `mapa_samati.js:111` (`circulo_lng_lat` arma `[lon, lat]` a mano) y `:423` (`const punto = [lon, lat]`) no pasan por `a_lng_lat`. El orden es correcto, pero rompe la regla. Dueño: C.
- **M3 · MENOR (doc):** `SAMATI_mapas/datos/README.md` dice que el `.gitignore` de AIMEWS tiene `sitio_web/mapas/*.pmtiles`. La regla real es `sitio_web/mapas/*` + `!LEEME.md` (`.gitignore:42-43`). Dueño: A.
- I1 · info: `API/.env` no existe (contrato §5). No afecta, porque el valor por defecto es 40 (`mapa_bm.py:25`).
- I2 · info: Pydantic acepta `"latitude": true` (como 1.0) y `"21.16"` como texto. La geocerca lo frena y no causa daño.
- I3 · riesgo (§0.9, decisión válida): el CORS acepta cualquier `http://127.0.0.1|localhost:<puerto>` con `allow_credentials`. Hoy no hay riesgo, porque la API no lee cookies (grep de "cookie" en API: solo un comentario).
- I4 · info: en la página de prueba a 1366×768, la atribución queda dentro del mapa pero bajo el pliegue (y = 758–800). Para D y E: dar al mapa un alto que entre en la ventana.
- I5 · [NO VERIFICADO]: de dónde salen `vendor/pmtiles@4.5.0/LICENSE` y `vendor/protomaps-basemaps@5.7.2/LICENSE.md`, porque los tarballs de npm no traen esos archivos (probablemente vienen de GitHub). Tampoco lo probé en pmtiles.io (alcanza con `pmtiles show`), ni en un navegador con GPU real ni con el cable desconectado (eso es de F).

## Pedidos al coordinador
1. Pedir a B el arreglo de M1 con su prueba, y a C el de M2. Ninguno bloquea empezar la Fase 2.
2. Pedir a A que corrija la línea del `.gitignore` en su README (M3).
3. Opcional: crear `API/.env` con `MAPA_RADIO_ZONA_M=40`, o anotar en el contrato que es opcional.
