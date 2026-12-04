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
 "armado":false,"estado":"DESARMADO","modo":"vuelo","motivo":""}
```
- `armado` = estado ∈ {ARMADO, FAILSAFE} (el panel ya lee `armado` y `modo`).
- `modo` ∈ {`vuelo`, `banco`}. `motivo`: texto corto del último rechazo o cambio ("no nivelado", "paro", "sin control 1 s").

### 2.2 `telemetria` (10 Hz, ≤ 2048 B; ~1.1 KB real con todos los sensores)
```json
{"tipo":"telemetria","datos":{
  "acelerometer_gyroscope":{"pitch_angle":0.0,"roll_angle":0.0,"yaw_angle":0.0,
                            "pitch_velocity":0.0,"roll_velocity":0.0,"yaw_velocity":0.0},
  "vuelo":{"estado":"DESARMADO","modo":"vuelo","motores_us":[1000,1000,1000,1000],
           "potencia":0.0,"failsafe":false,"ms_sin_control":0,"lazo_hz":1000,"saturado":false,
           "tabla_empuje":false},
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
- Se puede cambiar el PID armado (para ajustar en el banco): se APLICA al momento, pero escribir la flash
  congela los dos núcleos decenas de ms (más que el perro guardián de 20 ms), así que armado se responde
  `"guardado":false,"guardar_al_desarmar":true` y al desarmar llega otro `{"tipo":"pid",...,"guardado":true}`.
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
| `armar` | — | DESARMADO + condiciones 5.8 | → ARMADO (ralentí) |
| `desarmar` | — | siempre | → DESARMADO |
| `paro_emergencia` | — | siempre | 1000 µs ya, sin rampa → DESARMADO |
| `modo` | `"modo":"banco"\|"vuelo"` | DESARMADO | cambia el modo |
| `pid` | `"pid":{eje:{kp,ki,kd}}` | siempre | valida, aplica, guarda, responde `pid` |
| `pid_leer` | — | siempre | responde `pid` |
| `iniciar_autoprueba` | — | siempre | responde `autoprueba` |
| `probar_motor` | `"motor":1..4, "us":1000..2000` | banco + DESARMADO | ese motor a `us` µs durante 3 s (repetir para seguir). Sin tope propio desde 0.1.5: **con hélices, dron sujeto** |
| `calibrar_esc` | `"paso":"max"\|"min"\|"fin"` | banco + DESARMADO | max: los 4 a 2000 µs · min: los 4 a 1000 µs · fin: termina (guiado por el panel; NUNCA automático) |
| `empuje_guardar` | `"tabla_empuje":[[8 números ≥ 0]×4]` (gramos en los puntos 1100..1800) | DESARMADO | valida, guarda en NVS, responde `empuje` |
| `empuje_leer` | — | siempre | responde `empuje` |
| `ota` | `url, version, size` | DESARMADO (si no, responde `{"tipo":"ota","estado":"error","detalle":"armado"}`) | ota_dron.c |

Palancas: `{"tipo":"control","action":"movimiento","ejes":{"potencia","guinada","cabeceo","alabeo"}}`, -1..1.
- **El panel las manda a 10 Hz SIEMPRE que el dron esté armado, aunque estén en 0** (si no, el failsafe
  por silencio de 5.8 saltaría en vuelo).
- `potencia` es una palanca con retorno a 0: el firmware la **integra** (`acelerador_actualizar`).
- **Dueño de las palancas:** con el dron armado (ARMADO o FAILSAFE) el firmware solo acepta palancas con el mismo
  `from` que mandó el `armar` aceptado; las demás se descartan sin reiniciar el reloj del failsafe. Desarmado se
  aceptan de cualquiera. `paro_emergencia` y `desarmar` valen de cualquier panel. En el panel, solo la pestaña que
  armó manda palancas (dos pestañas del mismo usuario comparten `from`).

## 4. Cambios en la API (E-API, `drone_ws_rt.py`)
- `drone_actions` += `probar_motor`, `calibrar_esc`, `empuje_guardar`, `empuje_leer` (NO broadcast).
- `command_fields` += `motor` (int 1..4), `us` (int 1000..2000), `paso` (max|min|fin),
  `tabla_empuje` (lista de 4 listas de 8 números finitos en [0, 5000]).
- `drone_types` += `empuje`.

## 5. Límites del firmware
- Mensajes entrantes de hasta 1024 B (antes 512). Telemetría hasta 2048 B (búfer del WebSocket = 2048).
- El enlace nunca bloquea al núcleo 1: todo pasa por `vuelo_estado.h`.
