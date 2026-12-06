# Contratos del mapa SAMATI (Fase 0)

Fuente: `Documents/SAMATI/planes/SAMATI_Plan_Mapas_Rutas.md` (fuera del repo). Escribe SOLO el coordinador.
Ningún subagente edita este archivo: si necesita un cambio, lo pide en su informe final.
Fecha: 28-nov-2026. Sin cálculo de rutas terrestres.

## 0. Decisiones del coordinador (desviaciones del plan, con motivo)

1. **Sin worktrees ni ramas por subagente.** AIMEWS tiene cambios sin commit del plan del dron
   (Control_dron, drone_ws_rt.py, enbedded/Dron). Un worktree nace del último commit y NO los tendría,
   e integrar ramas exige commits, que en AIMEWS hace solo Baay. Se trabaja en el mismo árbol con la
   regla "un dueño por archivo" (§6), que evita choques igual. Respaldo previo:
   `Cloudcode/AIMEWS_respaldo_antes_mapa_2026-11-28.patch`.
2. **Pruebas de la API** con `SAMATI_simulador/.venv` (Python 3.12.15), que ya tiene las deps de la API;
   se le agregaron mongomock, pytest-timeout y playwright. Base: 158 pruebas pasando (el plan decía 79).
   Comando: `cd API && ../../SAMATI_simulador/.venv/Scripts/python.exe -m pytest tests -q -p no:cacheprovider`
3. Los recursos estáticos del mapa (fuentes, sprites, estilo) se piden al MISMO servidor del sitio (rutas
   relativas a `mapa_samati.js`); solo el `.pmtiles` se pide a la API, porque necesita Range (206).
4. `SAMATI_mapas/LICENCIAS.md` lo escribe el coordinador con los datos que reporten A y C.
5. **bbox corregido (pedido de A):** `-87.12,20.78,-86.70,21.30`. El del plan (`-87.05,20.95,-86.70,21.30`) dejaba fuera
   Puerto Morelos y el oeste de Benito Juárez. Zoom máximo 15 (3.5 MiB medidos).
6. **Todo `sitio_web/mapas/` fuera de git** (salvo `LEEME.md`): las fuentes son ~11 MB en 770 archivos y se regeneran
   con el mismo script que el `.pmtiles`.
8. **Carga de MapLibre (pedido de C):** maplibre-gl 6.18.0 solo se publica como módulo ES (`.mjs`). `mapa_samati.js`
   sigue siendo un script clásico con las funciones globales del §3, carga MapLibre con `import()` y publica la promesa
   global **`mapa_samati_listo`**. Las páginas crean el mapa con `mapa_samati_listo.then(() => crear_mapa(...))`.
   Sin WebGL, `crear_mapa` muestra un aviso en el contenedor y devuelve `null`; las `capa_*` aceptan `null`.
   Extras: `opciones.api_url` (solo la página de prueba), evento `samati_fondo` en el contenedor
   (`pmtiles | osm_dev | liso`), con el editor activo el clic NO dispara `al_clic` de zonas, y tras editar se
   borran los `invalidos` (quien recibe `al_cambiar` los recalcula y vuelve a dibujar). Orden de carga: ver el
   encabezado de `mapa_samati.js`.
9. **CORS:** `main.py` acepta además `http://127.0.0.1:<cualquier puerto>` y `http://localhost:<puerto>` (el JWT va
   en cabecera, no en cookies). Lo cambió el coordinador para el e2e (:5512).
10. Google Fonts (Sora/IBM Plex) sigue saliendo a internet como en el resto del sitio; sin red, el navegador usa
   fuentes de respaldo y el mapa funciona igual. Vendorizar esas fuentes queda fuera de este plan (riesgo anotado).
11. `GET /missions` (lista) NO trae `waypoints` (la proyección los excluye): se leen de `GET /missions/{number}` (nota de F).
12. **Mapa más grande (28-nov, pedido de Baay):** el archivo se llama `samati.pmtiles` (antes `cancun.pmtiles`) y por
   defecto cubre la península de Yucatán (-92.50,17.80,-86.70,21.70, z15, 78 MB); `mapa_info.json` trae la fecha de OSM.
