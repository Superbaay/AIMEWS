// main.js del sitio (L4-04): el #sesion= ya no permite login CSRF y el token no se queda pegado a los enlaces
import test from 'node:test';
import assert from 'node:assert/strict';
import { cargar } from './cargar_script.mjs';

const origen = 'https://superbaay.dev';

function almacen(bloqueado) {
  const datos = new Map();
  return {
    setItem(clave, valor) { if (bloqueado) throw Object.assign(new Error('bloqueado'), { name: 'SecurityError' }); datos.set(clave, String(valor)); },
    getItem(clave) { if (bloqueado) throw new Error('bloqueado'); return datos.has(clave) ? datos.get(clave) : null; },
    removeItem(clave) { if (!bloqueado) datos.delete(clave); },
  };
}

// Carga main.js como lo haría /panel_control/index.html#sesion=<token>
function abrir({ referrer, bloqueado, hash = '#sesion=TOKEN_B' }) {
  const oyentes = {};
  const navegaciones = [];
  const reemplazos = [];
  const ventana = { localStorage: almacen(bloqueado), sessionStorage: almacen(bloqueado) };
  ventana.top = ventana;
  let cookies = '';
  const documento = {
    currentScript: { src: origen + '/main.js?v=8' },
    referrer,
    get cookie() { return cookies; },
    set cookie(valor) { if (!bloqueado) cookies = valor.split(';')[0]; },
    addEventListener: (nombre, funcion) => { (oyentes[nombre] ??= []).push(funcion); },
    getElementById: () => null,
    querySelector: () => null,
    querySelectorAll: () => [],
  };
  const ctx = cargar(['main.js'], {
    window: ventana,
    document: documento,
    navigator: { cookieEnabled: !bloqueado },
    location: { protocol: 'https:', hostname: 'superbaay.dev', host: 'superbaay.dev', origin: origen,
                pathname: '/panel_control/index.html', search: '', hash, href: origen + '/panel_control/index.html' + hash,
                assign: (url) => navegaciones.push(url), replace: () => {} },
    history: { replaceState: (_, __, url) => reemplazos.push(url) },
    IntersectionObserver: class { observe() {} unobserve() {} },
  });
  return { ctx, oyentes, navegaciones, reemplazos };
}

test('enlace de otro sitio (sin referrer del mismo origen): se ignora y se borra de la barra', () => {
  const { ctx, reemplazos } = abrir({ referrer: '', bloqueado: true });
  assert.equal(ctx.leer('token_en_memoria'), null);
  assert.deepEqual(reemplazos, ['/panel_control/index.html']);
  const otro = abrir({ referrer: 'https://atacante.example/x', bloqueado: true });
  assert.equal(otro.ctx.leer('token_en_memoria'), null);
});

test('navegador con almacenamiento: el fragmento nunca se acepta (aunque venga del mismo sitio)', () => {
  const { ctx } = abrir({ referrer: origen + '/panel_control/misiones/index.html', bloqueado: false });
  assert.equal(ctx.leer('token_en_memoria'), null);
  assert.equal(ctx.leer_token(), null);
});

test('modo memoria legítimo: almacenamiento bloqueado y viene del mismo sitio -> se acepta', () => {
  const { ctx } = abrir({ referrer: origen + '/panel_control/misiones/index.html', bloqueado: true });
  assert.equal(ctx.leer('token_en_memoria'), 'TOKEN_B');
  assert.equal(ctx.leer_token(), 'TOKEN_B');
  assert.equal(ctx.sesion_solo_en_memoria(), true);
});

test('clic en un enlace interno: navega con location.assign y no reescribe enlace.href', () => {
  const { oyentes, navegaciones } = abrir({ referrer: origen + '/index.html', bloqueado: true });
  const enlace = { href: origen + '/panel_control/misiones/index.html', target: '', hasAttribute: () => false };
  let prevenido = false;
  oyentes.click[0]({ button: 0, defaultPrevented: false, target: { closest: () => enlace }, preventDefault: () => { prevenido = true; } });
  assert.equal(prevenido, true);
  assert.deepEqual(navegaciones, [origen + '/panel_control/misiones/index.html#sesion=TOKEN_B']);
  assert.equal(enlace.href, origen + '/panel_control/misiones/index.html', 'el href queda limpio');
  // Ctrl+clic: no se toca (la pestaña nueva no lleva el token)
  oyentes.click[0]({ button: 0, ctrlKey: true, defaultPrevented: false, target: { closest: () => enlace }, preventDefault: () => assert.fail() });
  assert.equal(navegaciones.length, 1);
});

test('aceptar_fragmento_sesion (pura)', () => {
  const { ctx } = abrir({ referrer: '', bloqueado: true, hash: '' });
  const f = ctx.aceptar_fragmento_sesion;
  assert.equal(f({ referrer: origen + '/a', origen, almacen_disponible: false }), true);
  assert.equal(f({ referrer: origen + '/a', origen, almacen_disponible: true }), false);
  assert.equal(f({ referrer: 'http://superbaay.dev/a', origen, almacen_disponible: false }), false);
  assert.equal(f({ referrer: 'no es url', origen, almacen_disponible: false }), false);
});

test('L4-14: la cookie de respaldo va con Path=/panel_control/', () => {
  const { ctx } = abrir({ referrer: '', bloqueado: false, hash: '' });
  assert.equal(ctx.leer('ruta_cookie_sesion'), '/panel_control/');
});
