# Dron SAMATI v1 mejorado (firmware ESP-IDF)

Firmware del cuadricóptero pequeño de aprendizaje: **ESP32-S3 N16R8 + IMU GY-521 + 4 ESC de 30 A**,
controlado desde el panel web de SAMATI por WebSocket. Solo IMU (sin GPS, barómetro ni LiDAR):
el dron **no sostiene altura ni posición solo**; tú das potencia y dirección desde el panel.

Plan completo: `Documents/SAMATI/planes/Plan_dron_v1_mejorado.md` · Protocolo: [PROTOCOLO.md](PROTOCOLO.md) ·
Convenciones (ejes FRD, signos, motores, unidades): `components/control/include/contratos.h`.

Basado en `Examples/Dron_telemetria_ws` (IMU a 1 kHz sin pérdidas, WebSocket y OTA ya probados en la placa).

| Qué | Dónde | Núcleo |
|---|---|---|
| Lazo de vuelo 1 kHz: IMU → Kalman → PID en cascada → mezclador → ESC | `main/tarea_vuelo.c` | 1 (solo esto) |
| Máquina de estados DESARMADO / ARMADO / FAILSAFE / ERROR | `main/armado.c` (C puro, probado en la PC) | 1 |
| Señal a los ESC (LEDC, 14 bits) | `main/esc_pwm.c` | 1 |
| WiFi, token, WebSocket, comandos, PID en NVS, OTA | `main/enlace_api.c`, `ajustes_nvs.c`, `ota_dron.c` | 0 |
| Batería, LED de estado, línea por segundo al monitor | `main/main.c`, `bateria.c` | 0 |
| Kalman, PID, mezclador (C puro, pruebas en la PC) | `components/control/` | — |

**Por qué dos núcleos:** si el WiFi o el TLS tardan 20 ms en el mismo núcleo que el PID, el dron se
"queda ciego" 20 ms y se ladea. Los dos núcleos solo se hablan por `vuelo_estado` (una cola para los
comandos y un spinlock para "el último valor").

## Cableado

Todos los números salen de `main/pines.h` (el único archivo con GPIO). **TODO(Baay):** confirma con la
serigrafía de tu placa que esos pines existen (las S3 N16R8 genéricas copian el DevKitC-1, pero hay variantes).

| Señal | ESP32-S3 | Notas |
|---|---|---|
| IMU SDA / SCL | GPIO12 / GPIO15 | Cableado probado en el ejemplo (999-1000 Hz) |
| IMU INT | GPIO16 | Opcional: sin él se lee el FIFO cada 2 ms |
| IMU VCC / GND | 3V3 / GND | AD0 a GND → dirección 0x68 |
| ESC M1 (atrás-der, CW) | GPIO10 | Cable de señal del servo del ESC |
| ESC M2 (frente-der, CCW) | GPIO11 | |
| ESC M3 (atrás-izq, CCW) | GPIO13 | |
| ESC M4 (frente-izq, CW) | GPIO14 | No chocan con LiDAR (6/7, 4/5), GPS (17/18) ni IMU/barómetro (12/15/16) |
| Batería (divisor) | GPIO1 (ADC1_CH0) | 100 kΩ de +BAT al pin, 22 kΩ del pin a GND, 100 nF del pin a GND |
| LED de estado | GPIO21 | LED + 330 Ω a GND · apagado = desarmado, fijo = armado, parpadeo = failsafe/error |
| Barómetro HW-291 SDA / SCL | GPIO12 / GPIO15 | MISMO bus que el IMU, dirección 0x77 (chip MS5607), VCC 3V3 |
| GPS NEO-6M TX / RX | GPIO18 / GPIO17 | UART1, 115200 baud y 5 Hz; si van cruzados se detecta solo. VCC 3V3 |
| LiDAR TF Mini Plus verde / blanco | GPIO6 / GPIO7 | UART2, 100 Hz; rojo a **5 V** (no 3V3), negro a GND |

```
        FRENTE  (flecha FRENTE de la placa = eje X del GY-521)
   M4 (CW)    M2 (CCW)
        \    /
        /    \
   M3 (CCW)   M1 (CW)        CW/CCW vistos desde ARRIBA
```

- **Pull-down de 10 kΩ** de cada señal de ESC (GPIO10, 11, 13, 14) a GND. Al encender y durante el reset esos pines
  son entradas (alta impedancia): sin la resistencia el cable "flota", capta ruido y el ESC podría ver
  pulsos falsos. El firmware pone los 4 a 1000 µs como **primera** cosa que hace (`esc_iniciar` en `app_main`).
