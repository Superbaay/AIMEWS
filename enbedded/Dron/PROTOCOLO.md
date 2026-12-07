# Protocolo del dron v1 mejorado (contrato · dueño: coordinador)

Extiende el de `Examples/Dron_telemetria_ws` y `API/Routers_BM/drone_ws_rt.py`. Los subagentes
lo leen y no lo cambian. Máquina: **`v1m_01`** (Kconfig `DRON_MACHINE_NAME`).

## 1. Autenticación (igual que hoy)
`POST /machine_rt/token_machine` → `{"token"}` · `/ws/machine`, primer mensaje `{"token": ...}` → `{"tipo":"auth_ok"}`.

## 2. Dron → panel

### 2.1 `estado_dron` (al autorizar y CADA vez que cambian estado, modo o motivo)
```json
{"tipo":"estado_dron","version":"0.1.0","maquina":"v1m_01",
 "sensores":["acelerometer_gyroscope","batery","barometer","gps","lidar_distance"],
 "acciones":["armar","desarmar","paro_emergencia","modo","pid","pid_leer","iniciar_autoprueba",
             "probar_motor","calibrar_esc","empuje_guardar","empuje_leer","ota","cero_altura"],
 "armado":false,"estado":"DESARMADO","modo":"vuelo","motivo":"","arranque":"3fa2c91d",
 "geocerca":{"activa":false}}
```
- `armado` = estado ∈ {ARMADO, FAILSAFE} (el panel ya lee `armado` y `modo`).
- `ota` solo aparece en `acciones` si el firmware se compiló con TLS (`DRON_API_TLS`, §6).
- `motivo` también trae los rechazos que el enlace hace ANTES de pasar el comando al núcleo 1
  ("armar: ya esta armado", "armar: otro panel esta armando", "banco: hay una OTA en curso"...).
- `modo` ∈ {`vuelo`, `banco`}. `motivo`: texto corto del último rechazo o cambio ("no nivelado", "paro", "sin control 1 s");
  comillas, barras y controles salen como `'` (R3F-09).
- `arranque` (R3F-06/R4F-06): 8 hex distintos en CADA encendido del ESP32 (contador de encendidos en NVS mezclado con un aleatorio tomado con el WiFi ya conectado; se fija antes de autorizar y no cambia en las reconexiones). `geocerca` (sin `distancia_m`/`altura_m`): la que el dron
  tiene de verdad. Ver "Reinicio del dron con una misión activa" al final.

### 2.2 `telemetria` (10 Hz, ≤ 2304 B; ~1.2 KB real con todos los sensores)
```json
{"tipo":"telemetria","datos":{
  "acelerometer_gyroscope":{"pitch_angle":0.0,"roll_angle":0.0,"yaw_angle":0.0,
                            "pitch_velocity":0.0,"roll_velocity":0.0,"yaw_velocity":0.0},
  "vuelo":{"estado":"DESARMADO","modo":"vuelo","motores_us":[1000,1000,1000,1000],
           "potencia":0.0,"failsafe":false,"ms_sin_control":0,"lazo_hz":1000,"saturado":false,
           "tabla_empuje":false,"fuente_empuje":"lineal","bateria_baja":false,"geocerca":{"activa":false}},
  "batery":{"voltaje":12.4,"celdas":3},
  "barometer":{"pressure":781.53,"temperature":24.1,"altitude":0.0},
  "gps":{"latitude":19.4326077,"longitude":-99.133208,"altitude":2240.5,"speed":0.3,
         "fix":true,"fix_type":3,"satellites":9,"satellites_in_view":14,"hdop":0.9},
  "lidar_distance":{"distance":1.23,"strength":120}
 },
 "comparacion":{"kalman":{"alabeo":0.0,"cabeceo":0.0},"complementario":{"alabeo":0.0,"cabeceo":0.0}},
 "frecuencias":{"lazo_hz":1000,"barometro_hz":89.0,"gps_hz":5.0,"lidar_hz":100},
 "diagnostico":{"rssi":-55,"imu_errores_i2c":0,"lazo_atraso_max_us":0,
                "barometro_errores_i2c":0,"gps_frases_malas":0,"lidar_tramas_malas":0}}
```
- Ángulos en grados con la convención FRD de `contratos.h` (roll + = ala derecha abajo; pitch + = nariz arriba; yaw + = a la derecha).
- `batery` solo si hay medida (`DRON_BATERIA_ADC`). `potencia` = acelerador integrado 0..1.
- `fuente_empuje` ∈ {`lineal`, `tabla`, `curvas`}: la linealización que el mezclador usa DE VERDAD (`tabla_empuje`
  = true solo si es `tabla`). `bateria_baja`: < 3.5 V/celda sostenido en vuelo (se queda hasta desarmar).
