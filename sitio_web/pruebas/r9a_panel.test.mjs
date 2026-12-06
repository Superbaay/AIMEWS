// Auditoría R9 (panel web): R9A-02 (Descartar con confirmación y Reabrir), R9A-07 (token de la página en HTTP),
// R9A-08 ("Ver foto" descarta respuestas tardías) y R9A-09 ("pid" del dron con "__proto__"). Cada prueba fallaba antes.
// Correr desde sitio_web/: node --test pruebas/*.test.mjs
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar, es_numero, distancia_m } from './cargar_script.mjs';
import { crear_documento, crear_elemento, crear_almacen } from './dom_falso.mjs';

const esperar = () => new Promise((r) => setTimeout(r, 30));
function diferido() { let resolver; const promesa = new Promise((r) => { resolver = r; }); return { promesa, resolver }; }

// ---------- misiones/main.js ----------
function abrir_misiones({ alertas, fetch_foto }) {
  const pestanas = ['pestana_rutas', 'pestana_misiones', 'pestana_alertas'].map((id) => {
    const p = crear_elemento('button', id); p.setAttribute('aria-controls', 'panel_' + id); return p;
  });
  const documento = crear_documento({ src_script: 'https://superbaay.dev/panel_control/misiones/main.js', consultas: { '.pestana_misiones': pestanas } });
  const parches = [];          // copiados con JSON: los objetos del vm son de otro realm (deepEqual los distingue)
  const crear_original = documento.createElement;
  documento.createElement = (etiqueta) => { const e = crear_original(etiqueta); Object.defineProperty(e, 'childElementCount', { get: () => e.children.length }); return e; };
  let temporizadores = 0;
  const ctx = cargar(['panel_control/plan_mision.js', 'panel_control/misiones/main.js'], {
    document: documento, es_numero, distancia_m, Blob,
    leer_sesion: () => ({ nombre: 'op', rol: '4', token: 't', tipo: 'user' }),
    mostrar_datos_sesion() {}, salir_del_panel() {}, sesion_rechazada() {}, mostrar_resultado() {}, guardar_preferencia() {},
    leer_preferencia: () => null, formatear_fecha: () => 'fecha', token_para_pedir: () => 't', api_url: 'https://api',
    matchMedia: () => ({ matches: false, addEventListener() {} }),
    fetch: fetch_foto ?? (async () => ({ status: 200, ok: true, json: async () => [] })),
    pedir_api: async (ruta) => (ruta.startsWith('/alerts') ? alertas : ruta === '/mapa/zonas' ? { type: 'FeatureCollection', features: [] } : []),
    enviar_json: async (ruta, metodo, cuerpo) => { parches.push(JSON.parse(JSON.stringify({ ruta, metodo, cuerpo }))); return {}; },
    // con_confirmacion guarda el id del temporizador: tiene que ser distinto de 0, como en el navegador
    setTimeout: () => { temporizadores += 1; return temporizadores; }, clearTimeout() {}, setInterval: () => 0, clearInterval() {},
  });
  const boton = (numero, texto) => {
    const tarjeta = documento.getElementById('lista_alertas').children.find((t) => t.dataset.numero === String(numero));
    const acciones = tarjeta.children.find((h) => h.className === 'tarjeta_mision_acciones');
    return acciones?.children.find((b) => b.textContent === texto) ?? null;
  };
  return { ctx, documento, parches, boton };
}
const alerta = (number, estado = 'pendiente') => ({ number, estado, profundidad_m: 0.4, umbral_m: 0.2, machine: 'kanan_01', mission_number: 7, indice: 0, latitud: 21.1, longitud: -86.8, foto: true, date: null });

