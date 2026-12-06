// DOM mínimo para cargar páginas del panel en node:vm (cargar_script.mjs) sin navegador: elementos con lo que usan
// los scripts (textContent, hidden, classList, dataset, atributos, oyentes e hijos). No dibuja nada: solo guarda estado
export function crear_elemento(etiqueta = 'div', id = '') {
  const oyentes = {};
  const clases = new Set();
  const atributos = {};
  const elemento = {
    tagName: etiqueta.toUpperCase(), id, textContent: '', hidden: false, title: '', type: '', value: '', disabled: false,
    dataset: {}, style: { setProperty() {} }, children: [], oyentes,
    get className() { return [...clases].join(' '); },
    set className(valor) { clases.clear(); String(valor).split(/\s+/).filter(Boolean).forEach((clase) => clases.add(clase)); },
    classList: {
      add: (...lista) => lista.forEach((clase) => clases.add(clase)),
      remove: (...lista) => lista.forEach((clase) => clases.delete(clase)),
      toggle(clase, forzar) {
        const poner = forzar === undefined ? !clases.has(clase) : Boolean(forzar);
        if (poner) clases.add(clase); else clases.delete(clase);
        return poner;
      },
      contains: (clase) => clases.has(clase),
    },
    setAttribute(nombre, valor) { atributos[nombre] = String(valor); },
    getAttribute(nombre) { return nombre in atributos ? atributos[nombre] : null; },
    hasAttribute(nombre) { return nombre in atributos; },
    addEventListener(nombre, funcion) { (oyentes[nombre] ??= []).push(funcion); },
    emitir(nombre, evento = {}) { (oyentes[nombre] ?? []).forEach((funcion) => funcion(evento)); },
    append(...hijos) { elemento.children.push(...hijos); },
    replaceChildren(...hijos) { elemento.children = hijos; },
    remove() {},
    get firstChild() { return elemento.children[0] ?? null; },
    get firstElementChild() { return elemento.children[0] ?? null; },
    querySelector: () => null,
    querySelectorAll: () => [],
    focus() {}, blur() {}, scrollIntoView() {}, close() {}, showModal() {},
    // Texto de este elemento y de sus hijos (los hijos de texto son cadenas)
    get texto_completo() {
      return elemento.textContent + elemento.children.map((hijo) => (typeof hijo === 'string' ? hijo : hijo.texto_completo)).join('');
    },
  };
  return elemento;
}

// document falso. sin_elemento: ids para los que getElementById devuelve null (p. ej. el login de main.js)
export function crear_documento({ src_script, sin_elemento = [], consultas = {} } = {}) {
  const por_id = new Map();
  const oyentes = {};
  const documento = {
    currentScript: { src: src_script }, referrer: '', cookie: '', hidden: false, visibilityState: 'visible',
    body: crear_elemento('body'),
    por_id,
    getElementById(id) {
      if (sin_elemento.includes(id)) return null;
      if (!por_id.has(id)) por_id.set(id, crear_elemento('div', id));
      return por_id.get(id);
    },
    createElement: (etiqueta) => crear_elemento(etiqueta),
    querySelector: () => null,
    querySelectorAll: (selector) => consultas[selector] ?? [],
    addEventListener(nombre, funcion) { (oyentes[nombre] ??= []).push(funcion); },
  };
  return documento;
}

// localStorage/sessionStorage en memoria
export function crear_almacen(inicial = {}) {
  const datos = new Map(Object.entries(inicial));
  return {
    datos,
    setItem: (clave, valor) => datos.set(clave, String(valor)),
    getItem: (clave) => (datos.has(clave) ? datos.get(clave) : null),
    removeItem: (clave) => datos.delete(clave),
  };
}