- `cero_altura` con el dron armado se rechaza (motivo en `estado_dron`).
- `geocerca` (también al final de `estado_dron`): la geocerca de misión como la ve el vuelo (R2F-02). `{"activa":false}` sin misión; con misión
  `{"activa":true,"mision":41,"vigilando":true,"fin_pendiente":false,"distancia_m":87,"altura_m":12.3}`. `activa` sigue tras desarmar en tierra
  hasta `abortar_mision`/fin; `vigilando` = motores activos en modo vuelo (centro = home DEL PLAN, altura sobre el despegue);
  `fin_pendiente` = se abortó en vuelo y se quita al aterrizar; `distancia_m`/`altura_m` solo vigilando.
- Misiones (R2F-07): `iniciar_mision` solo con el dron desarmado (demostración, además, en modo banco); `abortar_mision` con el
  dron armado solo del dueño de las palancas. `armar` se rechaza mientras una versión OTA no esté confirmada (R2F-05).
- R6 (R6F-01..04) + R7F-01/02: **sin barómetro sano no se arma en modo vuelo, ni se queda armado en tierra**. Sano =
  presente, con dato fresco, sin repetir la misma lectura exacta más de 1 s y moviéndose al menos 4 mm en cada ventana de 2 s
  (un MS5607/MS5611 real tiene ruido de cm; "congelado con ruido mínimo" no pasa). `armar` se rechaza con
  `armar: sin barometro (modo vuelo)`; si el baro se cae ya armado pero antes de despegar, se desarma con
  `sin barometro: desarmado en tierra` (ambos en `estado_dron`; R8F-04: tras 1 s seguido sin baro sano y con el acelerador en
  ralentí; mientras tanto el acelerador no pasa del umbral de despegue). Aterrizar armado con un toque visto (o el LiDAR en el
  suelo) borra la marca de despegue: para volver a despegar hace falta baro sano. En modo banco sí arma. En vuelo, un baro que se congela
  con ruido mínimo se trata como caído hasta desarmar. Sin barómetro la altura no es observable y cualquier estimación en vuelo
  (flotar medido, escala del acelerómetro, corrientes) se puede engañar.
- Con baro, el integrador del lazo de bajada tiene piso (mitad del menor flotar conocido) salvo en la sonda, apoyado o si el
  propio baro lo ve subir (R7F-01). Si el baro falta MENOS de 1.5 s dentro de un failsafe con baro, se mantiene el acelerador
  (sin subir) y, si vuelve, sigue el lazo con baro (R7F-05). Un baro intermitente (más del 30 % del tiempo sin dato, media de
  10 s, en el aire) se da por caído hasta desarmar (R8F-05).
