// Lógica pura del panel (sin DOM ni red): la usan el Home (main.js), Control_dron (main.js y mapa_vivo.js) y
// enlace_ws.js. Script clásico: funciones y constantes GLOBALES, como el resto del panel.
// Depende solo de es_numero (sesion_panel.js). Pruebas: sitio_web/pruebas/logica_panel.test.mjs (node --test).

// ===== Roles =====
// /ws y la cámara solo aceptan estos roles (drone_ws_rt.panel_roles y camera_rt.py)
const roles_telemetria = ['4', 'O5-1'];

function rol_con_telemetria(rol) {
  return roles_telemetria.includes(rol);
}

// ===== Batería =====
// Escala lineal de una LiPo por celda: aproximada (la curva real de descarga es plana en el centro)
const voltaje_celda_minimo_lipo = 3.0;
const voltaje_celda_maximo_lipo = 4.2;
// Debajo de este porcentaje el anillo del Home se pinta en rojo (.esta_baja)
const umbral_carga_baja = 20;

// Dos formatos de "batery" en la telemetría:
//   dron grande y simulador (batery_6s): c1..c6 = voltaje de cada celda, voltage = total, current, temperature
//   dron v1m (PROTOCOLO.md §2.2):        voltaje = total y celdas = cuántas celdas tiene la batería (p. ej. 4)
// Devuelve { voltaje_total, celdas, promedio_celda, carga }:
//   celdas: los 6 voltajes por celda (null donde no hay dato; el v1m no los manda por separado)
//   promedio_celda: promedio de las celdas válidas o, si no hay, voltaje / celdas del v1m (null sin dato)
//   carga: 0 a 100 con la escala lineal de arriba (null sin dato)
function leer_bateria(batery) {
  const datos = batery && typeof batery === 'object' ? batery : {};
  const celdas = [datos.c1, datos.c2, datos.c3, datos.c4, datos.c5, datos.c6].map((valor) => (es_numero(valor) ? valor : null));
  const validas = celdas.filter((valor) => valor !== null);
  const hay_total_v1m = es_numero(datos.voltaje) && es_numero(datos.celdas) && datos.celdas > 0;
  let promedio_celda = null;
  if (validas.length) promedio_celda = validas.reduce((suma, valor) => suma + valor, 0) / validas.length;
  else if (hay_total_v1m) promedio_celda = datos.voltaje / datos.celdas;
  const voltaje_total = es_numero(datos.voltage) ? datos.voltage : es_numero(datos.voltaje) ? datos.voltaje : null;
  return { voltaje_total, celdas, promedio_celda, carga: carga_por_celda(promedio_celda) };
}

function carga_por_celda(voltaje_celda) {
  if (!es_numero(voltaje_celda)) return null;
  const nivel = (voltaje_celda - voltaje_celda_minimo_lipo) / (voltaje_celda_maximo_lipo - voltaje_celda_minimo_lipo);
  return Math.min(1, Math.max(0, nivel)) * 100;
}

// Anillo de carga del Home. styless.css registra --carga como <number> (sin unidad) y lo usa como calc(var(--carga) * 1%):
// por eso se manda "57", no "57%". clase: 'esta_baja' (< umbral_carga_baja, aro rojo), 'sin_dato' (aro vacío y
// atenuado) o '' (normal)
function estado_anillo_carga(carga) {
  if (!es_numero(carga)) return { carga: '0', clase: 'sin_dato' };
  const redondeada = Math.round(Math.min(100, Math.max(0, carga)));
  return { carga: String(redondeada), clase: redondeada < umbral_carga_baja ? 'esta_baja' : '' };
}

// ===== Enlace /ws =====
// Qué hacer cuando se cierra el socket:
//   'sin_permiso'      la API dijo que el rol no alcanza: no se reintenta y la sesión sigue (el resto del panel sirve)
//   'verificar_sesion' 1008 o "Unauthorized" sin más detalle: hoy la API manda lo mismo para un token inválido y para un
//                      rol insuficiente, así que se pregunta por HTTP (401 = sesión terminada, 403 = sin permiso)
//   'reintentar'       cualquier otro cierre (red, reinicio de la API): reconexión con espera creciente
function clasificar_cierre_ws({ codigo, motivo, rechazada }) {
  if (motivo === 'Role insuficiente') return 'sin_permiso';
  if (codigo === 1008 || rechazada) return 'verificar_sesion';
  return 'reintentar';
}

// ===== Respuestas de la API a los comandos (drone_ws_rt.panel_command) =====
function comando_entregado(texto) {
  return typeof texto === 'string' && texto.startsWith('Enviado a');
}

// Un rechazo que puede arreglarse solo (el dron se reconecta) vale la pena reintentarlo; "no admite", "Role insuficiente",
// "Falta machine" o "Invalid fields" van a dar lo mismo cada vez
function rechazo_reintentable(texto) {
  return texto === 'Ningún dron conectado';
}

// {"tipo":"error","machine":X,"detalle":"Dron X desconectado"} (drone_ws_rt, al cerrarse el socket del dron)
function es_aviso_desconexion(mensaje, maquina) {
  return Boolean(mensaje) && mensaje.tipo === 'error' && Boolean(maquina) && mensaje.machine === maquina
    && typeof mensaje.detalle === 'string' && /desconectado/i.test(mensaje.detalle);
}

// Lo que manda un dron trae "machine"; sin máquina elegida se acepta todo y un mensaje sin "machine" (de la API) también
function mensaje_de_maquina(mensaje, maquina) {
  if (!maquina || typeof mensaje?.machine !== 'string') return true;
  return mensaje.machine === maquina;
}

// ===== Control_dron =====
// Motivo por el que NO se puede cambiar de máquina (null = se puede). Con el dron armado, calibrando o con un motor
// girando, cambiar dejaría al dron anterior sin palancas y el PARO apuntaría a la máquina nueva
function motivo_no_cambiar_maquina({ armado, calibrando, probando_motor }) {
  if (armado) return 'El dron está armado: desármalo (o usa el PARO) antes de cambiar de máquina.';
  if (calibrando) return 'Hay una calibración de ESC en curso: termínala o cancélala antes de cambiar de máquina.';
  if (probando_motor) return 'Hay un motor girando en el banco: suéltalo antes de cambiar de máquina.';
  return null;
}

// Geocerca de misión como la ve el dron v1m (telemetría vuelo.geocerca, PROTOCOLO.md, R2F-02):
// {activa, mision, vigilando, fin_pendiente, distancia_m, altura_m}. Devuelve el texto del dato "Geocerca"
function texto_geocerca_vuelo(geocerca) {
  if (!geocerca || typeof geocerca !== 'object' || geocerca.activa !== true) return 'Inactiva';
  const mision = Number.isInteger(geocerca.mision) ? `Misión ${geocerca.mision}` : 'Misión';
  let texto;
  if (geocerca.vigilando === true && es_numero(geocerca.distancia_m)) {
    texto = `${Math.round(geocerca.distancia_m)} m del home`;
    if (es_numero(geocerca.altura_m)) texto += ` · ${geocerca.altura_m.toFixed(1)} m de altura`;
  } else {
    texto = `${mision} · en espera`;
  }
  if (geocerca.fin_pendiente === true) texto += ' · se quita al aterrizar';
  return texto;
}

// La posición del dron solo sirve para la geocerca si llegó hace poco
function posicion_vigente(ultima_posicion_ms, ahora_ms, maximo_ms) {
  return es_numero(ultima_posicion_ms) && ultima_posicion_ms > 0 && ahora_ms - ultima_posicion_ms <= maximo_ms;
}
