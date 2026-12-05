import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
const base = fileURLToPath(new URL('../panel_control/user_settings/', import.meta.url));
// R2A-08 a medias: el alta solo se oculta en mostrar_alta(), que no se llama al cargar.
test('R3A-06: un rol 2-4 no ve el formulario de alta al abrir la página', () => {
  const html = readFileSync(base + 'index.html', 'utf8');
  const js = readFileSync(base + 'main.js', 'utf8');
  const form_oculto = /<form id="formulario_nuevo_usuario"[^>]*\bhidden\b/.test(html);
  const arranque = js.slice(js.indexOf('// ===== Arranque ====='));
  const llama_mostrar_alta = /mostrar_alta\(\)/.test(arranque);
  assert.ok(form_oculto || llama_mostrar_alta, 'el formulario se ve al cargar para cualquier rol con roles asignables');
});
