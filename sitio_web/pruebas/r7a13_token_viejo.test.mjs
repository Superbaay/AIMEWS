// R7A-13: una pestaña abierta ya no se queda con el token con que cargó. Otra pestaña puede reemplazar el token guardado
// (cambio de contraseña propia en user_settings → reemplazar_token, o un inicio de sesión nuevo). Antes:
//   - el enlace de mandos volvía a mandar el token VIEJO en cada reconexión, cada 1 s y para siempre;
//   - al vencer el viejo, el temporizador de sesion_panel.js borraba el token NUEVO (cerraba todas las pestañas).
// Adaptado del arnés del auditor (r7app/panel/token_viejo.test.mjs) con las aserciones invertidas: falla con el código
// anterior y pasa con la corrección. Carga main.js + sesion_panel.js + logica_panel.js + enlace_ws.js reales.
// Correr: node --test pruebas/  (desde sitio_web/)
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar } from './cargar_script.mjs';
import { crear_documento, crear_almacen } from './dom_falso.mjs';

const jwt = (carga) => 'h.' + Buffer.from(JSON.stringify(carga)).toString('base64url') + '.f';
const ahora_s = Math.floor(Date.now() / 1000);
const VIEJO = jwt({ name: 'op', role: '4', type: 'user', tv: 1, exp: ahora_s + 3600 });
const NUEVO = jwt({ name: 'op', role: '4', type: 'user', tv: 2, exp: ahora_s + 86400 });
const OTRO = jwt({ name: 'otra_persona', role: '4', type: 'user', tv: 1, exp: ahora_s + 86400 });
const origen = 'https://superbaay.dev';
const esperar = () => new Promise((resolver) => setImmediate(resolver));

// WebSocket falso con la regla de la API (drone_ws_rt.panel_auth): al abrir manda SIEMPRE, antes de leer el token,
// "WebSocket connection established" y "please send a password" (R8A-04); token aceptado -> "Password received";
// rechazado -> {"message":"Unauthorized"} y cierre 1008. Orden real: open (el panel manda el token), los 2 mensajes
// previos y después la respuesta al token
class WS {
  static OPEN = 1; static CLOSED = 3; static CONNECTING = 0; static CLOSING = 2;
  static creados = [];
  static acepta = () => true;
  constructor(url) { this.url = url; this.readyState = 0; this.oy = {}; this.enviados = []; WS.creados.push(this); }
  addEventListener(n, f) { (this.oy[n] ??= []).push(f); }
  emitir(n, e = {}) { (this.oy[n] ?? []).forEach((f) => f(e)); }
  abrir() {
    this.readyState = 1;
    this.abriendo = true;
    this.emitir('open');
    this.abriendo = false;
    for (const texto of ['WebSocket connection established', 'please send a password']) {
      if (this.readyState !== 1) return;
      this.emitir('message', { data: JSON.stringify({ message: texto }) });
    }
    if (this.token_pendiente !== undefined) this.responder(this.token_pendiente);
  }
  close(code = 1000) { if (this.readyState === 3) return; this.readyState = 3; this.emitir('close', { code, reason: '' }); }
  send(texto) {
    this.enviados.push(texto);
    const { token } = JSON.parse(texto);
    if (this.abriendo) { this.token_pendiente = token; return; }
    this.responder(token);
  }
  responder(token) {
    if (WS.acepta(token)) { this.emitir('message', { data: JSON.stringify({ message: 'Password received' }) }); return; }
    this.emitir('message', { data: JSON.stringify({ message: 'Unauthorized' }) });
    this.readyState = 3;
    this.emitir('close', { code: 1008, reason: 'Unauthorized' });
  }
}