7. **Mount `/mapas` con la subclase `mapa_rt.archivos_mapa`** (pedido de B): con `check_dir=False`, Starlette 0.52.1 da 500
   mientras falte la carpeta; la subclase responde 404 con CORS y empieza a servir en cuanto existe, sin reiniciar.

## 1. Rutas de archivos y URLs

| Recurso | Archivo en disco | URL |
|---|---|---|
| Teselas | `sitio_web/mapas/samati.pmtiles` (fuera de git) | `{api_url}/mapas/samati.pmtiles` (StaticFiles, Range → 206) |
| Fuentes (glyphs) | `sitio_web/mapas/fuentes/{fontstack}/{inicio}-{fin}.pbf` | `{base_mapas}/fuentes/{fontstack}/{range}.pbf` |
| Sprites | `sitio_web/mapas/sprites/v4/{sabor}.json`, `.png`, `@2x.json`, `@2x.png` | `{base_mapas}/sprites/v4/{sabor}` |
| Librerías | `sitio_web/vendor/<paquete>@<versión>/...` | relativas a la página |

- `base_mapas` = carpeta `sitio_web/mapas/` resuelta desde la URL de `mapa_samati.js`
  (`new URL('../mapas/', document.currentScript.src)`), así funciona en :5500, en el túnel y en el e2e.
- `api_url` sale de `sitio_web/main.js` (variable global `api_url`).
- Sabor del basemap de Protomaps: **`dark`** (cuadra con el azul marino del sitio). Idioma de etiquetas: `es`.
- `?dev=1` en la URL de la página: el fondo usa teselas raster de `https://tile.openstreetmap.org/{z}/{x}/{y}.png`
  (solo desarrollo). Sin `?dev=1` NUNCA se pide nada fuera de `api_url` y del propio sitio.
- Si `samati.pmtiles` no existe o la API no responde, el mapa muestra fondo liso (`--color_fondo`) y las capas
  igual funcionan; se avisa una vez en consola con `console.warn`.

## 2. API

Constantes (en `API/Library/mapa_bm.py`, se pueden sobreescribir con variables de entorno):

| Constante | Valor | Variable |
|---|---|---|
| `radio_zona_m` | 40 | `MAPA_RADIO_ZONA_M` |
| `geocerca_radio_m` | 8000 | — (decisión de Baay del 28-nov-2026; antes 457 m de la NOM-107) |
| `altura_max_m` | 122 | — (NOM-107) |
| `min_waypoints` | 3 | — (meta del Anexo) |
| `max_waypoints` | 50 | — (decisión del coordinador: tope razonable para el dron) |

Distancia: **haversine** con R = 6 371 000 m, igual en Python y en JS (el cliente debe dar el mismo resultado).

### 2.1 `GET /mapa/zonas` (rol ≥ 3)
GeoJSON `FeatureCollection`. Una `Feature` por alerta con `estado == "pendiente"` y `latitud`/`longitud` numéricos.
Polígono = círculo de 16 lados (anillo CERRADO: 17 posiciones, la última igual a la primera), cada posición `[lon, lat]`.
```json
{"type":"FeatureCollection","features":[{"type":"Feature",
  "geometry":{"type":"Polygon","coordinates":[[[-86.85,21.16], "…", [-86.85,21.16]]]},
  "properties":{"alerta":12,"profundidad_m":0.34,"umbral_m":0.20,"radio_m":40,
                "date":"2026-11-28T15:00:00+00:00","machine":"sim_01","mission_number":7,
                "tiene_foto":true,"latitude":21.16,"longitude":-86.85}}]}
```
`date` en ISO 8601. `latitude`/`longitude` = centro (con nombre, para mostrarlo sin convertir).
Funciones en `mapa_bm.py`: `circulo_geojson(lat, lon, radio_m, lados=16)` (dlat = r/111320,
dlon = r/(111320·cos(lat))), `a_geojson(latitude, longitude) -> [lon, lat]` (única conversión en Python),
`zonas_activas() -> dict`, `distancia_m(a, b)`, `validar_plan(home, coordinates_list) -> list[dict]`.

