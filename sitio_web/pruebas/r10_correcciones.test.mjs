// Auditoría R10 (panel web): R10A-03 ("pid" del dron con un eje en null) y la nota de main.js (#sesion= con un escape %
// mal formado). Cada prueba fallaba antes de la corrección. Correr desde sitio_web/: node --test pruebas/*.test.mjs
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar } from './cargar_script.mjs';
import { crear_documento, crear_elemento, crear_almacen } from './dom_falso.mjs';

const esperar = () => new Promise((r) => setTimeout(r, 30));
const origen = 'https://superbaay.dev';

// ---------- main.js: #sesion=%E0 ----------
test('nota R10: un #sesion= con un escape % mal formado no rompe main.js y se borra de la barra', () => {
  const reemplazos = [];
  const ventana = { localStorage: crear_almacen(), sessionStorage: crear_almacen() };
  ventana.top = ventana;
  const ctx = cargar(['main.js'], {
    window: ventana, navigator: { cookieEnabled: true },
    document: { currentScript: { src: origen + '/main.js' }, referrer: origen + '/index.html', cookie: '', addEventListener() {},
                getElementById: () => null, querySelector: () => null, querySelectorAll: () => [] },
    location: { protocol: 'https:', hostname: 'superbaay.dev', host: 'superbaay.dev', origin: origen, pathname: '/panel_control/index.html',
                search: '', hash: '#sesion=%E0', href: origen + '/panel_control/index.html#sesion=%E0', replace() {}, assign() {} },
    history: { replaceState: (_, __, url) => reemplazos.push(url) },
    IntersectionObserver: class { observe() {} unobserve() {} },
  });
  assert.deepEqual(reemplazos, ['/panel_control/index.html']);
  assert.equal(ctx.leer('token_en_memoria'), null);
});

// ---------- Control_dron/main.js: "pid" con un eje null ----------
class WS {
  static OPEN = 1; static CLOSED = 3; static CONNECTING = 0; static CLOSING = 2; static creados = [];
  constructor(url) { this.url = url; this.readyState = 0; this.oy = {}; this.enviados = []; WS.creados.push(this); }
  addEventListener(n, f) { (this.oy[n] ??= []).push(f); }
  emitir(n, e = {}) { (this.oy[n] ?? []).forEach((f) => f(e)); }
  send(t) { this.enviados.push(t); } close() { this.readyState = 3; }
}
const jwt = (carga) => 'h.' + Buffer.from(JSON.stringify(carga)).toString('base64url') + '.f';

async function abrir_control() {
  WS.creados.length = 0;
  const token = jwt({ name: 'op', role: '4', type: 'user', exp: Math.floor(Date.now() / 1000) + 3600 });
  const almacen = crear_almacen({ samati_token: token });
  const ubicacion = { protocol: 'https:', hostname: 'superbaay.dev', host: 'superbaay.dev', origin: origen, search: '', hash: '',
    pathname: '/panel_control/Control_dron/index.html', href: origen + '/panel_control/Control_dron/index.html', replace() {}, reload() {}, assign() {} };
  const ventana = { localStorage: almacen, sessionStorage: crear_almacen(), location: ubicacion, addEventListener() {} };
  ventana.top = ventana;
  const documento = crear_documento({ src_script: origen + '/panel_control/Control_dron/main.js', sin_elemento: ['formulario_login', 'boton_retraer_lateral'] });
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
  return { ctx, documento, ws };
}

const pid_v1m = (guinada) => ({ alabeo: { kp: 0.002, ki: 0, kd: 0 }, cabeceo: { kp: 0.002, ki: 0, kd: 0 }, guinada,
  nivel_alabeo: { kp: 3, ki: 0, kd: 0 }, nivel_cabeceo: { kp: 3, ki: 0, kd: 0 } });

test('R10A-03: un eje en null conserva su pestaña y el error del dron se muestra', async () => {
  const { documento, ws } = await abrir_control();
  ws.emitir('message', { data: JSON.stringify({ tipo: 'pid', machine: 'kanan_01', pid: pid_v1m({ kp: 0.004, ki: 0, kd: 0 }), guardado: true, error: null }) });
  ws.emitir('message', { data: JSON.stringify({ tipo: 'pid', machine: 'kanan_01', pid: pid_v1m(null), guardado: false,
    error: 'kp de alabeo fuera de rango (max 0.01)' }) });
  assert.match(documento.getElementById('respuesta_pid').textContent, /kp de alabeo fuera de rango/);
  documento.getElementById('boton_enviar_pid').emitir('click');
  const enviado = ws.enviados.map((t) => JSON.parse(t)).find((x) => x.action === 'pid');
  assert.ok(enviado, 'Enviar PID manda el comando');
  assert.deepEqual(Object.keys(enviado.pid), ['alabeo', 'cabeceo', 'guinada', 'nivel_alabeo', 'nivel_cabeceo']);
  assert.deepEqual(enviado.pid.guinada, { kp: 0.004, ki: 0, kd: 0 }, 'guiñada se queda con el valor que ya tenía el panel');
});
