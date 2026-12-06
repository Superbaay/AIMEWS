// R7A-14: "Ver lecturas" (misiones/main.js ver_mision) no descartaba las respuestas tardías: con la API lenta, abrir la
// misión #5 y luego la #6 dejaba las profundidades de la #5 bajo el título "Misión #6" si su respuesta llegaba después.
// Carga la página real de misiones con un DOM falso. Correr: node --test pruebas/  (desde sitio_web/)
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar, es_numero, distancia_m } from './cargar_script.mjs';
import { crear_documento, crear_elemento } from './dom_falso.mjs';

const esperar = async (veces = 5) => { for (let i = 0; i < veces; i++) await new Promise((r) => setImmediate(r)); };

function diferido() {
  let resolver;
  const promesa = new Promise((r) => { resolver = r; });
  return { promesa, resolver };
}

function abrir_misiones(misiones) {
  const pestanas = ['pestana_rutas', 'pestana_misiones', 'pestana_alertas'].map((id) => {
    const pestana = crear_elemento('button', id);
    pestana.setAttribute('aria-controls', 'panel_' + id);
    return pestana;
  });
  const documento = crear_documento({ src_script: 'https://superbaay.dev/panel_control/misiones/main.js', consultas: { '.pestana_misiones': pestanas } });
  const detalles = new Map();                     // número -> diferido de GET /missions/{n}
  const ctx = cargar(['panel_control/plan_mision.js', 'panel_control/misiones/main.js'], {
    document: documento, es_numero, distancia_m,
    leer_sesion: () => ({ nombre: 'op', rol: '4', token: 't', tipo: 'user' }),
    mostrar_datos_sesion() {}, salir_del_panel() {}, mostrar_resultado() {}, guardar_preferencia() {},
    leer_preferencia: () => null, formatear_fecha: () => 'fecha', leer_token: () => 't', api_url: 'https://api',
    matchMedia: () => ({ matches: false, addEventListener() {} }),
    fetch: async () => ({ status: 200, ok: true, json: async () => [] }),
    pedir_api: async (ruta) => {
      if (ruta === '/missions?limit=50') return misiones;
      const numero = /^\/missions\/(\d+)$/.exec(ruta)?.[1];
      if (numero) {
        if (!detalles.has(Number(numero))) detalles.set(Number(numero), diferido());
        return detalles.get(Number(numero)).promesa;
      }
      return [];
    },
    setTimeout: () => 0, clearTimeout() {}, setInterval: () => 0, clearInterval() {},
  });
  const ver_lecturas = (numero) => {
    const tarjeta = documento.getElementById('lista_misiones').children.find((t) => t.dataset.numero === String(numero));
    const acciones = tarjeta.children.find((hijo) => hijo.className === 'tarjeta_mision_acciones');
    acciones.children.find((boton) => boton.textContent === 'Ver lecturas').emitir('click');
  };
  return { ctx, documento, detalles, ver_lecturas };
}

const mision = (number) => ({ number, tipo: 'seco', machine: 'dron_' + number, estado: 'terminada', total_waypoints: 3, n_alertas: 0, inicio: null });
const detalle = (number, distancia) => ({
  machine: 'dron_' + number, creada_por: 'op', inicio: null, waypoints: [],
  lecturas: [{ indice: 0, valida: true, distancia_m: distancia, altura_dron_m: 10, nivel_superficie_m: 1, n_lecturas: 5 }],
});

test('R7A-14: la respuesta tardía de la misión #5 no se pinta bajo "Misión #6"', async () => {
  const pagina = abrir_misiones([mision(5), mision(6)]);
  await esperar();
  pagina.ver_lecturas(5);
  pagina.ver_lecturas(6);
  pagina.detalles.get(6).resolver(detalle(6, 6.25));
  await esperar();
  pagina.detalles.get(5).resolver(detalle(5, 0.45));           // llega DESPUÉS
  await esperar();
  const por_id = (id) => pagina.documento.getElementById(id);
  assert.match(por_id('detalle_titulo').textContent, /^Misión #6/);
  assert.match(por_id('detalle_meta').textContent, /^dron_6 /, 'los datos son de la #6: ' + por_id('detalle_meta').textContent);
  const filas = por_id('detalle_cuerpo').children.map((fila) => fila.children.map((celda) => celda.textContent));
  assert.deepEqual(filas.map((celdas) => celdas[2]), ['6.25 m']);
});

test('R7A-14: "Volver a misiones" descarta la respuesta pendiente', async () => {
  const pagina = abrir_misiones([mision(5)]);
  await esperar();
  pagina.ver_lecturas(5);
  pagina.documento.getElementById('boton_cerrar_detalle').emitir('click');
  pagina.detalles.get(5).resolver(detalle(5, 0.45));
  await esperar();
  assert.equal(pagina.documento.getElementById('detalle_cuerpo').children.length, 0);
  assert.equal(pagina.documento.getElementById('detalle_mision').hidden, true);
});