- **Divisor de batería:** 3S llena = 12.6 V → 12.6 × 22 / 122 = 2.27 V en el pin (el ADC con 12 dB llega a
  ~3.1 V). Si aún no lo soldaste, desactívalo en `menuconfig` (`DRON_BATERIA_ADC`): el pin flotaría y daría basura.
  **TODO(Baay):** mide el voltaje real con multímetro y ajusta `BATERIA_FACTOR_CAL` en `pines.h`.
- **BEC: SOLO UN cable rojo.** Cada ESC trae un BEC de 5 V en su cable de servo. Usa el rojo de **un** ESC
  para alimentar la placa y **quita (o aísla) el rojo de los otros 3**: en paralelo se pelean entre sí y se
  calientan. Las 4 tierras (negro/café) sí van todas juntas al GND de la placa.
  **TODO(Baay):** confirma en tu placa a qué pin va ese 5 V (en el DevKitC-1 es el pin "5V").
- **Sensores (28-nov):** mismo cableado que `Examples/Dron_telemetria_ws` y las mismas tareas (`main/sensores.c`,
  `tarea_barometro.c`, `tarea_gps.c`, `tarea_lidar.c`, todas en el núcleo 0). Se apagan uno por uno en
  `menuconfig` (`DRON_BAROMETRO`, `DRON_GPS`, `DRON_LIDAR`). **R6: sin barómetro sano (presente, con dato fresco y
  no trabado) NO se arma en modo vuelo** ("armar: sin barometro (modo vuelo)"); en banco sí. Sin GPS o sin LiDAR
  el dron vuela igual: reintentan solos (se pueden conectar en caliente) y el panel pinta "—". El lazo de vuelo
  no tiene modo de altura fija ni de posición: barómetro y LiDAR los usa el failsafe; el GPS, la geocerca.
- **No conectes el USB y el BEC a la vez** si tu placa no tiene diodo entre VBUS y 5V (dos fuentes de 5 V
  en paralelo). Para las pruebas con USB (7.1) deja el BEC desconectado.

## Configurar, compilar y flashear

Igual que el ejemplo:

```powershell
copy sdkconfig.defaults.local.ejemplo sdkconfig.defaults.local   # WiFi + máquina (fuera de git)
idf.py build
idf.py -p COM9 flash monitor                                      # salir: Ctrl+]
```

- `idf.py menuconfig` → **"Dron SAMATI v1 mejorado"**: WiFi, API (`DRON_API_HOST`, TLS, puerto), máquina
  (`v1m_01`), telemetría (10 Hz), **frecuencia de los ESC** (`DRON_ESC_HZ`, 50 por defecto; 400 solo si tu ESC
  lo admite, se prueba sin hélices) y medida de batería.
- Para volar usa la API **en tu red local** (IP de la PC, sin TLS, puerto de uvicorn): por internet las
  palancas pueden llegar con cientos de ms de retraso.
- Si cambias `sdkconfig.defaults`, borra `sdkconfig` y recompila.
- El puerto COM depende de tu placa (`COM9` era el del ejemplo).

### Pruebas en la PC (sin placa)

```bash
# Máquina de estados de armado / failsafe (main/armado.c)
cmake -S test_pc -B test_pc/build -G Ninja && cmake --build test_pc/build && ctest --test-dir test_pc/build --output-on-failure
# Kalman, PID y mezclador (components/control)
cmake -S components/control -B components/control/build_pc -G Ninja && cmake --build components/control/build_pc && ctest --test-dir components/control/build_pc
```

### Monitor serie

Una línea por segundo (desde el núcleo 0; el lazo de vuelo nunca imprime, porque un log por el UART lo
atrasaría):

```
DESARMADO vuelo | lazo 1000 Hz hueco  2100 us err 0 | R  +0.3 P  -0.1 Y  +0.0 | acel 0.00 M 1000 1000 1000 1000 | ctrl 120 ms | bat 12.41 V | API conectada | IMU lista
```

`hueco` = peor tiempo entre dos lecturas del FIFO en el último segundo (lo normal es ~2000 µs, porque se
lee cada 2 muestras). `err` = reinicios del FIFO (desbordado o desalineado), acumulado.

## Estados y seguridad (plan 5.8)