- Failsafe si el barómetro falla EN EL AIRE (único caso sin baro): motivo `failsafe: sin barometro, bajada fija` y acelerador
  MONÓTONO NO CRECIENTE: arranca en 0.95 × mín(flotar configurado, flotar aprendido con el baro en vuelo); sin flotar aprendido,
  0.90 × mín(configurado, media del piloto, media del piloto PROYECTADA cos φ·cos θ que se lleva SIEMPRE (R8F-03), la proyectada
  con el baro quieto (R7F-03)); baja
  0.4 % de ese valor por segundo (10 %/s mientras el acelerómetro lo ve subir) hasta el 80 % y ahí se queda; la sonda de suelo
  baja más (25 %) y vuelve, como mucho, a ese plan. Aunque el baro vuelva, sigue así hasta desarmar. **R7F-04: con LiDAR
  válido** (< 8 m) y el suelo acercándose a más de 0.6 m/s, se frena con la velocidad DEL LIDAR, sin pasar nunca del acelerador con que arrancó la bajada fija;
  los saltos imposibles de distancia (follaje que entra y sale, un techo: > 0.3 m entre lecturas o > 15 m/s) reinician la
  referencia y hacen falta 5 lecturas coherentes para volver a frenar (R8F-02). **Velocidad del PRIMER toque** (arrastre vertical 0.05 m/s² por (m/s)², el de los
  arneses; arnés r7, baro cayendo en el aire): sin LiDAR 4.5-7.3 m/s (mediana ~5); con LiDAR 4.3-7.0 m/s (el freno ya no
  pasa del acelerador inicial, R8F-02: frena poco, pero no puede sostener el dron en el aire); peor caso medido 10.7 m/s (dron 7 % más pesado que el configurado, batería perdiendo 12 %/min y poco
  arrastre: a esa altura ni el 100 % de acelerador lo sostiene). Es un aterrizaje DURO que puede dañar tren o hélices: el
  baro sano es requisito de vuelo. Se acepta un toque más duro antes que cualquier subida sin fin.
- Kalman adaptativo (R6F-05, R7F-06/07/08): la R del acelerómetro se multiplica por 1 + (desvío de |f| / tol)² + (giro sostenido /
  giro_ref)² (defectos 0.01 g y 2 °/s, Kconfig `DRON_KALMAN_ACEL_TOL_MG` / `DRON_KALMAN_GIRO_REF_DDPS`, también en el blob NVS
  "kalman", rangos 0 o 0.001-0.2 g y 0 o 0.1-50 °/s; un blob del formato anterior, solo Q y R, se acepta con la adaptación de
  Kconfig). El desvío se mide contra el |f| quieto del chip (aprendido apoyado al armar; un error de escala de ±4 % ya no deja
  la R alta en reposo). La guiñada se acopla con la cinemática de Euler y, en un giro COORDINADO sostenido (guiñada > 5 °/s
  filtrada con > 5° de inclinación, después de 3 s quieto al armar, y SOLO si |f| confirma el giro coordinado: |f| ≥ 1 + 0.5 ×
  (1/(cos φ cos θ) − 1), R8F-01), la R del acelerómetro se multiplica por 1000 (no se apaga: el sesgo sigue observable).
  Flotando inclinado contra el viento y girando lento, |f| ≈ 1 g: corrige normal. Una muestra NaN/Inf
  no entra a los filtros; se cuenta (`nan` en la línea de estado del monitor serie). **Medición con un registro de vuelo** antes
  de cambiarlos: grabar a 1 kHz el giro, el acelerómetro y la actitud del Kalman (modo banco + telemetría `comparacion`, o el log
  de vuelo) en (a) estacionario 30 s, (b) círculos de 10-20° con y sin guiñada y (c) cruceros sostenidos; comparar el
  alabeo/cabeceo con una referencia (vídeo con horizonte, o el GPS: en crucero estable la inclinación ≈ atan(arrastre/peso)).
  Si en (b)/(c) el Kalman se va hacia 0° (tira al acelerómetro), bajar la tolerancia; si en (a) tarda en corregir el sesgo del
  giro, subirla.
- R5F-06: si OTRO panel aborta la misión con el dron desarmado (R4F-08), el dron queda sin geocerca y quien iba a volar puede
  no saberlo. Por eso el PRIMER `armar` en modo vuelo después de un abortar ajeno se rechaza con el motivo
  `armar: mision abortada por otro; arma de nuevo` (sale en `estado_dron`); el siguiente `armar` confirma y pasa (volar
  sin misión es legítimo). Una misión nueva (`iniciar_mision` aceptada) lo borra; en modo banco no se consume. Se eligió
  esto y no "armar exige misión" porque el vuelo manual sin misión es un uso normal; y no "abortar solo el dueño" porque
  R4F-08 necesita que otro pueda quitar una misión cuyo dueño no vuelve. Los roles (quién puede abortar lo ajeno) son de la API.
  R6F-07: el aviso solo lo consume la CONFIRMACIÓN del panel avisado: se rechaza el primer `armar` de cada `from` y pasa el
  siguiente `armar` del MISMO `from`; si otro panel (el que abortó o un tercero) arma en medio, al piloto le vuelve a llegar
  el aviso. R7F-09: un panel sin `from` ("") también confirma con su segundo `armar`; y un `modo vuelo` que este enlace ya
  encoló (en los últimos 500 ms) cuenta como vuelo aunque la telemetría todavía diga banco.
