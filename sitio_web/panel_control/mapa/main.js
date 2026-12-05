// Página de prueba del mapa (contrato §3): datos falsos, sin login. SOLO en local (Live Server / servidor_sitio.py en
// localhost): publicada no sirve para nada y ?api= aceptaba cualquier origen para el .pmtiles, así que fuera de local
// se va al Home del panel (que pide sesión).
// ?dev=1 → teselas OSM (lo resuelve mapa_samati.js) · ?api=<url> → API para el .pmtiles SOLO en esta página
if (!es_sitio_local) {
  location.replace(new URL('../index.html', location.href).href);
  throw new Error('La página de prueba del mapa solo funciona en local.');
}
const parametros_prueba = new URLSearchParams(location.search);
const api_prueba = parametros_prueba.get('api') || '';
const centro_prueba = { latitude: 21.1619, longitude: -86.8515 };
const geocerca_radio_m = 8000;             // 8 km (contrato §2, decisión de Baay 28-nov)
const intervalo_dron_ms = 500;
const radio_vuelta_dron_m = 250;

const estado_fondo = document.getElementById('estado_fondo');
const tabla_waypoints_cuerpo = document.getElementById('tabla_waypoints_cuerpo');
const resumen_waypoints = document.getElementById('resumen_waypoints');
const detalle_zona = document.getElementById('detalle_zona');
const interruptor_editor = document.getElementById('interruptor_editor');
const boton_pausar_dron = document.getElementById('boton_pausar_dron');
const boton_limpiar_rastro = document.getElementById('boton_limpiar_rastro');

const nombres_fondo = { pmtiles: 'PMTiles · Protomaps dark', osm_dev: 'OSM raster (dev)', liso: 'Liso (sin teselas)' };

// Desplaza un punto unos metros al norte y al este (aproximación local, suficiente para datos falsos)
function desplazar(punto, norte_m, este_m) {
  return {
    latitude: punto.latitude + norte_m / 111320,
    longitude: punto.longitude + este_m / (111320 * Math.cos(punto.latitude * Math.PI / 180)),
  };
}

// Mismo círculo que /mapa/zonas: 16 lados, anillo cerrado (17 posiciones), cada posición [lon, lat]
function circulo_zona(centro, radio_m, lados = 16) {
  const anillo = [];
  for (let k = 0; k < lados; k++) {
    const angulo = 2 * Math.PI * k / lados;
    anillo.push(a_lng_lat(desplazar(centro, radio_m * Math.sin(angulo), radio_m * Math.cos(angulo))));
  }
  anillo.push(anillo[0].slice());
  return anillo;
}

// ===== Datos falsos =====
let waypoints_prueba = [
  { ...desplazar(centro_prueba, 180, -120), altitude: 12 },
  { ...desplazar(centro_prueba, 260, 150), altitude: 15 },
  { ...desplazar(centro_prueba, -90, 300), altitude: 15 },
  { ...desplazar(centro_prueba, -420, 380), altitude: 12 },   // a ~570 m: fuera de la geocerca, sale en rojo
];

function zonas_prueba() {
  const datos = [
    { alerta: 1, profundidad_m: 0.2, norte_m: 120, este_m: 420, mission_number: 7 },
    { alerta: 2, profundidad_m: 0.45, norte_m: -220, este_m: -180, mission_number: 7 },
    { alerta: 3, profundidad_m: 0.8, norte_m: 30, este_m: -420, mission_number: 8 },
  ];
  return {
    type: 'FeatureCollection',
    features: datos.map((dato) => {
      const centro = desplazar(centro_prueba, dato.norte_m, dato.este_m);
      return {
        type: 'Feature',
        geometry: { type: 'Polygon', coordinates: [circulo_zona(centro, 40)] },
        properties: {
          alerta: dato.alerta, profundidad_m: dato.profundidad_m, umbral_m: 0.20, radio_m: 40,
          date: new Date().toISOString(), machine: 'sim_01', mission_number: dato.mission_number,
          tiene_foto: false, latitude: centro.latitude, longitude: centro.longitude,
        },
      };
    }),
  };
}

// ===== Waypoints =====
function indices_invalidos(lista) {
  return lista.reduce((invalidos, punto, indice) => {
    if (distancia_m(centro_prueba, punto) > geocerca_radio_m) invalidos.push(indice);
    return invalidos;
  }, []);
}

