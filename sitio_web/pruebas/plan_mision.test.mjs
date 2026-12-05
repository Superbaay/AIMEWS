// Paridad de panel_control/plan_mision.js con API/Library/mapa_bm.py (auditoría L4-12)
import test from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { cargar, es_numero, distancia_m } from './cargar_script.mjs';

const ctx = cargar(['panel_control/plan_mision.js'], { es_numero, distancia_m });

// Lo que escribe Python 3 (verificado con python -c "print(repr(x))")
const casos_repr = [
  [150, '150.0'], [0, '0.0'], [-1e-7, '-1e-07'], [12.5, '12.5'], [200.25, '200.25'], [0.0001, '0.0001'],
  [0.00001, '1e-05'], [1e16, '1e+16'], [123456789012345678, '1.2345678901234568e+17'], [-3, '-3.0'],
  [1234567890123456, '1234567890123456.0'], [0.1 + 0.2, '0.30000000000000004'], [-0, '-0.0'],
];

test('formatear_float_py = repr(float) de Python', () => {
  for (const [valor, esperado] of casos_repr) assert.equal(ctx.formatear_float_py(valor), esperado, String(valor));
});

test('formatear_fijo_py = format(x, ".Nf") con empates al par', () => {
  assert.equal(ctx.formatear_fijo_py(2.5, 0), '2');
  assert.equal(ctx.formatear_fijo_py(3.5, 0), '4');
  assert.equal(ctx.formatear_fijo_py(8000.5, 0), '8000');
  assert.equal(ctx.formatear_fijo_py(8001.5, 0), '8002');
  assert.equal(ctx.formatear_fijo_py(0.25, 1), '0.2');
  assert.equal(ctx.formatear_fijo_py(0.35, 1), '0.3');     // 0.35 es 0.34999… en binario: no es empate
  assert.equal(ctx.formatear_fijo_py(11119.49, 0), '11119');
  assert.equal(ctx.redondear_py(10234.25, 1), 10234.2);
  assert.equal(ctx.redondear_py(10234.75, 1), 10234.8);
});

test('mensajes iguales a los de mapa_bm.py en los casos de la auditoría', () => {
  const home = { latitude: 21.1619, longitude: -86.8515 };
  const wp = (latitude, altitude) => ({ latitude, longitude: -86.8515, altitude });
  const casos = [
    [[wp(21.1629, 12), wp(21.163899999999998, 12), wp(21.1649, 150)], ['El waypoint 3 tiene altitude 150.0 m (debe ser > 0 y ≤ 122 m)']],
    [[wp(21.1629, 12), wp(21.163899999999998, -1e-7), wp(21.1649, 12)], ['El waypoint 2 tiene altitude -1e-07 m (debe ser > 0 y ≤ 122 m)']],
    [[wp(21.1629, 12), wp(21.163899999999998, 0), wp(21.2619, 12)], ['El waypoint 2 tiene altitude 0.0 m (debe ser > 0 y ≤ 122 m)', 'El waypoint 3 está a 11119 m del home (máx. 8000 m)']],
    [[wp(21.1629, 12), wp(21.163899999999998, 12.5), wp(21.1649, 200.25)], ['El waypoint 3 tiene altitude 200.25 m (debe ser > 0 y ≤ 122 m)']],
  ];
  // Salida real de python -I -X utf8 scratchpad/paridad/py_val.py (mapa_bm con la coerción de pydantic)
  for (const [lista, esperados] of casos) {
    // Array.from: el arreglo nace en el contexto de vm (otro realm) y deepEqual estricto compara prototipos
    assert.deepEqual(Array.from(ctx.validar_plan_mision(home, lista), (error) => error.mensaje), esperados);
  }
});

// Diferencial contra el Python instalado (se salta si no hay python en el PATH)
const python = spawnSync('python', ['-c', 'print(1)'], { encoding: 'utf8' });
test('diferencial contra Python: 2000 valores al azar', { skip: python.status !== 0 && 'python no disponible' }, () => {
  const valores = [];
  let semilla = 12345;
  const azar = () => { semilla = (semilla * 1103515245 + 12345) % 2147483648; return semilla / 2147483648; };
  for (let indice = 0; indice < 2000; indice += 1) {
    const tipo = indice % 4;
    if (tipo === 0) valores.push((azar() - 0.5) * 10 ** Math.floor(azar() * 40 - 20));
    else if (tipo === 1) valores.push(Math.round(azar() * 40000) / 2);            // muchos empates x.5
    else if (tipo === 2) valores.push(Math.round(azar() * 400000) / 4);           // empates en 1 decimal
    else valores.push(azar() * 20000);
  }
  const codigo = 'import json,sys\nv=json.load(sys.stdin)\nprint(json.dumps([[repr(float(x)), format(x, ".0f"), round(x, 1)] for x in v]))';
  const salida = spawnSync('python', ['-I', '-c', codigo], { input: JSON.stringify(valores), encoding: 'utf8', maxBuffer: 1 << 24 });
  assert.equal(salida.status, 0, salida.stderr);
  const esperados = JSON.parse(salida.stdout);
  valores.forEach((valor, indice) => {
    const [repr, fijo, redondeado] = esperados[indice];
    assert.equal(ctx.formatear_float_py(valor), repr, 'repr ' + valor);
    if (Math.abs(valor) < 1e21) assert.equal(ctx.formatear_fijo_py(valor, 0), fijo, '.0f ' + valor);
    assert.equal(ctx.redondear_py(valor, 1), redondeado, 'round ' + valor);
  });
});
