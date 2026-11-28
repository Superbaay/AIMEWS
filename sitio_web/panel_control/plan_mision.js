// Reglas de los planes de misión, compartidas por Control_dron (mapa_vivo.js) y misiones/ (editor de rutas).
// Copia EXACTA de API/Library/mapa_bm.validar_nombre + validar_plan (mismas constantes, mismo orden y mismos
// textos): si cambias una regla aquí, cámbiala también en mapa_bm.py (la revisión de la fase 2 comparó las dos en
// 403 casos con 0 diferencias). Contrato: docs/mapa/contratos_mapa.md §2.2.
// Depende de ../sesion_panel.js (es_numero) y de mapa_samati.js (distancia_m, haversine R = 6 371 000 m).
// Funciones y constantes GLOBALES (script clásico, sin módulos), como el resto del panel.

// Constantes del contrato §2 (iguales a mapa_bm.py)
const geocerca_radio_m = 8000;          // 8 km, decisión de Baay (28-nov-2026); igual que mapa_bm.py
const altura_max_m = 122;               // NOM-107
const min_waypoints = 3;                // meta del Anexo
const max_waypoints = 50;               // tope del coordinador
const max_nombre_plan = 80;
const altitud_defecto_m = 12;

// ===== Validación (mapa_bm.py) =====
function es_coordenada_mision(latitude, longitude) {
  return es_numero(latitude) && es_numero(longitude) && latitude >= -90 && latitude <= 90 && longitude >= -180 && longitude <= 180;
}

function error_plan(indice, campo, mensaje, valor) {
  return { indice, campo, mensaje, valor };
}

function validar_nombre_plan(nombre) {
  const limpio = typeof nombre === 'string' ? nombre.trim() : '';
  if (limpio.length < 1 || limpio.length > max_nombre_plan) {
    return [error_plan(null, 'nombre', 'El nombre debe tener de 1 a ' + max_nombre_plan + ' caracteres', limpio)];
  }
  return [];
}

function validar_plan_mision(home, coordinates_list) {
  const errores = [];
  const cantidad = coordinates_list.length;
  if (cantidad < min_waypoints) {
    errores.push(error_plan(null, 'cantidad', 'El plan necesita al menos ' + min_waypoints + ' waypoints (tiene ' + cantidad + ')', cantidad));
  } else if (cantidad > max_waypoints) {
    errores.push(error_plan(null, 'cantidad', 'El plan admite como máximo ' + max_waypoints + ' waypoints (tiene ' + cantidad + ')', cantidad));
  }
  const base = home || {};
  const home_valido = es_coordenada_mision(base.latitude, base.longitude);
  if (!home_valido) {
    errores.push(error_plan(null, 'coordenada', 'El home tiene una coordenada fuera de rango', [base.latitude ?? null, base.longitude ?? null]));
  }
  coordinates_list.forEach((punto, indice) => {
    const { latitude, longitude, altitude } = punto;
    if (!es_coordenada_mision(latitude, longitude)) {
      errores.push(error_plan(indice, 'coordenada', 'El waypoint ' + (indice + 1) + ' tiene una coordenada fuera de rango', [latitude, longitude]));
    } else if (home_valido) {
      const distancia = distancia_m(base, punto);
      if (distancia > geocerca_radio_m) {
        errores.push(error_plan(indice, 'distancia', 'El waypoint ' + (indice + 1) + ' está a ' + distancia.toFixed(0)
          + ' m del home (máx. ' + geocerca_radio_m + ' m)', Math.round(distancia * 10) / 10));
      }
    }
    if (altitude !== undefined && altitude !== null && !(es_numero(altitude) && altitude > 0 && altitude <= altura_max_m)) {
      errores.push(error_plan(indice, 'altitude', 'El waypoint ' + (indice + 1) + ' tiene altitude ' + altitude
        + ' m (debe ser > 0 y ≤ ' + altura_max_m + ' m)', es_numero(altitude) ? altitude : null));
    }
  });
  return errores;
}

// 422 de la API: lista del contrato {indice, campo, mensaje} o el formato estándar de FastAPI {loc, msg}
function leer_errores_api(detalle) {
  if (typeof detalle === 'string') return [{ indice: null, mensaje: detalle }];
  if (!Array.isArray(detalle)) return [{ indice: null, mensaje: 'La API rechazó el plan.' }];
  return detalle.map((error) => {
    if (error && typeof error.mensaje === 'string') {
      return { indice: Number.isInteger(error.indice) ? error.indice : null, mensaje: error.mensaje };
    }
    const loc = Array.isArray(error?.loc) ? error.loc : [];
    const posicion = loc.indexOf('coordinates_list');
    const indice = posicion >= 0 && Number.isInteger(loc[posicion + 1]) ? loc[posicion + 1] : null;
    const ruta = loc.filter((parte) => parte !== 'body').join('.');
    return { indice, mensaje: (ruta ? ruta + ': ' : '') + (error?.msg || 'valor inválido') };
  });
}
