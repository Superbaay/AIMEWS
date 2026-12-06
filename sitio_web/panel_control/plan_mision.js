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
// 10 m: dentro del rango que el dron mantiene con el LiDAR (TF Mini Plus llega a 12 m) y del que acepta el
// simulador (3–11 m, SAMATI_simulador/simulador/enlace_api.py ALT_WAYPOINT_M). Con 12, todo plan hecho con el
// valor por defecto era rechazado por el simulador
const altitud_defecto_m = 10;

// ===== Números con el mismo texto que Python =====
// pydantic convierte altitude a float antes de validar, así que mapa_bm.py escribe repr(float): 150 -> "150.0",
// 0 -> "0.0", -1e-7 -> "-1e-07". Y {x:.0f} / round(x, 1) redondean al par en los empates (half-even), mientras que
// toFixed y Math.round redondean hacia arriba. Estas funciones imitan a Python para que los mensajes del panel y los
// del 422 de la API sean idénticos (auditoría L4-12). Si mapa_bm.py cambia su formato, cambia esto también.

// repr(float) de Python: dígitos más cortos que identifican el número (los mismos que da JS), en notación científica
// si el exponente es < -4 o >= 16, con al menos 2 dígitos en el exponente, y ".0" si es entero
function formatear_float_py(valor) {
  if (Number.isNaN(valor)) return 'nan';
  if (!Number.isFinite(valor)) return valor > 0 ? 'inf' : '-inf';
  const signo = valor < 0 || Object.is(valor, -0) ? '-' : '';
  const [mantisa, exponente_texto] = Math.abs(valor).toExponential().split('e');
  const exponente = Number(exponente_texto);
  const digitos = mantisa.replace('.', '');
  if (exponente < -4 || exponente >= 16) {
    const cuerpo = digitos.length > 1 ? digitos[0] + '.' + digitos.slice(1) : digitos;
    return signo + cuerpo + 'e' + (exponente < 0 ? '-' : '+') + String(Math.abs(exponente)).padStart(2, '0');
  }
  if (exponente < 0) return signo + '0.' + '0'.repeat(-exponente - 1) + digitos;
  const entero = digitos.slice(0, exponente + 1).padEnd(exponente + 1, '0');
  return signo + entero + '.' + (digitos.slice(exponente + 1) || '0');
}

// format(valor, '.Nf') de Python: redondeo correcto del valor exacto del double, con empates al par
function formatear_fijo_py(valor, decimales) {
  if (!Number.isFinite(valor) || Math.abs(valor) >= 1e21) return formatear_float_py(valor);
  const exacto = Math.abs(valor).toFixed(100);              // expansión decimal exacta (un double tiene <= 100 aquí)
  const punto = exacto.indexOf('.');
  const resto = exacto.slice(punto + 1 + decimales);
  const es_empate = resto[0] === '5' && /^0*$/.test(resto.slice(1));
  let texto = Math.abs(valor).toFixed(decimales);           // fuera de los empates, toFixed ya redondea igual
  if (es_empate) {
    const truncado = exacto.slice(0, decimales > 0 ? punto + 1 + decimales : punto);
    const ultimo = Number(truncado[truncado.length - 1]);
    texto = ultimo % 2 === 0 ? truncado : (Number(truncado) + 10 ** -decimales).toFixed(decimales);
  }
  return (valor < 0 || Object.is(valor, -0) ? '-' : '') + texto;     // Python también escribe "-0"
}