### 2.2 Planes de misión (colección `mission_plans`, índice único en `number`)

| Método y ruta | Rol | Respuesta |
|---|---|---|
| `POST /mission_plans` | ≥ 4 | 201 + plan guardado |
| `GET /mission_plans` | ≥ 3 | lista, del más nuevo al más viejo (`limit` 1–500, por defecto 100) |
| `GET /mission_plans/{number}` | ≥ 3 | plan o 404 |
| `DELETE /mission_plans/{number}` | ≥ 4 | 204 o 404 |

Cuerpo de `POST`:
```json
{"nombre":"Av. Kabah seco","home":{"latitude":21.16,"longitude":-86.85},
 "coordinates_list":[{"latitude":21.161,"longitude":-86.851,"altitude":12}]}
```
Plan guardado = cuerpo + `{"number": n, "creado_por": "<usuario>", "date": "<ISO>"}` (sin `_id`).
`nombre`: 1–80 caracteres tras quitar espacios. `altitude` opcional; si viene: 0 < altitude ≤ 122.
latitude ∈ [-90, 90], longitude ∈ [-180, 180].

Validación (422). `detail` es una LISTA de errores y cada uno tiene esta forma:
```json
{"detail":[{"indice":4,"campo":"distancia","mensaje":"El waypoint 5 está a 8200 m del home (máx. 8000 m)","valor":8200.3}]}
```
`campo` ∈ `"distancia" | "altitude" | "cantidad" | "coordenada" | "nombre"`; `indice` = posición 0-based en
`coordinates_list`, o `null` si el error es del plan entero (cantidad, nombre). Los errores de forma que detecta
Pydantic antes (tipos, campos faltantes) pueden salir con el formato estándar de FastAPI: el cliente debe tolerar ambos.

### 2.3 `/mapas` estático
`app.mount("/mapas", StaticFiles(directory=<AIMEWS>/sitio_web/mapas, check_dir=False))`: Range → 206,
CORS con la configuración que ya tiene `main.py` (el middleware cubre el mount). Sin token: son datos públicos de OSM.

## 3. Frontend: `sitio_web/panel_control/mapa_samati.js` (+ `mapa_samati.css`)

Funciones GLOBALES (sin módulos), snake_case. Requiere cargar antes `vendor/` (maplibre-gl, pmtiles y lo que haga falta
para el estilo) y `../main.js` (para `api_url`). Todas aceptan ser llamadas antes de que cargue el estilo
(se encolan hasta el evento `load`).

```
a_lng_lat({latitude, longitude}) -> [lon, lat]                 // ÚNICA conversión en JS
distancia_m(a, b) -> metros                                    // haversine R = 6 371 000
crear_mapa(id_contenedor, {centro: {latitude, longitude}, zoom}) -> mapa   // maplibregl.Map
capa_dron_actualizar(mapa, machine, {latitude, longitude, heading?})
    // un marcador por machine (capa GeoJSON de símbolo/círculo, rotado con heading en grados, 0 = norte)
    // + rastro: últimos 300 puntos por machine (LineString). Coordenadas no numéricas o (0,0): se ignoran.
capa_dron_limpiar(mapa, machine?)                              // borra marcador y rastro (todos si no hay machine)
capa_waypoints_dibujar(mapa, coordinates_list, {editable=false, al_cambiar=null, invalidos=[], geocerca=null})
    // puntos numerados 1..n unidos por línea. invalidos = índices 0-based pintados con --color_error.
    // editable: clic en el mapa = agrega al final; arrastrar = mueve; clic derecho (o mantener 600 ms en táctil)
    //           sobre un punto = lo borra. Tras cada cambio llama al_cambiar(nueva_lista) con objetos
    //           {latitude, longitude, altitude?} (conserva altitude del punto movido).
    // geocerca = {home: {latitude, longitude}, radio_m}: dibuja el home y el círculo de la geocerca.
capa_zonas_dibujar(mapa, feature_collection, {al_clic=null})
    // relleno + borde coloreado por properties.profundidad_m; al_clic(properties) al hacer clic en una zona
```
Una sola instancia de cada capa por mapa: llamar otra vez a una función `capa_*_dibujar` REEMPLAZA sus datos
(`setData`), no agrega capas nuevas. IDs de fuentes/capas con prefijo `samati_`.