function pintar_tabla(lista, invalidos) {
  tabla_waypoints_cuerpo.replaceChildren(...lista.map((punto, indice) => {
    const fila = document.createElement('tr');
    if (invalidos.includes(indice)) fila.className = 'fila_waypoint_invalido';
    const celdas = [indice + 1, punto.latitude.toFixed(5), punto.longitude.toFixed(5), Math.round(distancia_m(centro_prueba, punto))];
    for (const valor of celdas) {
      const celda = document.createElement('td');
      celda.textContent = valor;
      fila.append(celda);
    }
    return fila;
  }));
  resumen_waypoints.textContent = lista.length + ' waypoints · ' + (invalidos.length
    ? invalidos.length + ' fuera de la geocerca'
    : 'todos dentro de la geocerca');
}

function dibujar_waypoints(mapa) {
  const invalidos = indices_invalidos(waypoints_prueba);
  capa_waypoints_dibujar(mapa, waypoints_prueba, {
    editable: interruptor_editor.checked,
    invalidos,
    geocerca: { home: centro_prueba, radio_m: geocerca_radio_m },
    al_cambiar: (nueva_lista) => {
      waypoints_prueba = nueva_lista;
      dibujar_waypoints(mapa);
    },
  });
  pintar_tabla(waypoints_prueba, invalidos);
}

// ===== Dron simulado: vuelta de 250 m alrededor del centro, un paso cada 500 ms =====
function iniciar_dron(mapa) {
  let angulo = 0;
  let pausado = false;
  const paso = (2 * Math.PI) / 120;   // una vuelta por minuto
  const mover = () => {
    if (pausado) return;
    angulo = (angulo + paso) % (2 * Math.PI);
    const posicion = desplazar(centro_prueba, radio_vuelta_dron_m * Math.cos(angulo), radio_vuelta_dron_m * Math.sin(angulo));
    // Gira en sentido horario: el rumbo es la tangente (posición angular + 90°)
    const heading = ((angulo * 180 / Math.PI) + 90) % 360;
    capa_dron_actualizar(mapa, 'sim_01', { ...posicion, heading });
  };
  mover();
  setInterval(mover, intervalo_dron_ms);
  boton_pausar_dron.addEventListener('click', () => {
    pausado = !pausado;
    boton_pausar_dron.setAttribute('aria-pressed', String(pausado));
    boton_pausar_dron.textContent = pausado ? 'Reanudar dron' : 'Pausar dron';
  });
  boton_limpiar_rastro.addEventListener('click', () => capa_dron_limpiar(mapa, 'sim_01'));
}

// ===== Inicio =====
function mostrar_zona(propiedades) {
  detalle_zona.textContent = 'Alerta ' + propiedades.alerta + ' · ' + propiedades.profundidad_m.toFixed(2)
    + ' m (umbral ' + propiedades.umbral_m.toFixed(2) + ' m) · misión ' + propiedades.mission_number
    + ' · ' + propiedades.latitude.toFixed(5) + ', ' + propiedades.longitude.toFixed(5);
}

document.getElementById('mapa_prueba').addEventListener('samati_fondo', (evento) => {
  estado_fondo.textContent = nombres_fondo[evento.detail.tipo] || evento.detail.tipo;
});

mapa_samati_listo.then(() => {
  const mapa = crear_mapa('mapa_prueba', { centro: centro_prueba, zoom: 13, api_url: api_prueba });
  window.mapa_prueba = mapa;   // para las pruebas con Playwright
  if (!mapa) { estado_fondo.textContent = 'Sin WebGL'; return; }
  // Se llaman antes del evento load a propósito: deben quedar encoladas
  dibujar_waypoints(mapa);
  capa_zonas_dibujar(mapa, zonas_prueba(), { al_clic: mostrar_zona });
  iniciar_dron(mapa);
  interruptor_editor.addEventListener('change', () => dibujar_waypoints(mapa));
  // Arranca en zoom 13 (contrato §3) y luego encuadra la geocerca, que a ese zoom mide pocos píxeles
  mapa.once('load', () => {
    const esquina_so = a_lng_lat(desplazar(centro_prueba, -geocerca_radio_m * 1.2, -geocerca_radio_m * 1.2));
    const esquina_ne = a_lng_lat(desplazar(centro_prueba, geocerca_radio_m * 1.2, geocerca_radio_m * 1.2));
    mapa.fitBounds([esquina_so, esquina_ne], { padding: 24, duration: 0 });
  });
}).catch(() => {
  estado_fondo.textContent = 'MapLibre no cargó';
});