- `comparacion` va siempre (en modo banco es lo que se mira para ajustar Q y R).
- Sensores (28-nov, cableado de `Examples/Dron_telemetria_ws`, Kconfig `DRON_BAROMETRO/GPS/LIDAR`): mismos bloques
  que el ejemplo. `barometer` solo con referencia del suelo tomada; `gps` siempre que el GPS responda (sin fix:
  latitude/longitude/altitude/speed en `null`, nunca 0,0); `lidar_distance` solo con medida válida.
  `frecuencias` y los contadores extra de `diagnostico` van si el firmware trae sensores.
- `cero_altura` (solo si hay barómetro): toma la presión actual como altura 0. Se acepta siempre.

### 2.3 `pid` (respuesta a `pid` y `pid_leer`)
```json
{"tipo":"pid","pid":{"alabeo":{"kp":0.002,"ki":0,"kd":0},"cabeceo":{...},"guinada":{...},
                     "nivel_alabeo":{"kp":3,"ki":0,"kd":0},"nivel_cabeceo":{...}},
 "guardado":true,"error":null}
```
- Ejes que no entiende el firmware (p. ej. `altitud`) se ignoran. Si una ganancia está fuera de rango
  (`contratos.h`), NO se aplica nada, `guardado`:false y `error` dice cuál.
- Armado (ARMADO, FAILSAFE o con un `armar` aún sin resolver) el PID **solo** se acepta si: estado ARMADO,
  modo `banco`, lo manda el dueño de las palancas (el `from` que armó) y cada ganancia que cambia, por
  comando, a lo más se duplica o baja a la mitad (de 0 sube hasta el paso inicial) sin pasar del tope armado
  del eje (§6). Si no, `error` dice por qué y no se aplica nada. En modo vuelo: desarmar, ajustar, armar.
- Aceptado armado, se APLICA al momento, pero escribir la flash congela los dos núcleos decenas de ms (más
  que el perro guardián de 20 ms), así que se responde `"guardado":false,"guardar_al_desarmar":true` y al
  desarmar llega otro `{"tipo":"pid",...,"guardado":true}` (se guarda aunque no haya enlace en ese momento).
- `pid_leer` y `empuje_leer` responden `"guardado":false` (no guardan nada).
- `acelerometer_gyroscope` solo va en la telemetría cuando la IMU está lista; `batery` solo con medida válida.

### 2.4 `empuje` (respuesta a `empuje_guardar` / `empuje_leer`)
```json
{"tipo":"empuje","us":[1100,1200,1300,1400,1500,1600,1700,1800],
 "gramos":[[...8 números M1...],[...M2...],[...M3...],[...M4...]],
 "valida":true,"comun_g":480.0,"guardado":true,"error":null}
```

### 2.5 `autoprueba`: `acelerometer_gyroscope` = IMU ≥ 900 Hz; `esc_motor` = ESC iniciados; `barometer` > 50 Hz y
300-1100 hPa; `gps` > 0.5 Hz (el fix va en `detalle.gps_fix`); `lidar_distance` > 80 Hz (`detalle.lidar_valido`);
cámara y servos false.

## 3. Panel → dron (la API reenvía `{"tipo":"comando","action":...,"from":...,<campos>}`)

