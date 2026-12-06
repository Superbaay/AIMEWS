// R7A-18 (parte del panel): el primer waypoint del plan es el punto de control en seco (el simulador lo usa como
// referencia, mision.py indice_control = 0) y ningún editor lo decía. Ahora plan_mision.js trae el aviso y marca la
// fila 1 en los dos editores (misiones/ y Control_dron/mapa_vivo.js). Correr: node --test pruebas/  (desde sitio_web/)
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar, es_numero, distancia_m } from './cargar_script.mjs';
import { crear_documento, crear_elemento } from './dom_falso.mjs';

const documento = crear_documento();
const ctx = cargar(['panel_control/plan_mision.js'], { es_numero, distancia_m, document: documento });

test('R7A-18: el aviso dice que el waypoint 1 es el control en seco y va fuera del agua', () => {
  const texto = ctx.leer('texto_aviso_punto_control');
  assert.match(texto, /waypoint 1/);
  assert.match(texto, /control en seco/);
  assert.match(texto, /FUERA DEL AGUA/i);
});

test('R7A-18: solo la fila 1 de la tabla de waypoints queda marcada como control seco', () => {
  const filas = [0, 1, 2].map((indice) => {
    const fila = crear_elemento('tr');
    fila.append(crear_elemento('td'));
    fila.firstChild.textContent = String(indice + 1);
    ctx.marcar_punto_control(fila, indice);
    return fila;
  });
  assert.equal(filas[0].classList.contains('fila_punto_control'), true);
  assert.match(filas[0].title, /fuera del agua/);
  assert.match(filas[0].firstChild.texto_completo, /^1 control seco$/);
  assert.equal(filas[1].classList.contains('fila_punto_control'), false);
  assert.equal(filas[2].firstChild.children.length, 0);
});