// round(valor, N) de Python (devuelve número)
function redondear_py(valor, decimales) {
  return Number(formatear_fijo_py(valor, decimales));
}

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
        errores.push(error_plan(indice, 'distancia', 'El waypoint ' + (indice + 1) + ' está a ' + formatear_fijo_py(distancia, 0)
          + ' m del home (máx. ' + geocerca_radio_m + ' m)', redondear_py(distancia, 1)));
      }
    }
    if (altitude !== undefined && altitude !== null && !(es_numero(altitude) && altitude > 0 && altitude <= altura_max_m)) {
      errores.push(error_plan(indice, 'altitude', 'El waypoint ' + (indice + 1) + ' tiene altitude ' + (es_numero(altitude) ? formatear_float_py(altitude) : String(altitude))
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

// ===== Punto de control en seco (R7A-18) =====
// El PRIMER waypoint del plan es el punto de control en seco: ahí se mide la referencia que luego se resta a todos los
// demás puntos (SAMATI_simulador/simulador/mision.py, indice_control = 0). Si cae en una zona inundada, esa
// profundidad se resta a todo el plan: las profundidades salen de menos (o negativas) y se pierden las alertas.
// Los dos editores de planes (misiones/ y Control_dron/mapa_vivo.js) lo avisan con este texto y marcan la fila 1
const texto_aviso_punto_control = 'El waypoint 1 es el punto de control en seco: ahí se toma la referencia que se resta a '
  + 'todos los demás puntos. Ponlo FUERA DEL AGUA (suelo firme y seco). Si queda en una zona inundada, las profundidades '
  + 'salen mal y se pierden las alertas.';
const texto_marca_punto_control = 'control seco';

// Marca la fila de la tabla de waypoints que es el punto de control (solo la del índice 0)
function marcar_punto_control(fila, indice) {
  if (indice !== 0) return;
  fila.classList.add('fila_punto_control');
  fila.title = (fila.title ? fila.title + ' · ' : '') + 'Punto de control en seco: debe estar fuera del agua';
  const marca = document.createElement('span');
  marca.className = 'marca_punto_control';
  marca.textContent = texto_marca_punto_control;
  fila.firstChild?.append(' ', marca);
}

// ===== Envío de una misión (contrato docs/mapa/contratos_mapa.md §7) =====
// El panel ya NO manda waypoints: manda el número del plan guardado (POST /mission_plans) y la API carga el plan,
// lo revalida, comprueba la geocerca con la última telemetría del dron y le manda al dron home, coordinates_list,
// geocerca_m, altura_max_m y mission_number. Devuelve el objeto "mision" del comando o null si no hay plan guardado.
const tipos_mision_validos = ['seco', 'inundado'];
function cuerpo_mision_plan(plan_guardado, tipo) {
  const numero = plan_guardado?.number;
  if (!Number.isInteger(numero) || numero < 1) return null;
  return { plan_number: numero, tipo: tipos_mision_validos.includes(tipo) ? tipo : 'seco' };
}

// Respuesta de la API a iniciar_mision (drone_ws_rt.start_mission) en palabras del operador.
// Devuelve { entregada, texto }: entregada solo con "Enviado a N dron(es)"
function explicar_respuesta_mision(mensaje) {
  const texto = typeof mensaje === 'string' ? mensaje : 'sin respuesta';
  if (texto.startsWith('Enviado a')) return { entregada: true, texto: 'API: ' + texto + '. La misión queda registrada en Missions.' };
  const reglas = [
    [/^Ningún dron conectado$/, () => 'El dron no está conectado a la API: no se envió.'],
    [/^El dron (.+) no admite iniciar_mision$/, (m) => 'El firmware de ' + m[1] + ' no admite misiones (no declaró iniciar_mision).'],
    [/mission plan (\d+) not found/, (m) => 'El plan #' + m[1] + ' ya no existe en la API: vuelve a guardarlo.'],
    [/mission plan (\d+) is not valid: (.+)$/, (m) => 'La API rechazó el plan #' + m[1] + ': ' + m[2] + '.'],
    [/no recent telemetry from (\S+)/, (m) => 'La API no tiene telemetría reciente de ' + m[1] + ' (máx. 5 s): no puede comprobar la geocerca.'],
    [/(\S+) has no GPS fix/, (m) => m[1] + ' no tiene fix de GPS según la API: no puede comprobar la geocerca.'],
    [/(\S+) is (\d+) m from the plan home \(max (\d+) m\)/, (m) => m[1] + ' está a ' + m[2] + ' m del home del plan (máx. ' + m[3] + ' m): fuera de la geocerca.'],
    [/mission too large for (\S+) \((\d+) B > (\d+) B\)/, (m) => 'La misión no cabe en lo que lee ' + m[1] + ' (' + m[2] + ' B > ' + m[3] + ' B): usa menos waypoints o actualiza su firmware (max_mensaje).'],
    [/^Base de datos no disponible$/, () => 'La base de datos de la API no está disponible: no se envió.'],
    [/^Role insuficiente$/, () => 'Tu rol no permite enviar misiones (requiere nivel 4).'],
  ];
  for (const [patron, explicar] of reglas) {
    const coincidencia = texto.match(patron);
    if (coincidencia) return { entregada: false, texto: 'API: ' + explicar(coincidencia) + ' (' + texto + ')' };
  }
  return { entregada: false, texto: 'API: ' + texto + '.' };
}
