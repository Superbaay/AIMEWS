// Carga scripts clásicos del sitio (funciones globales, sin módulos) en un contexto de node:vm, como los cargaría el
// navegador uno tras otro. Así las pruebas ejercitan el código real del panel, no una copia.
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';

export const raiz_sitio = fileURLToPath(new URL('../', import.meta.url));

export function es_numero(valor) {
  return typeof valor === 'number' && Number.isFinite(valor);
}

// archivos: rutas relativas a sitio_web/. globales: lo que el script espera del navegador o de otros scripts.
// Devuelve el contexto; leer(expresion) evalúa dentro de él (sirve también para const/let de nivel superior)
export function cargar(archivos, globales = {}) {
  const contexto = vm.createContext({ console, URL, URLSearchParams, setTimeout, clearTimeout, setInterval, clearInterval, ...globales });
  for (const archivo of archivos) {
    vm.runInContext(readFileSync(raiz_sitio + archivo, 'utf8'), contexto, { filename: archivo });
  }
  contexto.leer = (expresion) => vm.runInContext(expresion, contexto);
  return contexto;
}

// Haversine con R = 6 371 000 m (la misma que mapa_samati.js y mapa_bm.py)
export function distancia_m(a, b) {
  const rad = Math.PI / 180;
  const lat_1 = a.latitude * rad;
  const lat_2 = b.latitude * rad;
  const h = Math.sin((lat_2 - lat_1) / 2) ** 2 + Math.cos(lat_1) * Math.cos(lat_2) * Math.sin((b.longitude - a.longitude) * rad / 2) ** 2;
  return 2 * 6371000 * Math.asin(Math.min(1, Math.sqrt(h)));
}