Color por profundidad (`profundidad_m`): `< 0.30` → `#f2c46b` (--color_alerta), `0.30–0.60` → `#ff9f5a`,
`≥ 0.60` → `#ff8a78` (--color_error). Opacidad del relleno 0.35. (Decisión del coordinador; ajustable.)

Atribución SIEMPRE visible abajo a la derecha: "© OpenStreetMap contributors" (+ "Protomaps" con PMTiles).

Página de prueba: `sitio_web/panel_control/mapa/index.html` + `main.js`, con datos falsos de este contrato
(centro Cancún 21.1619, -86.8515, zoom 13), sin login, y `?dev=1` para teselas OSM.

## 4. Telemetría que usa el mapa en vivo (ya existe, no se cambia)
Mensajes del WS `/ws` del panel con `gps.latitude`, `gps.longitude`, `gps.altitude` (ver
`panel_control/Control_dron/main.js`, función `pintar_telemetria`). El rumbo, si existe, sale de la telemetría
de vuelo; si no hay rumbo, el marcador va sin rotar.

## 5. Configuración
`API/.env` (fuera de git): `MAPA_RADIO_ZONA_M=40`. La API lo lee con `os.environ` (no se agrega python-dotenv).

## 6. Dueños de archivos

| Id | Escribe | Solo lee |
|---|---|---|
| Coordinador | este archivo, `.gitignore` de AIMEWS, `SAMATI_mapas/README.md`, `.gitignore`, `LICENCIAS.md` | todo |
| A datos_mapa | `SAMATI_mapas/datos/*` (script, README, binario/descargas en carpetas ignoradas), `AIMEWS/sitio_web/mapas/` (pmtiles, fuentes, sprites) | resto |
| B api_mapa | `API/Library/mapa_bm.py`, `API/Routers_BM/mapa_rt.py`, `API/Routers_BM/mission_plan_rt.py`, `API/tests/test_mapa.py`; en `API/main.py` SOLO los imports, `include_router` y el `mount`; en `db_bm.py` SOLO la línea del índice de `mission_plans` | resto |
| C frontend_mapa | `sitio_web/vendor/`, `panel_control/mapa_samati.js`, `mapa_samati.css`, `panel_control/mapa/` | resto |
| D mapa_en_vivo | `panel_control/Control_dron/` (respetando los cambios sin commit del plan del dron) | resto |
| E mapa_alertas | `panel_control/misiones/` | resto |
| F e2e | `SAMATI_simulador/pruebas/` | resto |
| R revisor | `docs/mapa/revision_faseN.md` | todo |


## 7. Geocerca en iniciar_mision (corrección B1b, auditoría R1 L2-02/L2-03/L2-12, pendiente P1; 4-dic-2026)

Implementado en `API/Routers_BM/drone_ws_rt.py` (`check_mision`, `start_mission`, `load_plan`,
`check_drone_position`) y `API/Library/misiones_bm.py`. Pruebas: `API/tests/test_auditoria_ws_misiones.py`.

### 7.1 Panel -> API (WebSocket `/ws`)
```json
{"tipo":"comando","action":"iniciar_mision","machine":"kanan_01","mision":{"plan_number":12,"tipo":"inundado"}}
```
- La clave de la acción es `"action"` (como en todos los comandos); `"accion"` se acepta como sinónimo.
- `tipo` ∈ `seco | inundado` (por defecto `seco`). También vale `"tipo_mision"` dentro de `mision` o junto a ella.
- `plan_number`: entero ≥ 1 de un plan guardado con `POST /mission_plans` (§2.2). Los `coordinates_list`
  que mande el cliente **se ignoran**: los waypoints salen del plan guardado.
- Sin `plan_number` solo se acepta el modo banco `{"mision":{"demostracion":true}}` **sin** `coordinates_list`
  (y sin geocerca: no exige GPS). Cualquier otra forma, o `plan_number` junto con `demostracion`, o sin `mision`
  → `api_response.message = "Invalid fields: ..."` y no se manda nada al dron.