// Una página del panel (Control_dron) cargada con token_inicial. acepta_ws/acepta_http(token) deciden qué token sirve
function abrir_pagina({ token_inicial, acepta_ws = () => true, acepta_http = () => true }) {
  const almacen = crear_almacen({ samati_token: token_inicial });
  const almacen_pestana = crear_almacen();
  const timers = [];
  const navegaciones = [];
  const recargas = [];
  const oyentes_ventana = {};
  const ubicacion = {
    protocol: 'https:', hostname: 'superbaay.dev', host: 'superbaay.dev', origin: origen, search: '', hash: '',
    pathname: '/panel_control/Control_dron/index.html', href: origen + '/panel_control/Control_dron/index.html',
    replace: (url) => navegaciones.push(url), reload: () => recargas.push(1), assign: (url) => navegaciones.push(url),
  };
  const ventana = { localStorage: almacen, sessionStorage: almacen_pestana, location: ubicacion,
    addEventListener: (nombre, funcion) => { (oyentes_ventana[nombre] ??= []).push(funcion); } };
  ventana.top = ventana;
  const documento = crear_documento({ src_script: origen + '/panel_control/sesion_panel.js', sin_elemento: ['formulario_login', 'boton_retraer_lateral'] });
  WS.creados = [];
  WS.acepta = acepta_ws;
  const ctx = cargar(['main.js', 'panel_control/sesion_panel.js', 'panel_control/logica_panel.js', 'panel_control/enlace_ws.js'], {
    window: ventana, localStorage: almacen, sessionStorage: almacen_pestana, document: documento, location: ubicacion,
    navigator: { cookieEnabled: true }, history: { replaceState() {} },
    IntersectionObserver: class { observe() {} unobserve() {} }, requestAnimationFrame: () => {},
    atob: (s) => Buffer.from(s, 'base64').toString('binary'), TextDecoder, WebSocket: WS,
    // pedir_api (sesion_panel.js) manda el token GUARDADO: 200 si la API lo acepta, 401 si no
    fetch: async (_url, opciones) => (acepta_http(opciones.headers.Authorization.slice('Bearer '.length))
      ? { status: 200, ok: true, json: async () => [] }
      : { status: 401, ok: false, json: async () => ({}) }),
    setTimeout: (funcion, ms = 0) => { timers.push({ funcion, ms }); return timers.length; },
    clearTimeout: (id) => { if (timers[id - 1]) timers[id - 1].cancelado = true; },
  });
  const sesion = ctx.leer_sesion();
  ctx.mostrar_datos_sesion(sesion);                 // programa el vencimiento del token con que cargó
  const pendientes = (filtro = () => true) => timers.filter((t) => !t.hecho && !t.cancelado && filtro(t));
  const correr = (filtro) => { const t = pendientes(filtro)[0]; if (!t) return false; t.hecho = true; t.funcion(); return true; };
  const aviso = () => documento.body.children.find((hijo) => hijo.className === 'aviso_recargar_sesion') ?? null;
  return { ctx, sesion, almacen, timers, pendientes, correr, navegaciones, recargas, oyentes_ventana, aviso };
}

// Enlace como el de Control_dron/main.js (token: token_de_la_pagina, al_mensaje marca los rechazos)
function crear_enlace(pagina) {
  let enlace;
  enlace = pagina.ctx.crear_enlace_ws({
    // Lo que pasa la página. Con el código anterior a R7A-13 era sesion.token (token_de_la_pagina no existía)
    url: 'wss://api/ws', token: pagina.ctx.token_de_la_pagina ?? pagina.sesion.token,
    al_mensaje: (m) => { if (m.message === 'Unauthorized') enlace.marcar_rechazada('Unauthorized'); },
  });
  return enlace;
}

// Corre los reintentos (los temporizadores cortos; el de vencimiento dura horas) y abre cada socket nuevo
async function ciclos_de_reconexion(pagina, maximo = 8) {
  for (let ciclo = 0; ciclo < maximo; ciclo++) {
    await esperar();
    if (!pagina.correr((t) => t.ms < 60000)) break;
    const socket = WS.creados.at(-1);
    if (socket.readyState === 0) socket.abrir();
  }
  await esperar();
}

test('R7A-13 enlace_ws: tras reemplazar el token en otra pestaña, la reconexión manda el NUEVO y no entra en bucle', async () => {
  const pagina = abrir_pagina({ token_inicial: VIEJO, acepta_ws: (t) => t === pagina.almacen.getItem('samati_token'),
    acepta_http: (t) => t === pagina.almacen.getItem('samati_token') });
  const enlace = crear_enlace(pagina);
  enlace.conectar();
  WS.creados[0].abrir();                                            // conectado con VIEJO: todavía vale
  assert.equal(JSON.parse(WS.creados[0].enviados[0]).token, VIEJO);
  // Otra pestaña cambia la contraseña (reemplazar_token(NUEVO)) y la API corta este /ws en <= 10 s (panel_watchdog)
  pagina.almacen.setItem('samati_token', NUEVO);
  WS.creados[0].readyState = 3;
  WS.creados[0].emitir('close', { code: 1008, reason: 'Unauthorized' });
  await ciclos_de_reconexion(pagina);
  const enviados = WS.creados.slice(1).map((s) => (JSON.parse(s.enviados[0]).token === VIEJO ? 'VIEJO' : 'NUEVO'));
  assert.deepEqual(enviados, ['NUEVO'], 'una sola reconexión, con el token nuevo');
  assert.equal(enlace.rechazada, false);
  assert.equal(pagina.sesion.token, NUEVO, 'la página adoptó el token nuevo (misma persona y rol)');
  assert.deepEqual(pagina.navegaciones, [], 'no se fue al login');
  assert.equal(pagina.almacen.getItem('samati_token'), NUEVO);
});