| action | campos | dónde se acepta | qué hace |
|---|---|---|---|
| `armar` | — | DESARMADO + condiciones 5.8, sin OTA ni NVS en curso; ya armado NO se reenvía | → ARMADO (ralentí) |
| `desarmar` | — | siempre | → DESARMADO |
| `paro_emergencia` | — | siempre | 1000 µs ya, sin rampa → DESARMADO |
| `modo` | `"modo":"banco"\|"vuelo"` | DESARMADO | cambia el modo |
| `pid` | `"pid":{eje:{kp,ki,kd}}` | desarmado; armado solo banco + dueño + saltos acotados (§2.3, §6) | valida, aplica, guarda, responde `pid` |
| `pid_leer` | — | siempre | responde `pid` |
| `iniciar_autoprueba` | — | siempre | responde `autoprueba` |
| `probar_motor` | `"motor":1..4, "us":1000..2000` | banco + DESARMADO, sin OTA ni NVS en curso | ese motor a `us` µs durante 3 s (repetir para seguir). Sin tope propio desde 0.1.5: **con hélices, dron sujeto** |
| `calibrar_esc` | `"paso":"max"\|"min"\|"fin"`; con `max`, `"bateria_desconectada":true` (booleano) si el usuario confirmó que la batería está DESconectada | banco + DESARMADO, sin OTA ni NVS en curso (`fin` siempre) | max: los 4 a 2000 µs (R3F-04, **sin ADC de batería**: solo con `bateria_desconectada:true`, una vez por arranque, 5 s, y nunca si en ese arranque ya hubo `min`, `probar_motor` o motores ARMADOS (armar/volar, R4F-04): hay que desconectar la batería y reiniciar) · min: los 4 a 1000 µs · fin: termina (guiado por el panel; NUNCA automático) |
| `empuje_guardar` | `"tabla_empuje":[[8 números ≥ 0]×4]` (gramos en los puntos 1100..1800) | DESARMADO | valida, guarda en NVS, responde `empuje` |
| `empuje_leer` | — | siempre | responde `empuje` |
| `iniciar_mision` (R3F-11: con una misión activa de OTRO `from`, rechazada) | `"mision":{mission_number, tipo, home, geocerca_m, altura_max_m, coordinates_list}` o `{mission_number, demostracion:true, geocerca_m, altura_max_m}` (docs/mapa/contratos_mapa.md §7) | siempre | revalida con `geocerca_valida_plan` (home, 3..50 waypoints, cada uno a ≤ geocerca_m del home y altitude en [0, altura_max_m]); manda la geocerca al núcleo 1 (CMD_GEOCERCA) y responde `{"tipo":"mision","evento":"iniciada"\|"rechazada","mission_number":M,...}`. **Este firmware no navega solo**: pilotaje manual con la geocerca vigilada a bordo |
| `abortar_mision` | — | armado: solo el dueño de las palancas; desarmado: cualquier panel autorizado (R4F-08: si quien la inició no vuelve, otro la quita; REEMPLAZARLA con `iniciar_mision` sigue siendo solo de quien la inició, R3F-11) | geocerca inactiva; responde `{"tipo":"mision","evento":"abortada","mission_number":M}`. Si la abortó en tierra un panel que no la inició, el motivo es "abortada por otro panel: armar pide confirmar" y se rechaza el primer `armar` (modo vuelo) de cada panel hasta que el mismo panel lo repite (R5F-06, R6F-07) |
| `ota` | `url, version, size` [, `sha256`] | motores parados (ni armado ni banco girando), con TLS; versión MAYOR que la instalada salvo dron en modo banco (si no, `{"tipo":"ota","estado":"error","detalle":...}`) | ota_dron.c, §6 |

Palancas: `{"tipo":"control","action":"movimiento","ejes":{"potencia","guinada","cabeceo","alabeo"}}`, -1..1.
- **El panel las manda a 10 Hz SIEMPRE que el dron esté armado, aunque estén en 0** (si no, el failsafe
  por silencio de 5.8 saltaría en vuelo).
- `potencia` es una palanca con retorno a 0: el firmware la **integra** (`acelerador_actualizar`).
- **Dueño de las palancas:** con el dron armado (ARMADO o FAILSAFE) el firmware solo acepta palancas con el mismo
  `from` que mandó el `armar` aceptado; las demás se descartan sin reiniciar el reloj del failsafe. El dueño se
  fija cuando el núcleo 1 ACEPTA el armado (no al encolar): mientras un `armar` está pendiente (≤ 500 ms), el
  `armar` de otro `from` se rechaza. Desarmado se
  aceptan de cualquiera. `paro_emergencia` y `desarmar` valen de cualquier panel. En el panel, solo la pestaña que
  armó manda palancas (dos pestañas del mismo usuario comparten `from`).