| Estado | Motores | Cómo se sale |
|---|---|---|
| DESARMADO | 1000 µs (o la prueba de banco) | `armar` si: IMU calibrada, nivelado (< 10°), acelerador y palanca de potencia en 0, enlace activo, palancas < 300 ms (en modo **vuelo**), batería ≥ 3.3 V/celda |
| ARMADO | ralentí 5 % + PID | `desarmar`, `paro_emergencia` (1000 µs ya), volteo > 60°, 10 s con acelerador en 0, sin palancas > 1 s o WS caído → FAILSAFE |
| FAILSAFE | nivelado; el "1 g en vuelo" del acelerómetro vertical se mide VOLANDO (ARMADO con palancas frescas, sin contar lo que aceleró: R5F-01/05). Bajada en lazo de velocidad vertical: con barómetro 1.5 m/s alto, 0.5 m/s cerca del suelo (complementario con sesgo del acelerómetro; tope = el mayor entre el acelerador del piloto y el flotar configurado, R5F-04); tope = el mayor entre el acelerador del piloto, el configurado y el flotar APRENDIDO con el baro en vuelo; si sigue bajando de más 4 s, aprende que pesa más, R6F-06). Si el barómetro falla en el aire (R6; sin él no se arma): acelerador MONÓTONO que solo baja, desde 0.95 × mín(configurado, aprendido) (0.90 sin aprendido) a 0.4 %/s hasta 0.80 de ese valor; nunca sube por una estimación, el toque es más duro; con LiDAR frena con SU velocidad en los últimos metros, sin pasar del acelerador inicial y descartando saltos (R7F-04, R8F-02). Falla del baro < 1.5 s: mantiene y sigue con baro (R7F-05). Baro congelado con ruido mínimo = caído (R7F-01); armado en tierra sin baro sano: desarma (R7F-02) (ver PROTOCOLO.md) | desarma SOLO en tierra con la sonda de suelo (acelerador a la mitad de lo que llevaba y la vertical sigue en 1 g, sin giro, sin subir ni bajar, 1 s; se sondea al tocar, con el LiDAR < 40 cm y cada 10 s; si no confirma, vuelve a subir el acelerador). El LiDAR solo no desarma (R4F-07). Nunca por tiempo. `paro`/`desarmar` en cualquier momento. Que vuelva el enlace NO lo saca |
| ERROR | 1000 µs | solo reiniciando (IMU sin muestras o lazo atrasado > 20 ms con motores activos) |

- Sin palancas > 300 ms: alabeo, cabeceo y guiñada a 0 (nivelar); la potencia se mantiene.
- **Modo banco:** se arma sin palancas; perder el WebSocket **desarma de inmediato** (no hay nada que
  aterrizar). El silencio de palancas desarma si el acelerador ya estaba subido.
- El panel debe mandar palancas a 10 Hz **antes de armar en modo vuelo** (si no, se rechaza con
  "sin palancas") y mientras esté armado.
- La palanca de potencia vuelve sola a 0: el firmware la **integra** (empujar sube/baja el acelerador,
  soltar lo mantiene; a fondo, 0 → 100 % en ~3 s).
- Desarmado, un congelamiento corto de la flash (guardar el PID, OTA) no lleva a ERROR; la IMU se da por
  muerta a los 500 ms sin muestras.

## Orden de pruebas en banco (plan 7.1 y 7.2) — SIN HÉLICES

> **QUITA LAS HÉLICES** para todo 7.1 y 7.2. Un motor A2212 con hélice puede cortar dedos y lanzar
> fragmentos. El primer arranque con ESC conectados se hace sin hélices: un error de signo o un pin de
> arranque mal elegido pueden poner un motor al máximo.

### 7.1 Sin hélices, con USB (sin batería, sin BEC)

- **a.** Pruebas en la PC (arriba): `test_pc` y `components/control` en verde.
- **a2.** Grabar 60 s del IMU quieto (y 60 s con motores girando sin hélices, ya en 7.2) para ajustar Q y R del
  Kalman; comparar con el complementario (`comparacion` en la telemetría).
- **b.** IMU: en el monitor, `IMU MPU6xx0 (WHO_AM_I ...)`, `lazo 1000 Hz`, `err 0`. Inclina la placa a la
  **derecha** → `R` positivo; **nariz arriba** → `P` positivo. Si sale al revés, el montaje no es el de
  `ORIENTACION_IMU_GY521_ARRIBA`: avísale al coordinador (no lo cambies a mano).
- **c.** Signos del mezclador (SIN ESC conectados y sin hélices; solo USB):
  1. `modo banco` → `armar` (sin batería el firmware lo toma como "sin medida" y no la exige).
  2. Sube la potencia a **~0.3** con la palanca del panel (empujarla ~1 s; al soltarla se queda) y mira que
     `potencia` ≈ 0.3. Con el acelerador en 0 los 4 motores quedan en ralentí y la saturación se come la
     corrección: no se vería nada.
  3. Con la placa quieta y nivelada los 4 `motores_us` deben estar parecidos. Inclina la placa a la
     **derecha**: deben subir **M1 y M2** (los del lado derecho, que corrigen) y bajar M3 y M4. Nariz
     **arriba**: deben subir **M1 y M3** (los de atrás). Si sube el lado contrario, el dron se voltearía al
     despegar: no sigas.
  4. `desarmar`. (Si el panel deja de mandar palancas más de 1 s con potencia puesta, en banco se desarma
     solo.)