### 7.2 Lo que revisa la API (en este orden)
1. El dron está conectado y declaró `iniciar_mision` en `estado_dron.acciones` (si no: `"Ningún dron conectado"` /
   `"El dron X no admite iniciar_mision"`).
2. El plan existe en `mission_plans` (`"Invalid fields: mission plan N not found"`) y vuelve a pasar
   `mapa_bm.validar_plan(home, coordinates_list)` (`"Invalid fields: mission plan N is not valid: <primer error> (+k more)"`).
3. La última telemetría del dron tiene a lo más **5 s** (`drone_ws_rt.telemetry_max_age_s`), trae
   `datos.gps.fix == true` con `latitude`/`longitude` válidas, y el dron está a ≤ `geocerca_radio_m` del home
   del plan (haversine). Mensajes: `no recent telemetry from X`, `X has no GPS fix`, `X is D m from the plan home (max 8000 m)`.
4. El comando completo cabe en lo que lee el dron (ver 7.4): `"Invalid fields: mission too large for X (N B > L B) ..."`.
5. La misión se registra en `missions` (estado `enviada`, con `plan_number`, `home` y `waypoints`) **antes** de mandarla.
   Si al final no llegó a ningún dron queda `no_entregada` y el panel recibe `"Ningún dron conectado"`.
   Mongo caído → `"Base de datos no disponible"` y no se manda nada.

### 7.3 API -> dron
```json
{"tipo":"comando","action":"iniciar_mision","from":"<usuario>",
 "mision":{"mission_number":41,"plan_number":12,"tipo":"inundado",
           "home":{"latitude":21.16,"longitude":-86.85},"geocerca_m":8000,"altura_max_m":122,
           "coordinates_list":[{"latitude":21.161,"longitude":-86.851,"altitude":12}, "…"]}}
```
Modo banco: `"mision":{"mission_number":42,"tipo":"seco","demostracion":true,"geocerca_m":8000,"altura_max_m":122}`.
`home` usa `latitude`/`longitude` (como `coordinates_list`). Valores reales de `mapa_bm`: `geocerca_radio_m = 8000` m,
`altura_max_m = 122` m (NOM-107), 3–50 waypoints. `"tipo":"comando"` sigue siendo la primera clave.

**El dron debe** (firmware y simulador):
- Devolver `"mission_number"` en cada evento `{"tipo":"mision",...}` de esa misión (`iniciada`, `waypoint`,
  `medicion`, `alerta`, `fin`, `abortada`, `rechazada`). Sin él la API usa la misión activa más reciente
  (en_curso, luego enviada), que es ambiguo si hubo reenvíos.
- Mandar `{"evento":"iniciada","mission_number":M}` al aceptarla o `{"evento":"rechazada","mission_number":M,"motivo":...}`.
- Aplicar a bordo `geocerca_m` respecto a `home` y `altura_max_m` (defensa en profundidad: la API ya validó, pero
  el dron debe abortar si sale de la geocerca en vuelo).

### 7.4 Tamaño máximo del mensaje (L2-12)
- `estado_dron` puede declarar `"max_mensaje": <bytes>` (256–8192). Sin él la API asume **1024 B**
  (`TAM_MENSAJE_MAX` de `enbedded/Dron/main/enlace_api.c`) y rechaza cualquier comando más grande en vez de mandarlo.
- Medido (peor caso: coordenadas de 7 decimales, altitude con decimal, usuario de 32 caracteres):
  10 waypoints = 1022 B, 11 = 1094 B, 20 = 1742 B, **50 = 3902 B**. Con 1024 B solo caben ~10 waypoints.
- **Para el corrector del firmware:** subir `TAM_MENSAJE_MAX` a **4096** (50 waypoints caben en 3902 B) y declarar
  `"max_mensaje":4096` en `estado_dron`. **Para el simulador:** declarar `"max_mensaje"` (acepta 8000 B).