test('R7A-13 sesion_panel: el temporizador del token viejo ya NO borra el token nuevo; pasa a vigilar el nuevo', () => {
  const pagina = abrir_pagina({ token_inicial: VIEJO });
  const temporizador = pagina.pendientes().at(-1);                // vencimiento del VIEJO (1 h)
  assert.ok(Math.abs(temporizador.ms - 3600 * 1000) < 5000, String(temporizador.ms));
  pagina.ctx.reemplazar_token(NUEVO);                             // user_settings/main.js (o login en otra pestaña)
  temporizador.hecho = true;
  temporizador.funcion();                                         // a la hora: vence el VIEJO
  assert.equal(pagina.ctx.leer_token(), NUEVO, 'el token nuevo (válido 24 h) sigue guardado');
  assert.deepEqual(pagina.navegaciones, []);
  assert.equal(pagina.sesion.token, NUEVO);
  const siguiente = pagina.pendientes().at(-1);
  assert.ok(Math.abs(siguiente.ms - 86400 * 1000) < 5000, 'reprogramado para el vencimiento del nuevo: ' + siguiente.ms);
});

test('R7A-13 sesion_panel: si el token sigue siendo el de la página, al vencer se borra y se va al login (como antes)', () => {
  const pagina = abrir_pagina({ token_inicial: VIEJO });
  const temporizador = pagina.pendientes().at(-1);
  temporizador.hecho = true;
  pagina.sesion.expira = ahora_s - 1;          // ya venció
  temporizador.funcion();
  assert.equal(pagina.ctx.leer_token(), null);
  assert.deepEqual(pagina.navegaciones, [origen + '/index.html']);
});

test('R7A-13: otra persona inició sesión en otra pestaña: no se manda ningún token, se pide recargar y su token no se borra', async () => {
  const pagina = abrir_pagina({ token_inicial: VIEJO });
  pagina.almacen.setItem('samati_token', OTRO);
  const enlace = crear_enlace(pagina);
  enlace.conectar();
  WS.creados[0].abrir();
  await ciclos_de_reconexion(pagina);
  assert.deepEqual(WS.creados[0].enviados, [], 'no manda el token de otra persona ni el viejo');
  assert.equal(WS.creados.length, 1, 'no reintenta');
  assert.equal(enlace.detenido, true);
  assert.ok(pagina.aviso() && !pagina.aviso().hidden && /Recarga/.test(pagina.aviso().texto_completo), 'aviso para recargar');
  // Al vencer el token de la página, el de la otra persona sigue guardado
  const vencimiento = pagina.pendientes((t) => t.ms > 60000).at(-1);
  pagina.sesion.expira = ahora_s - 1;
  vencimiento.hecho = true;
  vencimiento.funcion();
  assert.equal(pagina.almacen.getItem('samati_token'), OTRO);
});

test('R7A-13 enlace_ws: la API rechaza el /ws aunque la sesión sirve por HTTP: deja de reintentar y pide recargar', async () => {
  const pagina = abrir_pagina({ token_inicial: VIEJO, acepta_ws: () => false, acepta_http: () => true });
  let persistente = 0;
  let enlace;
  enlace = pagina.ctx.crear_enlace_ws({
    url: 'wss://api/ws', token: pagina.ctx.token_de_la_pagina ?? pagina.sesion.token, al_rechazo_persistente: () => { persistente += 1; },
    al_mensaje: (m) => { if (m.message === 'Unauthorized') enlace.marcar_rechazada('Unauthorized'); },
  });
  enlace.conectar();
  WS.creados[0].abrir();
  await ciclos_de_reconexion(pagina, 12);
  // max_rechazos_seguidos = 3 (enlace_ws.js); antes reintentaba sin fin (aquí, hasta el tope de 12 ciclos)
  assert.equal(WS.creados.length, 3, 'se rinde tras max_rechazos_seguidos intentos, no reintenta sin fin');
  assert.equal(persistente, 1);
  assert.equal(enlace.detenido, true);
  assert.equal(pagina.pendientes((t) => t.ms < 60000).length, 0, 'ningún reintento programado');
  assert.ok(pagina.aviso() && !pagina.aviso().hidden, 'aviso para recargar');
  assert.deepEqual(pagina.navegaciones, []);
});

test('R7A-13: el evento storage de otra pestaña adopta el token nuevo de la misma persona', async () => {
  const pagina = abrir_pagina({ token_inicial: VIEJO });
  pagina.almacen.setItem('samati_token', NUEVO);
  for (const oyente of pagina.oyentes_ventana.storage ?? []) oyente({ key: 'samati_token', newValue: NUEVO });
  pagina.correr((t) => t.ms === 0);
  assert.equal(pagina.sesion.token, NUEVO);
  const vencimiento = pagina.pendientes((t) => t.ms > 60000);
  assert.equal(vencimiento.length, 1, 'un solo temporizador de vencimiento');
  assert.ok(Math.abs(vencimiento[0].ms - 86400 * 1000) < 5000);
  assert.equal(pagina.aviso(), null, 'la misma persona no necesita recargar');
});
