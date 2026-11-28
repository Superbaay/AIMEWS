# Dron v1 mejorado (`v1m_01`) en la API

Qué cambió en la API para el dron v1 mejorado y cómo dar de alta su máquina. Contrato completo:
`enbedded/Dron/PROTOCOLO.md` (§3 comandos del panel, §4 cambios en la API). Plan: sección 6 de
`Documents/SAMATI/planes/Plan_dron_v1_mejorado.md`.

## 1. Cambios en `Routers_BM/drone_ws_rt.py`

| Qué | Detalle | Por qué |
|---|---|---|
| Acciones nuevas | `probar_motor`, `calibrar_esc`, `empuje_guardar`, `empuje_leer` en `drone_actions` | Banco de pruebas desde el panel (pruebas 7.1-7.3 del plan) |
| No son broadcast | Exigen `"machine"` (si falta: `Falta machine`) | Un `probar_motor` que llegara a todos los drones haría girar motores que nadie está mirando |
| Campos nuevos (lista blanca) | `motor` int 1..4 · `us` int 1000..2000 · `paso` `max`/`min`/`fin` · `tabla_empuje` 4 listas de 8 números finitos en [0, 5000] | Lo que no tiene esa forma no se reenvía y `api_response` dice `Invalid fields: ...` |
| Campos obligatorios | `probar_motor` exige `motor` y `us`; `calibrar_esc` exige `paso`; `empuje_guardar` exige `tabla_empuje` | Sin ellos la orden no significa nada para el dron |
| Tipo nuevo del dron | `empuje` en `drone_types` (respuesta a `empuje_guardar` / `empuje_leer`) | Para que llegue al panel |

`bool` no cuenta como número (`True` es un `int` en Python) ni `1.0` como entero, y `NaN`/`Infinity`
(que `json.loads` acepta) se rechazan. La API solo filtra lo que ningún dron debe recibir: el tope de
1500 µs de `probar_motor`, "solo en modo banco" y "solo desarmado" los vuelve a aplicar el firmware.

Lo demás (roles 4 / O5-1, acciones declaradas en `estado_dron.acciones`, límite de 20 paquetes de
palancas por segundo) no cambió.

## 2. Pruebas

`tests/test_dron_v1m.py` (contrato de este documento). Se corren con toda la suite:

```bash
cd API
uv run --no-project --python 3.12 --with-requirements requirements.txt \
    --with-requirements tests/requirements.txt python -m pytest tests -q
```

(Usa mongomock y una clave temporal: nunca toca la base `SAMATI` ni `secret_key.txt`, ver `tests/conftest.py`.)

## 3. Registrar la máquina `v1m_01` (lo hace Baay, con su usuario O5-1)

La máquina es la "cuenta" con la que el dron pide su token. Va aparte del dron grande para que su
telemetría no se mezcle en `machine_telemetry_data`. Se registra UNA vez.

1. **Token de tu usuario** (rol `O5-1`; `POST /machine_rt/new_machine_rt` solo acepta ese rol):

   ```bash
   API=https://api.superbaay.dev          # o http://<IP de tu PC>:8001 en la red local
   TOKEN=$(curl -s -X POST "$API/token" \
       --form-string "username=<tu_usuario>" --form-string "password=<tu_contraseña>" | tr -d '"')
   ```
   `/token` responde el JWT como texto JSON (entre comillas); `tr` las quita.

2. **Alta de la máquina** (el cuerpo es `base_model_bm.machine_new`: `name`, `password`, `model`,
   `description` opcional). Elige una contraseña larga solo para el dron:

   ```bash
   curl -s -X POST "$API/machine_rt/new_machine_rt" \
       -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
       -d '{"name": "v1m_01", "password": "<contraseña_del_dron>", "model": "dron v1 mejorado",
            "description": "Cuadricóptero de celosía, solo IMU (Plan_dron_v1_mejorado.md)"}'
   ```
   Respuesta esperada: la máquina sin contraseña, con su `number` y `role` = `"4"`.
   - `409 Machine already exists`: ya estaba dada de alta (no hace falta repetir).
   - `401`/`403`: token vencido (dura 24 h) o tu usuario no es O5-1.

3. **Comprueba que el dron puede pedir su token** (lo mismo que hará `enlace_api.c`):

   ```bash
   curl -s -X POST "$API/machine_rt/token_machine" \
       --form-string "username=v1m_01" --form-string "password=<contraseña_del_dron>"
   ```
   Debe responder `{"token": "..."}`.

4. **Credenciales en el firmware**: en `enbedded/Dron/sdkconfig.defaults.local` (fuera de git, ver
   `sdkconfig.defaults.local.ejemplo`) pon `CONFIG_DRON_MACHINE_NAME="v1m_01"` y
   `CONFIG_DRON_MACHINE_PASSWORD="<contraseña_del_dron>"`. Nunca en `sdkconfig.defaults` ni en un commit.

5. **Panel**: `Control_dron` lista las máquinas con `GET /machine_rt/search_all_machine_rt_not`;
   `v1m_01` aparece en el selector. Al conectarse, el dron manda `estado_dron` con sus acciones y
   modo `vuelo`/`banco`, y el panel muestra lo que corresponde (selector Vuelo/Banco, pestaña Banco,
   estado del vuelo, motores, batería).

Para vuelos de prueba usa la API en tu red local (plan 5.10): por el túnel la latencia de las
palancas puede subir a cientos de ms.

## 4. Panel `sitio_web/panel_control/Control_dron`

- **PARO** grande fuera de las pestañas (en teléfono, fijo abajo; en pantalla completa, dentro del
  vídeo). Se dispara al primer toque (pointerdown) o con la **barra espaciadora** (salvo al escribir
  en un campo). Tras un PARO esa pestaña deja de mandar palancas: si el paro no hubiera llegado,
  el silencio activa el failsafe del dron.
- **Palancas a 10 Hz siempre** con el dron armado, aunque estén en 0 (PROTOCOLO §3), pero **solo desde la
  pestaña que mandó "armar"** y vio llegar armado = true (en menos de 3 s). Las demás pestañas o paneles no
  mandan nada y muestran "Otro panel tiene el control" (el PARO sí funciona en todas). Así una pestaña
  olvidada no intercala ceros ni mantiene vivo el enlace si el piloto se cae. Si se recarga la pestaña con
  el control, nadie manda y el dron entra en failsafe.
- **Armar el v1m**: al pulsar Armar, la pestaña (solo si está visible) manda ~500 ms de palancas en 0 y
  luego "armar", porque en modo vuelo el dron solo arma con control vigente (contratos.h).
- Con la pestaña del navegador oculta los temporizadores se frenan (~1 vez por segundo): no cambies de
  pestaña con el dron armado.
- Solo se pinta lo que manda la máquina elegida en el selector (con dos drones en línea, uno no arma
  ni desarma los mandos del otro).