### 7.4b Rango de altitud de waypoint (R3A-07)
- `estado_dron` puede declarar `"altitud_waypoint_m": [mín, máx]` (m sobre el despegue, 0 ≤ mín < máx ≤ altura_max_m).
  Con él, `iniciar_mision` rechaza el plan antes de crear la misión:
  `"Invalid fields: waypoint N altitude A m is outside the mín-máx m that X accepts ..."`. Sin él (firmware v1m), solo vale
  el límite del plan (0 < altitude ≤ 122 m). El simulador declara `[3, 11]` (ALT_WAYPOINT_M: mantiene la altura con el
  LiDAR, que llega a 12 m). El panel propone 10 m por defecto (plan_mision.js).
- Igual con la distancia (R4A-07): `"distancia_max_m": D` (0 < D ≤ geocerca, 8000 m), medida desde `"origen_distancia":
  {"latitude","longitude"}` si el dron lo declara (punto fijo: el simulador, su origen = despegue); si no, desde su
  posición GPS al pedir la misión; sin GPS, desde el home del plan (R6A-04). Un waypoint más lejos se rechaza antes de crear
  la misión. El simulador declara 1000 (DIST_MAX_WAYPOINT_M, medido desde su despegue).
- **Modelo de la Tierra (R7A-09):** API y dron miden `distancia_max_m` con el MISMO haversine, R = 6 371 000 m
  (`API/Library/mapa_bm.py` `distancia_m` = `SAMATI_simulador/simulador/enlace_api.py` `distancia_m`), desde
  `origen_distancia`. Antes el simulador usaba su plano WGS-84 local (`contratos.xy_desde_latlon`) y a 1 km difería
  1.5–4 m: la API mandaba misiones que el simulador rechazaba. Un dron que declare `distancia_max_m` debe medirla así.

### 7.4c Punto de control y línea base (simulador, R7A-18 / R7A-19 / R7A-05)
- **El PRIMER waypoint del plan es el control seco** (`mision.indice_control = 0`): debe ser un punto que no se
  inunde (calle alta, banqueta, azotea). Se mide en las dos misiones (y otra vez al final de la ruta) y su nivel se
  resta a todos los puntos para cancelar la deriva del barómetro. El editor del panel debe avisarlo.
- Si en la inundada un punto sale más de `umbral_m` por DEBAJO del control, el control seguramente estaba inundado:
  el `fin` lleva `"control_dudoso": true`, `profundidad_minima_m` e `indice_minimo`, y las alertas NO se callan: se
  emiten con `"control_dudoso": true` y la profundidad medida respecto del punto más bajo de la ruta (cota inferior).
- Una misión `inundado` necesita la `seco` del MISMO plan (la línea base vive en la memoria del simulador). Sin ella
  (o si la seca no pasó por el control de esta) el simulador responde `{"evento":"rechazada","motivo":"… primero vuela
  la misión en seco …"}` y la API la deja `rechazada`. En modo banco (`demostracion`) se acepta con
  `"sin_linea_base": true` en `iniciada` y en `fin` (sin alertas).
- Una `inundado` abortada con línea base emite ANTES de `abortada` las alertas de lo ya medido con
  `"provisional": true, "sin_control_final": true` (mensaje "ALERTA PROVISIONAL …"); `abortada` lleva
  `"provisional": true` y `"alertas"`, y después va `{"evento":"resultados","provisional":true,"resultados":[…]}`.
  La API guarda esas alertas como cualquier otra (las banderas no están en su lista blanca: solo queda el mensaje).

### 7.5 Estados de una misión (L2-03)
`enviada` → (`iniciada` | primer `waypoint`/`medicion`/`alerta`) → `en_curso` → `terminada` | `abortada`;
`enviada` → `rechazada` | `no_entregada`; una misión abierta pasa a `interrumpida` solo cuando otra del mismo dron
arranca de verdad (nunca al enviar). `fin`/`abortada` repetidos o tardíos se ignoran; una medición o alerta tardía
se pega a la misión que cerró hace < 300 s. Una alerta por (`mission_number`, `indice`).

### 7.6 Pendiente para el panel (sitio_web, otro agente)
`Control_dron/mapa_vivo.js` (`confirmar_envio`) hoy manda `mision: {tipo, coordinates_list}`, que ahora se rechaza:
debe mandar `mision: {plan_number: plan_guardado.number, tipo}`.