## 4. Cambios en la API (E-API, `drone_ws_rt.py`)
- `drone_actions` += `probar_motor`, `calibrar_esc`, `empuje_guardar`, `empuje_leer` (NO broadcast).
- `command_fields` += `motor` (int 1..4), `us` (int 1000..2000), `paso` (max|min|fin),
  `tabla_empuje` (lista de 4 listas de 8 números finitos en [0, 5000]).
- `drone_types` += `empuje`.

## 5. Límites del firmware
- Mensajes entrantes de hasta **4096 B** (antes 1024; `iniciar_mision` con 50 waypoints ≈ 3.9 KB), declarado en
  `estado_dron.max_mensaje` (la API no manda nada más grande). Telemetría hasta 2304 B (búfer del WebSocket = 2304;
  los mensajes entrantes más largos llegan en trozos y el enlace los junta).
- El enlace nunca bloquea al núcleo 1: todo pasa por `vuelo_estado.h`.

## 6. Seguridad del enlace, OTA y credenciales (auditoría R1, lote L5)

**PID armado** (`enlace_api.c`, `pid_permitido`). Topes con el dron armado (desarmado rigen los de
`contratos.h`), unidades de `pid.h`:

| eje | kp | ki | kd | paso desde 0 (kp/ki/kd) |
|---|---|---|---|---|
| alabeo, cabeceo, guinada (velocidad) | 0.02 | 0.2 | 0.005 | 0.001 / 0.01 / 0.0005 |
| nivel_alabeo, nivel_cabeceo | 10 | 0 | 0 | 0.5 / — / — |

Además, por comando cada ganancia que cambia va de la mitad al doble de la actual; `ki` y `kd` pueden volver a 0.

**Motores activos = armado O prueba de banco** (algún pulso > 1000 µs desarmado). Con motores activos no hay OTA
ni escrituras de NVS (`empuje_guardar` responde error; el PID se guarda al pararlos). Con OTA o NVS en curso no
pasan `armar`, `probar_motor` ni `calibrar_esc` (salvo `fin`). Si la OTA termina con motores activos, el
reinicio espera a que se paren.

**OTA** (`ota_dron.c`):
- Solo con TLS (`DRON_API_TLS=y`). Sin TLS no se anuncia `ota` y el comando responde error: la contraseña de
  la máquina y el JWT irían en claro, y `esp_https_ota` rechaza `http://`. **Con `DRON_API_TLS=n` la
  contraseña de la máquina viaja sin cifrar por el WiFi**: úsalo solo en una LAN de pruebas.
- Si la orden trae `sha256` (64 hex, el que guarda la API), el dron calcula el de lo que quedó escrito en la
  partición y debe coincidir antes de marcarla para arrancar (`"detalle":"sha256 no coincide con el de la API"`);
  si trae `size`, también debe coincidir lo descargado.
- Mismo `project_name`, la versión del archivo igual a la anunciada y **mayor** que la instalada (comparación
  numérica `N.N.N`). Para reinstalar la misma o volver a una anterior: `modo` → `banco` desde el panel ANTES
  del deploy (el poseedor de la clave `X-OTA-Key` no puede cambiar el modo). Error: `"detalle":"downgrade: ..."`.
- La versión nueva se confirma (fin del rollback de 120 s) cuando llega `auth_ok` **y** hay salud de vuelo:
  IMU lista a ≥ 900 Hz, ESC iniciados y sin ERROR. Si no, el bootloader vuelve a la anterior.
- Anti-rollback del bootloader (`CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK`), Secure Boot y Flash Encryption **no se
  usan**: queman eFuses (irreversible).

**Firma de la app sin Secure Boot (opcional, apagada por defecto).** ESP-IDF 6.0.3 lo soporta en la ESP32-S3
(`CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` + esquema RSA + `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`): la
app que corre solo acepta por OTA imágenes firmadas con la misma clave (las llaves de confianza salen de su propio
bloque de firma; no toca eFuses ni bootloader). Está apagada porque necesita una clave que no puede ir en el repo
y, una vez activa, perder la clave obliga a volver al USB. Para activarla:
1. Genera la clave FUERA del repo (nunca la subas):
   `python -m espsecure generate-signing-key --version 2 --scheme rsa3072 C:/Users/<tú>/.samati/dron_ota_firma.pem`
   (con el python de ESP-IDF). Guarda una copia de respaldo fuera de la PC.
