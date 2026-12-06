// R8A-04: con la API real el contador de rechazos de enlace_ws.js nunca llegaba a max_rechazos_seguidos. drone_ws_rt.panel_auth
// manda SIEMPRE, antes de leer el token, "WebSocket connection established" y "please send a password", y cualquier mensaje
// reiniciaba los contadores: un token que solo el /ws rechaza reconectaba cada 1 s para siempre.
// El WebSocket falso manda esos dos mensajes como la API real (igual que r7a13_token_viejo.test.mjs desde R8).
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


function enlace_contando(pagina) {
  const cuenta = { persistente: 0, reintentos: [] };
  let enlace;
  enlace = pagina.ctx.crear_enlace_ws({
    url: 'wss://api/ws', token: pagina.ctx.token_de_la_pagina ?? pagina.sesion.token,
    al_rechazo_persistente: () => { cuenta.persistente += 1; },
    al_reintento: (ms) => { cuenta.reintentos.push(ms); },
    al_mensaje: (m) => { if (m.message === 'Unauthorized') enlace.marcar_rechazada('Unauthorized'); },
  });
  return { enlace, cuenta };
}

test('R8A-04: los mensajes previos a la autenticación no reinician el contador: se rinde tras 3 rechazos', async () => {
  const pagina = abrir_pagina({ token_inicial: VIEJO, acepta_ws: () => false, acepta_http: () => true });
  const { enlace, cuenta } = enlace_contando(pagina);
  enlace.conectar();
  WS.creados[0].abrir();
  await ciclos_de_reconexion(pagina, 12);
  // Cada socket recibió los 2 mensajes previos y después "Unauthorized"
  const recibidos = WS.creados.length;
  assert.equal(recibidos, 3, 'se rinde tras max_rechazos_seguidos, no reconecta sin fin');
  assert.equal(cuenta.persistente, 1);
  assert.deepEqual(cuenta.reintentos, [1000, 2000], 'la espera crece: los mensajes previos no la reinician');
  assert.equal(enlace.detenido, true);
  assert.equal(pagina.pendientes((t) => t.ms < 60000).length, 0, 'ningún reintento programado');
  assert.ok(pagina.aviso() && !pagina.aviso().hidden, 'aviso para recargar');
});

test('R8A-04: una sesión aceptada ("Password received") sí reinicia los contadores', async () => {
  let acepta = true;
  const pagina = abrir_pagina({ token_inicial: VIEJO, acepta_ws: () => acepta, acepta_http: () => true });
  const { enlace, cuenta } = enlace_contando(pagina);
  enlace.conectar();
  WS.creados[0].abrir();                                // aceptada
  assert.equal(enlace.rechazada, false);
  // Dos rechazos (p. ej. la API reiniciando) y luego vuelve a aceptar
  acepta = false;
  WS.creados[0].readyState = 3;
  WS.creados[0].emitir('close', { code: 1008, reason: 'Unauthorized' });
  await esperar();
  pagina.correr((t) => t.ms < 60000);
  WS.creados.at(-1).abrir();                            // rechazada (2.º rechazo)
  await esperar();
  acepta = true;
  pagina.correr((t) => t.ms < 60000);
  WS.creados.at(-1).abrir();                            // aceptada: reinicia
  await esperar();
  assert.equal(enlace.detenido, false);
  assert.equal(cuenta.persistente, 0);
  // Tres rechazos seguidos más hacen falta para rendirse (el contador volvió a 0)
  acepta = false;
  const antes = WS.creados.length;
  WS.creados.at(-1).readyState = 3;
  WS.creados.at(-1).emitir('close', { code: 1008, reason: 'Unauthorized' });
  await ciclos_de_reconexion(pagina, 12);
  assert.equal(WS.creados.length - antes, 2, 'dos sockets nuevos tras el cierre: 3 rechazos en total desde la última aceptación');
  assert.equal(cuenta.persistente, 1);
  assert.equal(cuenta.reintentos.at(-2), 1000, 'la espera volvió a empezar en 1 s tras la sesión aceptada');
});

test('R8A-04: es_sesion_aceptada solo reconoce "Password received" o mensajes con tipo', () => {
  const pagina = abrir_pagina({ token_inicial: VIEJO });
  const { es_sesion_aceptada } = pagina.ctx;
  assert.equal(es_sesion_aceptada({ message: 'WebSocket connection established' }), false);
  assert.equal(es_sesion_aceptada({ message: 'please send a password' }), false);
  assert.equal(es_sesion_aceptada({ message: 'Unauthorized' }), false);
  assert.equal(es_sesion_aceptada(null), false);
  assert.equal(es_sesion_aceptada({ message: 'Password received' }), true);
  assert.equal(es_sesion_aceptada({ tipo: 'telemetria' }), true);
});
