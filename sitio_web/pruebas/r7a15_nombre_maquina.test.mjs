// R7A-15: machine_settings/main.js usaba nombres de 3 a 32 caracteres (la API admite 40, base_model_bm.patron_nombre) y
// validaba el nombre aunque no cambiara: una máquina con un nombre largo o antiguo no se podía editar ni para cambiar
// su modelo o su descripción. Correr: node --test pruebas/  (desde sitio_web/)
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar } from './cargar_script.mjs';

// Sin sesión la página solo llama a salir_del_panel: así se cargan sus funciones de nivel superior sin DOM
const ctx = cargar(['panel_control/machine_settings/main.js'], { leer_sesion: () => null, salir_del_panel: () => {} });
const revisar = (...argumentos) => ctx.revisar_nombre_maquina(...argumentos);

test('R7A-15: el patrón del panel es el de la API (3 a 40)', () => {
  const patron = ctx.leer('patron_nombre_maquina');
  assert.equal(patron.test('a'.repeat(40)), true);
  assert.equal(patron.test('a'.repeat(33)), true);
  assert.equal(patron.test('a'.repeat(41)), false);
  assert.equal(patron.test('ab'), false);
  assert.equal(patron.test('dron v1'), false);
});

test('R7A-15: el alta acepta un nombre de 33 a 40 caracteres que la API acepta', () => {
  const nombre = 'dron_de_pruebas_del_laboratorio_v1m_01';      // 38
  assert.deepEqual({ ...revisar(nombre, [], null) }, { nombre, error: null });
  assert.match(revisar('x'.repeat(41), [], null).error, /3 a 40/);
});

test('R7A-15: editar sin cambiar el nombre no lo valida (nombre largo o antiguo)', () => {
  const antiguo = { number: 7, name: 'dron viejo' };                // con espacio: ya no cumple las reglas de un alta
  assert.deepEqual({ ...revisar('dron viejo', [antiguo], antiguo) }, { nombre: 'dron viejo', error: null });
  assert.deepEqual({ ...revisar('  dron viejo ', [antiguo], antiguo) }, { nombre: 'dron viejo', error: null });
  const largo = { number: 8, name: 'z'.repeat(40) };
  assert.equal(revisar(largo.name, [largo], largo).error, null);
});

test('R7A-15: un nombre NUEVO sí se valida (reglas y duplicados)', () => {
  const propia = { number: 7, name: 'dron_a' };
  const otra = { number: 9, name: 'dron_b' };
  assert.match(revisar('ab', [propia, otra], propia).error, /3 a 40/);
  assert.match(revisar('dron_b', [propia, otra], propia).error, /Ya existe/);
  assert.deepEqual({ ...revisar(' dron_c ', [propia, otra], propia) }, { nombre: 'dron_c', error: null });
  assert.match(revisar('dron_a', [propia, otra], null).error, /Ya existe/, 'en el alta el nombre de otra máquina es duplicado');
});