2. Copia el bloque comentado de `sdkconfig.defaults` (4 líneas) a `sdkconfig.defaults.local` sin el `# `, con
   la ruta de tu clave. Borra `sdkconfig` y compila: `build/Dron_v1m.bin` sale ya firmado.
3. La **primera** versión firmada entra por USB (`idf.py flash`) o por una OTA normal desde un firmware sin firma
   (ese aún no verifica). Desde ahí, toda OTA debe ir firmada con esa clave; un .bin sin firma o con otra clave
   falla en `esp_https_ota_finish` con `"detalle":"imagen dañada o sin firma válida"`.

**Credenciales fuera del .bin** (`ajustes_nvs.c`, partición `cred`). Con las contraseñas en Kconfig, cada .bin
que se sube a `/ota/upload` las lleva en claro. El firmware lee primero la partición NVS `cred` (en
`partitions.csv`, después de `ota_1`, 0x820000) y solo usa Kconfig para lo que falte. Una vez, por USB:
1. `idf.py -p COMx flash` (graba la tabla de particiones nueva; no mueve las de antes).
2. Crea FUERA del repo un `cred.csv`:
   ```
   key,type,encoding,value
   cred,namespace,,
   wifi_ssid,data,string,<red 1>
   wifi_pass,data,string,<clave 1>
   wifi_ssid2,data,string,<red 2 o vacío>
   wifi_pass2,data,string,<clave 2>
   maq_pass,data,string,<contraseña de la máquina>
   ```
3. `python %IDF_PATH%/components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py generate cred.csv cred.bin 0x6000`
   y `python -m esptool --chip esp32s3 -p COMx write-flash 0x820000 cred.bin`. Borra `cred.csv` y `cred.bin`.
4. Deja vacías `DRON_WIFI_PASSWORD`, `DRON_WIFI_PASSWORD_2` y `DRON_MACHINE_PASSWORD` en
   `sdkconfig.defaults.local`, borra `sdkconfig` y recompila: el .bin ya no las lleva (el log de arranque dice
   de dónde salieron). `idf.py erase-flash` borra también `cred`.
Limitaciones: `cred` no va cifrada (cifrarla exige eFuses), así que quien tenga el dron en la mano aún puede
leerla por USB. Las contraseñas que ya viajaron en .bin subidos deben **rotarse**, y la API debería entregar
`/ota/firmware/{n}` solo a la máquina destino del deploy (cambio en `ota_rt.py`, fuera del firmware).

## 7. Reinicio del dron con una misión activa (R3F-06) — contrato con la API

El firmware guarda la misión y su geocerca SOLO en RAM: si el ESP32 se reinicia (cambio de batería,
brownout, OTA, botón) la misión se pierde y el dron vuelve a armar en modo vuelo sin geocerca. Lo
reporta así: al autorizar (cada reconexión) manda `estado_dron` con `arranque` (8 hex, cambia en cada
encendido) y `geocerca` = la que tiene de verdad (`{"activa":false}` tras un reinicio).

Lo que debe hacer la API con cada `estado_dron` de un dron para el que tiene una misión M activa:
1. Al recibir `{"tipo":"mision","evento":"iniciada","mission_number":M}`, guardar con M el `arranque` del
   último `estado_dron` de ese dron.
2. Si llega un `estado_dron` con `geocerca.activa` = false, o `geocerca.mision` ≠ M, o `arranque` ≠ el
   guardado (y M no se abortó ni terminó por la API): el dron PERDIÓ la misión. Entonces la API:
   a. la marca "interrumpida (reinicio del dron)" y avisa a los paneles (no la sigue mostrando activa);
   b. no reenvía `armar` para esa misión mientras no se reconfirme;
   c. si `armado` = false, puede reenviar `iniciar_mision` con el MISMO plan, mission_number y `from`
      original; si responde `iniciada`, vuelve a "activa" y guarda el `arranque` nuevo; si responde
      `rechazada`, la cierra como interrumpida (con el motivo).
3. Con `armado` = true y la geocerca perdida (reinicio en el aire; no debería pasar) solo avisa: el
   firmware no acepta `iniciar_mision` armado.
