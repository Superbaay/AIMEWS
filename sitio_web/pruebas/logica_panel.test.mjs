// node --test pruebas/  (desde sitio_web/). Lógica pura de panel_control/logica_panel.js
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar, es_numero } from './cargar_script.mjs';

const ctx = cargar(['panel_control/logica_panel.js'], { es_numero });

test('L4-07: batería del v1m (voltaje total + número de celdas)', () => {
  const bateria = ctx.leer_bateria({ voltaje: 15.2, celdas: 4 });
  assert.equal(bateria.voltaje_total, 15.2);
  assert.equal(bateria.promedio_celda, 3.8);
  assert.ok(Math.abs(bateria.carga - 66.67) < 0.01, String(bateria.carga));
  assert.deepEqual([...bateria.celdas], [null, null, null, null, null, null]);
});

test('L4-07: batería del dron grande (c1..c6 y voltage)', () => {
  const bateria = ctx.leer_bateria({ voltage: 23.4, c1: 3.9, c2: 3.9, c3: 3.9, c4: 3.9, c5: 3.9, c6: 3.9 });
  assert.equal(bateria.voltaje_total, 23.4);
  assert.ok(Math.abs(bateria.carga - 75) < 1e-9);
  assert.equal(bateria.celdas[0], 3.9);
});

test('L4-07: sin datos de batería la carga es null', () => {
  assert.equal(ctx.leer_bateria({}).carga, null);
  assert.equal(ctx.leer_bateria(undefined).carga, null);
  assert.equal(ctx.leer_bateria({ voltaje: 15, celdas: 0 }).carga, null);
  assert.equal(ctx.leer_bateria({ voltaje: 'x', celdas: 4 }).voltaje_total, null);
});

test('L4-07: anillo de carga (número sin unidad, umbral 20 %, sin_dato)', () => {
  assert.deepEqual({ ...ctx.estado_anillo_carga(null) }, { carga: '0', clase: 'sin_dato' });
  assert.deepEqual({ ...ctx.estado_anillo_carga(NaN) }, { carga: '0', clase: 'sin_dato' });
  assert.deepEqual({ ...ctx.estado_anillo_carga(19.4) }, { carga: '19', clase: 'esta_baja' });
  assert.deepEqual({ ...ctx.estado_anillo_carga(20) }, { carga: '20', clase: '' });
  assert.deepEqual({ ...ctx.estado_anillo_carga(57.4) }, { carga: '57', clase: '' });
  assert.deepEqual({ ...ctx.estado_anillo_carga(130) }, { carga: '100', clase: '' });
  assert.equal(ctx.leer('umbral_carga_baja'), 20);
});

test('L4-01: roles con telemetría en vivo', () => {
  assert.equal(ctx.rol_con_telemetria('4'), true);
  assert.equal(ctx.rol_con_telemetria('O5-1'), true);
  for (const rol of ['1', '2', '3', undefined, 'admin']) assert.equal(ctx.rol_con_telemetria(rol), false);
});

test('L4-01: un 1008 ya no expulsa sin comprobar; "Role insuficiente" no reintenta', () => {
  assert.equal(ctx.clasificar_cierre_ws({ codigo: 1008, motivo: 'Unauthorized', rechazada: false }), 'verificar_sesion');
  assert.equal(ctx.clasificar_cierre_ws({ codigo: 1006, motivo: '', rechazada: true }), 'verificar_sesion');
  assert.equal(ctx.clasificar_cierre_ws({ codigo: 1008, motivo: 'Role insuficiente', rechazada: false }), 'sin_permiso');
  assert.equal(ctx.clasificar_cierre_ws({ codigo: 1006, motivo: '', rechazada: false }), 'reintentar');
  assert.equal(ctx.clasificar_cierre_ws({ codigo: 4000, motivo: 'Replaced by a new connection', rechazada: false }), 'reintentar');
});

test('L4-03: respuestas de la API a los comandos', () => {
  assert.equal(ctx.comando_entregado('Enviado a 1 dron(es)'), true);
  for (const texto of ['Ningún dron conectado', 'El dron x no admite paro_emergencia', 'Role insuficiente', 'Falta machine', undefined]) {
    assert.equal(ctx.comando_entregado(texto), false, String(texto));
  }
  assert.equal(ctx.rechazo_reintentable('Ningún dron conectado'), true);
  assert.equal(ctx.rechazo_reintentable('El dron x no admite paro_emergencia'), false);
  assert.equal(ctx.rechazo_reintentable('Role insuficiente'), false);
});

test('L4-16: aviso de desconexión de la máquina elegida', () => {
  const aviso = { tipo: 'error', machine: 'kanan_01', detalle: 'Dron kanan_01 desconectado' };
  assert.equal(ctx.es_aviso_desconexion(aviso, 'kanan_01'), true);
  assert.equal(ctx.es_aviso_desconexion(aviso, 'sim_02'), false);
  assert.equal(ctx.es_aviso_desconexion({ ...aviso, detalle: 'otro error' }, 'kanan_01'), false);
  assert.equal(ctx.es_aviso_desconexion(aviso, ''), false);
});

test('L4-06: el Home solo pinta la máquina elegida', () => {
  assert.equal(ctx.mensaje_de_maquina({ machine: 'A' }, 'A'), true);
  assert.equal(ctx.mensaje_de_maquina({ machine: 'B' }, 'A'), false);
  assert.equal(ctx.mensaje_de_maquina({ tipo: 'comando' }, 'A'), true);   // respuestas de la API sin machine
  assert.equal(ctx.mensaje_de_maquina({ machine: 'B' }, ''), true);
});

test('L4-02: no se cambia de máquina armado, calibrando o con un motor girando', () => {
  assert.match(ctx.motivo_no_cambiar_maquina({ armado: true }), /armado/);
  assert.match(ctx.motivo_no_cambiar_maquina({ armado: false, calibrando: true }), /calibración/);
  assert.match(ctx.motivo_no_cambiar_maquina({ armado: false, calibrando: false, probando_motor: true }), /motor/);
  assert.equal(ctx.motivo_no_cambiar_maquina({ armado: false, calibrando: false, probando_motor: false }), null);
});

test('L4-05: la posición para la geocerca debe ser reciente', () => {
  assert.equal(ctx.posicion_vigente(10_000, 14_000, 5000), true);
  assert.equal(ctx.posicion_vigente(10_000, 16_000, 5000), false);
  assert.equal(ctx.posicion_vigente(0, 1000, 5000), false);
});

test('R2F-02: texto de la geocerca que reporta el dron', () => {
  assert.equal(ctx.texto_geocerca_vuelo(undefined), 'Inactiva');
  assert.equal(ctx.texto_geocerca_vuelo({ activa: false }), 'Inactiva');
  assert.equal(ctx.texto_geocerca_vuelo({ activa: true, mision: 41, vigilando: false }), 'Misión 41 · en espera');
  assert.equal(ctx.texto_geocerca_vuelo({ activa: true, mision: 41, vigilando: true, distancia_m: 87.4, altura_m: 12.34 }),
    '87 m del home · 12.3 m de altura');
  assert.equal(ctx.texto_geocerca_vuelo({ activa: true, mision: 41, vigilando: true, distancia_m: 5, fin_pendiente: true }),
    '5 m del home · se quita al aterrizar');
});