test('R9A-02: "Descartar" y "Atendida" piden un segundo clic', async () => {
  const pagina = abrir_misiones({ alertas: [alerta(41), alerta(42)] });
  await esperar();
  const descartar = pagina.boton(41, 'Descartar');
  descartar.emitir('click');
  await esperar();
  assert.equal(pagina.parches.length, 0, 'un solo clic no descarta la alerta');
  assert.match(descartar.textContent, /otra vez/);
  descartar.emitir('click');
  await esperar();
  assert.deepEqual(pagina.parches, [{ ruta: '/alerts/41', metodo: 'PATCH', cuerpo: { estado: 'descartada' } }]);
  const atendida = pagina.boton(42, 'Atendida');
  atendida.emitir('click');
  await esperar();
  assert.equal(pagina.parches.length, 1);
  atendida.emitir('click');
  await esperar();
  assert.deepEqual(pagina.parches[1], { ruta: '/alerts/42', metodo: 'PATCH', cuerpo: { estado: 'atendida' } });
});

test('R9A-02: una alerta atendida o descartada se puede reabrir desde la lista', async () => {
  const pagina = abrir_misiones({ alertas: [alerta(50, 'descartada'), alerta(51, 'atendida')] });
  await esperar();
  assert.equal(pagina.boton(50, 'Descartar'), null);
  pagina.boton(50, 'Reabrir').emitir('click');
  pagina.boton(51, 'Reabrir').emitir('click');
  await esperar();
  assert.deepEqual(pagina.parches.map((p) => [p.ruta, p.cuerpo.estado]), [['/alerts/50', 'pendiente'], ['/alerts/51', 'pendiente']]);
});