- **d.** Failsafe: armado en banco, corta la API o el WiFi del router → debe pasar a DESARMADO
  (en modo vuelo: FAILSAFE a > 1 s y, apoyado en la mesa, DESARMADO por la sonda de suelo en ~2-4 s).

### 7.2 Sin hélices, con batería

- **a.** Revisa la **polaridad del XT60** y que **solo UN cable rojo de BEC** alimente la ESP32. Conecta la
  batería con el dron **desarmado** y las manos lejos de los motores.
- **b.** Calibración del rango de los ESC (los 4 juntos, guiada desde el panel, modo banco y desarmado):
  1. con la batería **desconectada**, `calibrar_esc` paso `max` (los 4 a 2000 µs);
  2. conecta la batería y espera los pitidos de "máximo" del ESC;
  3. `calibrar_esc` paso `min` (1000 µs) y espera los pitidos de confirmación;
  4. `calibrar_esc` paso `fin`.

  El orden importa: si la batería ya está conectada, los ESC armaron con 1000 µs y "max" los pondría
  **a fondo** en vez de calibrarlos. Por eso, con la medida de batería activa, el firmware **rechaza "max"
  si lee más de 5 V** ("desconecta la bateria antes de calibrar"); sin el divisor no lo puede comprobar
  y depende de que sigas el orden. Si el panel se cuelga en "max", el firmware vuelve solo a 1000 µs a los 30 s. Los pitidos exactos
  dependen del firmware del ESC (**TODO(Baay):** anota marca y firmware cuando los sepas).
- **c.** Cada motor por separado: `probar_motor` (1..4, hasta 2000 µs desde 0.1.5, se apaga solo a los 3 s). Debe girar
  el motor correcto y hacia el lado correcto (M1/M4 CW, M2/M3 CCW vistos desde arriba). Si gira al revés,
  intercambia **dos** de sus tres cables de fase.
- **d.** Armado y desarmado desde el panel, **PARO**, y que **no** arma si no está nivelado o si la potencia
  no está en 0.
- **e.** 10 min armado: ESC y motores no deben calentarse (si no puedes tocarlos 5 s, algo va mal).
  Ojo: con el acelerador en 0 el dron se desarma solo a los 10 s (regla de seguridad); para esta prueba sube
  un poco el acelerador (sin hélices) o vuelve a armar.

Con hélices (7.3) **solo** después de pasar todo 7.1 y 7.2, sujeto a un banco, con lentes de seguridad y
nadie en el plano de las hélices.

## Riesgos que no se pueden ignorar (plan 8)

**LiPo 3S**
- Carga solo con **cargador balanceador**, en **bolsa ignífuga**, sobre superficie no inflamable y **nunca
  desatendida**.
- No bajes de ~3.0-3.3 V por celda (sin carga): una LiPo sobredescargada puede inflarse e incendiarse en la
  siguiente carga. El firmware no deja armar por debajo de 3.3 V/celda (si tiene el divisor).
- Batería **inflada, golpeada o caliente**: no la uses ni la cargues.
- Las dos 3S en paralelo: conéctalas **solo si tienen el mismo voltaje** (± 0.1 V por celda); cárgalas por
  separado y usa un arnés en paralelo de calibre adecuado.
- Revisa la polaridad del XT60 antes de conectar: un corto en una LiPo suelta cientos de amperios.

**Hélices y motores**
- Hélices quitadas en todo lo que no sea prueba sujeta o vuelo.
- Al conectar la batería, el dron **desarmado** y tú fuera del alcance de las hélices.
- Los ESC de 30 A y los cables se calientan: no cierres el marco sin flujo de aire.

**Software**
- La OTA **solo** con el dron desarmado (el firmware la rechaza armado).
- Con solo IMU el failsafe **no garantiza** un aterrizaje suave: vuela bajo (≤ 1-2 m), en espacio abierto
  y con alguien con el dedo en **PARO**.

## Probar en una placa con otros módulos cableados (`DRON_SIN_SALIDAS`)
Desde el 28-nov los ESC van en GPIO10/11/13/14 y ya **no** chocan con el LiDAR de la placa de
`Examples/Dron_telemetria_ws` (antes eran 4-7). Esta opción queda para cualquier placa que tenga otros
módulos en los pines de los ESC. Para probar el firmware en ella sin choque eléctrico, añade `CONFIG_DRON_SIN_SALIDAS=y` y
`CONFIG_DRON_BATERIA_ADC=n` a `sdkconfig.defaults.local`, borra `sdkconfig` y recompila: el LEDC y el LED no se
configuran, pero `motores_us` se calcula y se ve en la telemetría (prueba 7.1-c). **Nunca** en el dron con ESC.
Resultados medidos así el 27-nov-2026: `Documents/SAMATI/planes/Ejecucion_plan_dron_v1m.md`.
