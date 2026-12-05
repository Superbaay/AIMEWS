// Contrato nuevo de iniciar_mision (docs/mapa/contratos_mapa.md §7): el panel manda solo plan_number y tipo
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar, es_numero, distancia_m } from './cargar_script.mjs';

const ctx = cargar(['panel_control/plan_mision.js'], { es_numero, distancia_m });
const copia = (valor) => JSON.parse(JSON.stringify(valor));

test('cuerpo_mision_plan: solo plan_number y tipo, nunca waypoints', () => {
  const cuerpo = copia(ctx.cuerpo_mision_plan({ number: 12, nombre: 'Puente', firma: '{}' }, 'inundado'));
  assert.deepEqual(cuerpo, { plan_number: 12, tipo: 'inundado' });
  assert.deepEqual(copia(ctx.cuerpo_mision_plan({ number: 3 }, 'otro')), { plan_number: 3, tipo: 'seco' });
  for (const plan of [null, undefined, {}, { number: 0 }, { number: 1.5 }, { number: '4' }]) {
    assert.equal(ctx.cuerpo_mision_plan(plan, 'seco'), null, JSON.stringify(plan));
  }
});

test('explicar_respuesta_mision: entregada solo con "Enviado a"', () => {
  assert.equal(ctx.explicar_respuesta_mision('Enviado a 1 dron(es)').entregada, true);
  assert.equal(ctx.explicar_respuesta_mision(undefined).entregada, false);
});

test('explicar_respuesta_mision: rechazos de la API (drone_ws_rt.start_mission)', () => {
  const casos = [
    ['Ningún dron conectado', /no está conectado/],
    ['El dron kanan_01 no admite iniciar_mision', /kanan_01 no admite misiones/],
    ['Invalid fields: mission plan 12 not found', /plan #12 ya no existe/],
    ['Invalid fields: mission plan 12 is not valid: El waypoint 3 está a 9000 m del home (máx. 8000 m) (+1 more)', /rechazó el plan #12: El waypoint 3/],
    ['Invalid fields: no recent telemetry from kanan_01 (needs one at most 5 s old)', /telemetría reciente de kanan_01/],
    ['Invalid fields: kanan_01 has no GPS fix', /kanan_01 no tiene fix/],
    ['Invalid fields: kanan_01 is 9001 m from the plan home (max 8000 m)', /a 9001 m del home del plan \(máx\. 8000 m\)/],
    ['Invalid fields: mission too large for kanan_01 (3902 B > 1024 B): use fewer waypoints, or the drone must declare a bigger estado_dron.max_mensaje', /no cabe .*3902 B > 1024 B/],
    ['Base de datos no disponible', /base de datos/],
    ['Role insuficiente', /rol no permite/],
    ['Invalid fields: mision.tipo must be seco or inundado', /^API: Invalid fields/],
  ];
  for (const [texto, esperado] of casos) {
    const respuesta = ctx.explicar_respuesta_mision(texto);
    assert.equal(respuesta.entregada, false, texto);
    assert.match(respuesta.texto, esperado, texto);
    assert.ok(respuesta.texto.includes(texto), 'conserva el texto original: ' + texto);
  }
});