test('R9A-08: "Ver foto" descarta la respuesta tardía y el diálogo dice de qué alerta es', async () => {
  const fotos = new Map();
  const fetch_foto = (url) => {
    const n = Number(/alerts\/(\d+)\/foto/.exec(url)?.[1]);
    if (!fotos.has(n)) fotos.set(n, diferido());
    return fotos.get(n).promesa;
  };
  const pagina = abrir_misiones({ alertas: [alerta(5), alerta(6)], fetch_foto });
  await esperar();
  pagina.boton(5, 'Ver foto').emitir('click');
  pagina.boton(6, 'Ver foto').emitir('click');
  const respuesta = (n) => ({ status: 200, ok: true, blob: async () => new Blob(['foto de la alerta ' + n], { type: 'image/jpeg' }) });
  fotos.get(6).resolver(respuesta(6));
  await esperar();
  fotos.get(5).resolver(respuesta(5));                   // la #5 llega DESPUÉS
  await esperar();
  const imagen = pagina.documento.getElementById('imagen_alerta');
  const mostrado = await (await fetch(imagen.src)).text();
  assert.equal(mostrado, 'foto de la alerta 6');
  assert.match(imagen.alt, /#6$/);
  assert.equal(pagina.documento.getElementById('titulo_foto').textContent, 'Alerta #6');
});

// ---------- sesion_panel.js: HTTP con el token de la página ----------
const jwt = (carga) => 'h.' + Buffer.from(JSON.stringify(carga)).toString('base64url') + '.f';
const ahora_s = Math.floor(Date.now() / 1000);

function abrir_sesion(token_inicial, respuesta = { status: 200, ok: true, json: async () => ({ number: 1 }) }) {
  const almacen = crear_almacen({ samati_token: token_inicial });
  const reemplazos = [];
  const ubicacion = { protocol: 'https:', hostname: 'superbaay.dev', host: 'superbaay.dev', origin: 'https://superbaay.dev', search: '', hash: '',
    pathname: '/panel_control/engineer_log/index.html', href: 'https://superbaay.dev/panel_control/engineer_log/index.html',
    replace(url) { reemplazos.push(url); }, reload() {}, assign() {} };
  const ventana = { localStorage: almacen, sessionStorage: crear_almacen(), location: ubicacion, addEventListener() {} };
  ventana.top = ventana;
  const documento = crear_documento({ src_script: 'https://superbaay.dev/panel_control/sesion_panel.js', sin_elemento: ['formulario_login', 'boton_retraer_lateral'] });
  const autorizaciones = [];
  const ctx = cargar(['main.js', 'panel_control/sesion_panel.js'], {
    window: ventana, localStorage: almacen, sessionStorage: ventana.sessionStorage, document: documento, location: ubicacion,
    navigator: { cookieEnabled: true }, history: { replaceState() {} }, IntersectionObserver: class { observe() {} unobserve() {} },
    requestAnimationFrame() {}, atob: (s) => Buffer.from(s, 'base64').toString('binary'), TextDecoder,
    fetch: async (_url, opciones) => { autorizaciones.push(opciones.headers.Authorization.slice(7)); return respuesta; },
    setTimeout: () => 0, clearTimeout() {},
  });
  ctx.mostrar_datos_sesion(ctx.leer_sesion());
  return { ctx, almacen, autorizaciones, reemplazos };
}

test('R9A-07: con la sesión de OTRA persona guardada, pedir_api no manda su token (ni ningún otro)', async () => {
  const de_ana = jwt({ name: 'ana', role: 'O5-1', type: 'user', exp: ahora_s + 3600 });
  const de_beto = jwt({ name: 'beto', role: '4', type: 'user', exp: ahora_s + 3600 });
  const s = abrir_sesion(de_ana);
  s.almacen.setItem('samati_token', de_beto);              // "beto" inicia sesión en otra pestaña
  await assert.rejects(s.ctx.enviar_json('/engineer_log/new', 'POST', { name: 'x' }), /otra pestaña/);
  assert.deepEqual(s.autorizaciones, [], 'no sale ninguna petición');
  assert.equal(s.almacen.getItem('samati_token'), de_beto, 'el token de beto no se toca');
});

test('R9A-07: la misma persona con un token nuevo (cambió su contraseña) sigue con el nuevo', async () => {
  const viejo = jwt({ name: 'ana', role: 'O5-1', type: 'user', exp: ahora_s + 3600, tv: 1 });
  const nuevo = jwt({ name: 'ana', role: 'O5-1', type: 'user', exp: ahora_s + 7200, tv: 2 });
  const s = abrir_sesion(viejo);
  await s.ctx.pedir_api('/engineer_log');
  s.almacen.setItem('samati_token', nuevo);
  await s.ctx.pedir_api('/engineer_log');
  assert.deepEqual(s.autorizaciones, [viejo, nuevo]);
});

test('R9A-07: un 401 con el token de la página no borra el token que otra persona guardó después', async () => {
  const de_ana = jwt({ name: 'ana', role: 'O5-1', type: 'user', exp: ahora_s + 3600 });
  const de_beto = jwt({ name: 'beto', role: '4', type: 'user', exp: ahora_s + 3600 });
  const s = abrir_sesion(de_ana, { status: 401, ok: false, json: async () => ({}) });
  // beto guarda su token mientras la petición de ana está en vuelo
  const original = s.ctx.fetch;
  s.ctx.fetch = async (url, opciones) => { const r = await original(url, opciones); s.almacen.setItem('samati_token', de_beto); return r; };
  await assert.rejects(s.ctx.pedir_api('/engineer_log'), /sesion_invalida/);
  assert.equal(s.autorizaciones[0], de_ana);
  assert.equal(s.almacen.getItem('samati_token'), de_beto);
  assert.equal(s.reemplazos.length, 1, 'esta pestaña va al inicio de sesión');
});

// ---------- Control_dron/main.js: "pid" con "__proto__" ----------
class WS {
  static OPEN = 1; static CLOSED = 3; static CONNECTING = 0; static CLOSING = 2; static creados = [];
  constructor(url) { this.url = url; this.readyState = 0; this.oy = {}; this.enviados = []; WS.creados.push(this); }
  addEventListener(n, f) { (this.oy[n] ??= []).push(f); }
  emitir(n, e = {}) { (this.oy[n] ?? []).forEach((f) => f(e)); }
  send(t) { this.enviados.push(t); } close() { this.readyState = 3; }
}

test('R9A-09: un "pid" del dron con "__proto__" no toca Object.prototype ni llega a "Enviar PID"', async () => {
  const token = jwt({ name: 'op', role: '4', type: 'user', exp: ahora_s + 3600 });
  const almacen = crear_almacen({ samati_token: token });
  const ubicacion = { protocol: 'https:', hostname: 'superbaay.dev', host: 'superbaay.dev', origin: 'https://superbaay.dev', search: '', hash: '',
    pathname: '/panel_control/Control_dron/index.html', href: 'https://superbaay.dev/panel_control/Control_dron/index.html', replace() {}, reload() {}, assign() {} };
  const ventana = { localStorage: almacen, sessionStorage: crear_almacen(), location: ubicacion, addEventListener() {} };
  ventana.top = ventana;
  const documento = crear_documento({ src_script: 'https://superbaay.dev/panel_control/Control_dron/main.js', sin_elemento: ['formulario_login', 'boton_retraer_lateral'] });
  const generico = crear_elemento('div');
  documento.querySelector = () => generico;
  const ampliar = (e) => { if (!e || e.ampliado) return e; e.ampliado = true; e.parentElement = crear_elemento('div'); e.querySelector = () => generico; e.prepend = (...h) => e.children.unshift(...h); e.decode = async () => {}; e.options = []; e.lastElementChild = null; return e; };
  const por_id_original = documento.getElementById; documento.getElementById = (id) => ampliar(por_id_original(id));
  const crear_original = documento.createElement; documento.createElement = (t) => ampliar(crear_original(t));
  ampliar(generico);
  documento.activeElement = null; documento.fullscreenEnabled = true;
  const ctx = cargar(['main.js', 'panel_control/sesion_panel.js', 'panel_control/logica_panel.js', 'panel_control/enlace_ws.js', 'panel_control/Control_dron/main.js'], {
    window: ventana, localStorage: almacen, sessionStorage: ventana.sessionStorage, document: documento, location: ubicacion,
    navigator: { cookieEnabled: true }, history: { replaceState() {} }, IntersectionObserver: class { observe() {} unobserve() {} },
    requestAnimationFrame() {}, atob: (s) => Buffer.from(s, 'base64').toString('binary'), TextDecoder, WebSocket: WS, structuredClone, Option: class { constructor(t, v) { this.text = t; this.value = v; } },
    fetch: async () => ({ status: 200, ok: true, json: async () => [] }),
    setTimeout: () => 0, clearTimeout() {}, setInterval: () => 0, clearInterval() {},
  });
  await esperar();
  const ws = WS.creados.find((s) => s.url.endsWith('/ws'));
  ws.readyState = 1; ws.emitir('open');
  ws.emitir('message', { data: JSON.stringify({ message: 'Password received' }) });
  const antes_node = Object.keys(Object.prototype);
  const antes_vm = ctx.leer('Object.keys(Object.prototype)');
  try {
    ws.emitir('message', { data: '{"tipo":"pid","machine":"kanan_01","pid":{"alabeo":{"kp":1,"ki":0,"kd":0},"__proto__":{"kp":4.5,"ki":3,"kd":0.25},"constructor":{"kp":1,"ki":0,"kd":0},"nivel_alabeo":{"kp":3,"ki":0,"kd":0}}}' });
    assert.deepEqual(Object.keys(Object.prototype), antes_node);
    assert.deepEqual([...ctx.leer('Object.keys(Object.prototype)')], [...antes_vm]);
    assert.equal(({}).kp, undefined);
    documento.getElementById('boton_enviar_pid').emitir('click');
    const enviado = ws.enviados.map((t) => JSON.parse(t)).find((x) => x.action === 'pid');
    assert.ok(enviado, 'Enviar PID manda el comando');
    assert.deepEqual(Object.keys(enviado.pid), ['alabeo', 'nivel_alabeo']);
  } finally {
    for (const g of ['kp', 'ki', 'kd']) delete Object.prototype[g];
  }
});
