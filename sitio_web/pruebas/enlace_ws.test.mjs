// enlace_ws.js (L4-01): un 1008 ya no saca al login sin comprobar la sesión por HTTP
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar, es_numero } from './cargar_script.mjs';

class WebSocketFalso {
  static CONNECTING = 0; static OPEN = 1; static CLOSING = 2; static CLOSED = 3;
  static creados = [];
  constructor(url) { this.url = url; this.readyState = 0; this.enviados = []; this.oyentes = {}; WebSocketFalso.creados.push(this); }
  addEventListener(nombre, funcion) { (this.oyentes[nombre] ??= []).push(funcion); }
  send(texto) { this.enviados.push(texto); }
  emitir(nombre, evento = {}) { (this.oyentes[nombre] ?? []).forEach((funcion) => funcion(evento)); }
  abrir() { this.readyState = 1; this.emitir('open'); }
  cerrar(code, reason = '') { this.readyState = 3; this.emitir('close', { code, reason }); }
}

function preparar(respuesta_http) {
  WebSocketFalso.creados = [];
  const registro = { salidas: 0, sin_permiso: 0, reintentos: [], rechazos: 0, pedidos: [] };
  const temporizadores = [];
  const ctx = cargar(['panel_control/logica_panel.js', 'panel_control/enlace_ws.js'], {
    es_numero,
    WebSocket: WebSocketFalso,
    // Lo que hace sesion_panel.pedir_api: 401 -> salir_del_panel() y Error('sesion_invalida'); otro error -> error.estado
    pedir_api: async (ruta) => {
      registro.pedidos.push(ruta);
      if (respuesta_http === 401) { registro.salidas += 1; throw new Error('sesion_invalida'); }
      if (respuesta_http === 403) throw Object.assign(new Error('403'), { estado: 403 });
      return [];
    },
    salir_del_panel: () => { registro.salidas += 1; },
    setTimeout: (funcion, ms) => { temporizadores.push({ funcion, ms }); return temporizadores.length; },
    clearTimeout: () => {},
  });
  const enlace = ctx.crear_enlace_ws({
    url: 'ws://x/ws', token: 'tok', al_mensaje: () => {},
    al_rechazo: () => { registro.rechazos += 1; },
    al_sin_permiso: () => { registro.sin_permiso += 1; },
    al_reintento: (ms) => registro.reintentos.push(ms),
  });
  return { enlace, registro, temporizadores };
}

const esperar = () => new Promise((resolver) => setImmediate(resolver));

test('token en el primer mensaje, no en la URL', () => {
  const { enlace } = preparar(200);
  enlace.conectar();
  const socket = WebSocketFalso.creados[0];
  socket.abrir();
  assert.equal(socket.url, 'ws://x/ws');
  assert.deepEqual(JSON.parse(socket.enviados[0]), { token: 'tok' });
});

test('rol 3: 1008 "Unauthorized" + 403 por HTTP -> sin permiso, la sesión sigue y no se reintenta', async () => {
  const { enlace, registro, temporizadores } = preparar(403);
  enlace.conectar();
  const socket = WebSocketFalso.creados[0];
  socket.abrir();
  socket.emitir('message', { data: JSON.stringify({ message: 'Unauthorized' }) });
  enlace.marcar_rechazada('Unauthorized');
  socket.cerrar(1008, 'Unauthorized');
  await esperar();
  assert.deepEqual(registro.pedidos, ['/ws/drones']);
  assert.equal(registro.salidas, 0, 'no debe volver al login');
  assert.equal(registro.sin_permiso, 1);
  assert.equal(enlace.sin_permiso, true);
  assert.equal(temporizadores.length, 0, 'no debe programar reconexión');
  enlace.conectar();
  assert.equal(WebSocketFalso.creados.length, 1, 'conectar() ya no abre otro socket');
});

test('API futura con reason "Role insuficiente": sin permiso sin pedir nada por HTTP', async () => {
  const { enlace, registro } = preparar(200);
  enlace.conectar();
  WebSocketFalso.creados[0].cerrar(1008, 'Role insuficiente');
  await esperar();
  assert.equal(registro.pedidos.length, 0);
  assert.equal(registro.sin_permiso, 1);
  assert.equal(registro.salidas, 0);
});

test('token vencido: 1008 + 401 por HTTP -> vuelve al login (una vez)', async () => {
  const { enlace, registro } = preparar(401);
  enlace.conectar();
  WebSocketFalso.creados[0].cerrar(1008, 'Unauthorized');
  await esperar();
  assert.equal(registro.salidas, 1);
  assert.equal(registro.sin_permiso, 0);
});

test('1008 pero HTTP responde bien: rechazo pasajero, se reintenta', async () => {
  const { enlace, registro, temporizadores } = preparar(200);
  enlace.conectar();
  WebSocketFalso.creados[0].cerrar(1008, 'Unauthorized');
  await esperar();
  assert.equal(registro.salidas, 0);
  assert.deepEqual(registro.reintentos, [1000]);
  assert.equal(enlace.rechazada, false);
  temporizadores[0].funcion();
  assert.equal(WebSocketFalso.creados.length, 2);
});

test('corte normal (1006): reconexión con espera creciente, sin preguntar por HTTP', () => {
  const { enlace, registro } = preparar(200);
  enlace.conectar();
  WebSocketFalso.creados[0].cerrar(1006);
  assert.deepEqual(registro.reintentos, [1000]);
  assert.equal(registro.pedidos.length, 0);
});
