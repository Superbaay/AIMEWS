/* =====================================================================
   Mapa SAMATI · capas del dron, waypoints y zonas sobre MapLibre GL JS
   Contrato: docs/mapa/contratos_mapa.md §1 y §3 (manda sobre el plan).

   Script clásico (sin módulos). Expone funciones GLOBALES en snake_case:
     a_lng_lat, distancia_m, crear_mapa, capa_dron_actualizar, capa_dron_limpiar,
     capa_waypoints_dibujar, capa_zonas_dibujar
   y la promesa mapa_samati_listo (se resuelve cuando MapLibre ya cargó).

   Orden de carga en la página (rutas desde panel_control/<pagina>/):
     <link rel="stylesheet" href="../../vendor/maplibre-gl@6.18.0/maplibre-gl.css">
     <link rel="stylesheet" href="../mapa_samati.css">
     <script src="../../vendor/pmtiles@4.5.0/pmtiles.js"></script>
     <script src="../../vendor/protomaps-basemaps@5.7.2/basemaps.js"></script>
     <script src="../../main.js"></script>           (define api_url)
     <script src="../mapa_samati.js"></script>
   MapLibre 6 solo se publica como módulo ES (.mjs): este archivo lo importa solo con import()
   desde vendor/, así que crear_mapa va dentro de mapa_samati_listo.then(() => crear_mapa(...)).

   Fondo: PMTiles desde {api_url}/mapas/samati.pmtiles con el estilo de Protomaps sabor "dark" en español;
   fuentes y sprites desde sitio_web/mapas/ (mismo servidor del sitio). ?dev=1: teselas raster de OSM.
   Si el .pmtiles no está o la API no responde: fondo liso (--color_fondo) y las capas siguen funcionando.
   ===================================================================== */
(function () {
  'use strict';

  const script_actual = document.currentScript;
  const base_vendor = new URL('../vendor/', script_actual.src).href;
  const base_mapas = new URL('../mapas/', script_actual.src).href;
  const url_maplibre = base_vendor + 'maplibre-gl@6.18.0/maplibre-gl.mjs';

  // ?dev=1 (teselas de tile.openstreetmap.org) solo en local: publicado, un enlace con ?dev=1 le mandaba a OSM la zona
  // que mira el operador (dron, misiones, alertas) e incumplía su política de uso de teselas
  const sitio_local = typeof es_sitio_local !== 'undefined' && es_sitio_local === true;
  const modo_dev = sitio_local && new URLSearchParams(location.search).get('dev') === '1';
  const radio_tierra_m = 6371000;
  const max_puntos_rastro = 300;
  const tiempo_mantener_ms = 600;
  const centro_por_defecto = { latitude: 21.1619, longitude: -86.8515 };

  const atribucion_osm = '<a href="https://www.openstreetmap.org/copyright" target="_blank" rel="noopener">© OpenStreetMap contributors</a>';
  const atribucion_protomaps = '<a href="https://protomaps.com" target="_blank" rel="noopener">Protomaps</a>';

  // Colores del sitio (styless.css :root); los valores fijos son el respaldo si la variable no existe
  function leer_color(variable, respaldo) {
    const valor = getComputedStyle(document.documentElement).getPropertyValue(variable).trim();
    return valor || respaldo;
  }
  const colores = {
    fondo: leer_color('--color_fondo', '#0a1428'),
    texto: leer_color('--color_texto', '#eef2fa'),
    acento: leer_color('--color_acento', '#6fb4ff'),
    acento_claro: leer_color('--color_acento_claro', '#8cc4ff'),
    alerta: leer_color('--color_alerta', '#f2c46b'),
    error: leer_color('--color_error', '#ff8a78'),
    naranja: '#ff9f5a',              // profundidad media (contrato §3)
    texto_sobre_acento: '#071226',
  };

  // Ids de fuentes y capas (todas con prefijo samati_). El orden de esta lista es el orden de dibujo
  const fuentes = ['samati_zonas', 'samati_geocerca', 'samati_waypoints_linea', 'samati_waypoints_puntos',
    'samati_dron_rastros', 'samati_dron_marcadores'];
  const capa_puntos_waypoints = 'samati_waypoints_punto';
  const capa_relleno_zonas = 'samati_zonas_relleno';

  // Estado por mapa (no se guarda nada en el objeto de MapLibre)
  const estados = new WeakMap();

  // ===== Carga de MapLibre (ES module) y del protocolo pmtiles:// =====
  let protocolo_pmtiles = null;
  const mapa_samati_listo = (window.maplibregl ? Promise.resolve(window.maplibregl) : import(url_maplibre))
    .then((maplibre) => {
      if (!window.maplibregl) window.maplibregl = maplibre;
      if (window.pmtiles && !protocolo_pmtiles) {
        protocolo_pmtiles = new pmtiles.Protocol();
        maplibre.addProtocol('pmtiles', protocolo_pmtiles.tile);
      }
      return maplibre;
    });
  mapa_samati_listo.catch((error) => console.error('mapa_samati: no se pudo cargar MapLibre desde vendor/', error));

  // ===== Utilidades geográficas =====
  // ÚNICA conversión a [lon, lat] en el frontend
  function a_lng_lat(punto) {
    return [Number(punto.longitude), Number(punto.latitude)];
  }

  // Haversine con R = 6 371 000 m (igual que mapa_bm.distancia_m en la API)
  function distancia_m(a, b) {
    const rad = Math.PI / 180;
    const lat_1 = Number(a.latitude) * rad;
    const lat_2 = Number(b.latitude) * rad;
    const d_lat = lat_2 - lat_1;
    const d_lon = (Number(b.longitude) - Number(a.longitude)) * rad;
    const h = Math.sin(d_lat / 2) ** 2 + Math.cos(lat_1) * Math.cos(lat_2) * Math.sin(d_lon / 2) ** 2;
    return 2 * radio_tierra_m * Math.asin(Math.min(1, Math.sqrt(h)));
  }

  function es_coordenada_valida(punto) {
    if (!punto) return false;
    const lat = punto.latitude;
    const lon = punto.longitude;
    if (typeof lat !== 'number' || typeof lon !== 'number' || !Number.isFinite(lat) || !Number.isFinite(lon)) return false;
    return lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180;
  }

  // Polígono cerrado (lados + 1 posiciones) con la misma aproximación que circulo_geojson de la API
  function circulo_lng_lat(centro, radio_m, lados) {
    const d_lat = radio_m / 111320;
    const d_lon = radio_m / (111320 * Math.cos(centro.latitude * Math.PI / 180));
    const anillo = [];
    for (let k = 0; k < lados; k++) {
      const angulo = 2 * Math.PI * k / lados;
      anillo.push(a_lng_lat({ latitude: centro.latitude + d_lat * Math.sin(angulo),
                              longitude: centro.longitude + d_lon * Math.cos(angulo) }));
    }
    anillo.push(anillo[0].slice());
    return anillo;
  }

  function coleccion(features) {
    return { type: 'FeatureCollection', features };
  }

  // ===== Íconos dibujados en canvas (no dependen de sprites ni de fuentes del mapa) =====
  const proporcion_icono = 2;

  function lienzo_icono(lado_css) {
    const lienzo = document.createElement('canvas');
    lienzo.width = lienzo.height = lado_css * proporcion_icono;
    const contexto = lienzo.getContext('2d');
    contexto.scale(proporcion_icono, proporcion_icono);
    return { lienzo, contexto };
  }

  function dibujar_icono_waypoint(numero, es_invalido) {
    const lado = 28;
    const { lienzo, contexto } = lienzo_icono(lado);
    contexto.beginPath();
    contexto.arc(lado / 2, lado / 2, 11, 0, Math.PI * 2);
    contexto.fillStyle = es_invalido ? colores.error : colores.acento;
    contexto.fill();
    contexto.lineWidth = 2.5;
    contexto.strokeStyle = colores.fondo;
    contexto.stroke();
    contexto.fillStyle = colores.texto_sobre_acento;
    contexto.font = '600 ' + (numero > 9 ? 11 : 13) + 'px "IBM Plex Mono", ui-monospace, monospace';
    contexto.textAlign = 'center';
    contexto.textBaseline = 'middle';
    contexto.fillText(String(numero), lado / 2, lado / 2 + 0.5);
    return lienzo;
  }

  function dibujar_icono_dron(con_rumbo) {
    const lado = 34;
    const { lienzo, contexto } = lienzo_icono(lado);
    const c = lado / 2;
    contexto.lineJoin = 'round';
    contexto.lineWidth = 2.5;
    contexto.strokeStyle = colores.fondo;
    contexto.fillStyle = colores.texto;
    contexto.beginPath();
    if (con_rumbo) {
      // Flecha que apunta al norte; icon-rotate la gira con el rumbo
      contexto.moveTo(c, 3);
      contexto.lineTo(c + 11, lado - 5);
      contexto.lineTo(c, lado - 11);
      contexto.lineTo(c - 11, lado - 5);
      contexto.closePath();
    } else {
      contexto.arc(c, c, 8, 0, Math.PI * 2);
    }
    contexto.fill();
    contexto.stroke();
    contexto.beginPath();
    contexto.arc(c, c, con_rumbo ? 3 : 3.5, 0, Math.PI * 2);
    contexto.fillStyle = colores.acento;
    contexto.fill();
    return lienzo;
  }

  function dibujar_icono_home() {
    // Rombo como el logo del sitio (.logo_marca)
    const lado = 26;
    const { lienzo, contexto } = lienzo_icono(lado);
    const c = lado / 2;
    contexto.beginPath();
    contexto.moveTo(c, 3);
    contexto.lineTo(lado - 3, c);
    contexto.lineTo(c, lado - 3);
    contexto.lineTo(3, c);
    contexto.closePath();
    contexto.fillStyle = colores.fondo;
    contexto.fill();
    contexto.lineWidth = 2.5;
    contexto.strokeStyle = colores.acento;
    contexto.stroke();
    contexto.beginPath();
    contexto.arc(c, c, 3, 0, Math.PI * 2);
    contexto.fillStyle = colores.acento;
    contexto.fill();
    return lienzo;
  }

  function generar_icono(mapa, id) {
    let lienzo = null;
    const coincidencia = /^samati_wp_(normal|invalido)_(\d+)$/.exec(id);
    if (coincidencia) lienzo = dibujar_icono_waypoint(Number(coincidencia[2]), coincidencia[1] === 'invalido');
    else if (id === 'samati_icono_dron') lienzo = dibujar_icono_dron(true);
    else if (id === 'samati_icono_dron_sin_rumbo') lienzo = dibujar_icono_dron(false);
    else if (id === 'samati_icono_home') lienzo = dibujar_icono_home();
    if (!lienzo || mapa.hasImage(id)) return;
    const datos = lienzo.getContext('2d').getImageData(0, 0, lienzo.width, lienzo.height);
    mapa.addImage(id, datos, { pixelRatio: proporcion_icono });
  }

  // ===== Estilo base =====
  function estilo_base() {
    const estilo = {
      version: 8,
      sources: {},
      layers: [{ id: 'samati_fondo', type: 'background', paint: { 'background-color': colores.fondo } }],
    };
    if (modo_dev) {
      // Solo desarrollo: nunca se pide nada a tile.openstreetmap.org sin ?dev=1
      estilo.sources.samati_osm_dev = {
        type: 'raster', tileSize: 256, maxzoom: 19,
        tiles: ['https://tile.openstreetmap.org/{z}/{x}/{y}.png'],
      };
      estilo.layers.push({ id: 'samati_osm_dev', type: 'raster', source: 'samati_osm_dev' });
    }
    return estilo;
  }

  function color_por_profundidad() {
    return ['step', ['to-number', ['get', 'profundidad_m'], 0],
      colores.alerta, 0.30, colores.naranja, 0.60, colores.error];
  }

  function crear_capas(mapa) {
    for (const id of fuentes) {
      mapa.addSource(id, { type: 'geojson', data: coleccion([]), generateId: id === 'samati_zonas' });
    }
    const es_poligono = ['==', ['geometry-type'], 'Polygon'];
    const es_punto = ['==', ['geometry-type'], 'Point'];
    const capas = [
      { id: capa_relleno_zonas, type: 'fill', source: 'samati_zonas',
        paint: { 'fill-color': color_por_profundidad(), 'fill-opacity': 0.35 } },
      { id: 'samati_zonas_borde', type: 'line', source: 'samati_zonas',
        paint: { 'line-color': color_por_profundidad(), 'line-width': 2 } },
      { id: 'samati_geocerca_relleno', type: 'fill', source: 'samati_geocerca', filter: es_poligono,
        paint: { 'fill-color': colores.acento, 'fill-opacity': 0.06 } },
      { id: 'samati_geocerca_borde', type: 'line', source: 'samati_geocerca', filter: es_poligono,
        paint: { 'line-color': colores.acento, 'line-width': 1.5, 'line-opacity': 0.8, 'line-dasharray': [3, 2] } },
      { id: 'samati_waypoints_linea', type: 'line', source: 'samati_waypoints_linea',
        layout: { 'line-join': 'round', 'line-cap': 'round' },
        paint: { 'line-color': colores.acento, 'line-width': 2.5, 'line-opacity': 0.9 } },
      { id: 'samati_dron_rastro', type: 'line', source: 'samati_dron_rastros',
        layout: { 'line-join': 'round', 'line-cap': 'round' },
        paint: { 'line-color': colores.acento_claro, 'line-width': 3, 'line-opacity': 0.55 } },
      { id: 'samati_geocerca_home', type: 'symbol', source: 'samati_geocerca', filter: es_punto,
        layout: { 'icon-image': 'samati_icono_home', 'icon-allow-overlap': true, 'icon-ignore-placement': true } },
      { id: capa_puntos_waypoints, type: 'symbol', source: 'samati_waypoints_puntos',
        layout: {
          'icon-image': ['concat', 'samati_wp_', ['get', 'estado'], '_', ['to-string', ['get', 'numero']]],
          'icon-allow-overlap': true, 'icon-ignore-placement': true,
        } },
      { id: 'samati_dron_marcador', type: 'symbol', source: 'samati_dron_marcadores',
        layout: {
          'icon-image': ['case', ['get', 'tiene_rumbo'], 'samati_icono_dron', 'samati_icono_dron_sin_rumbo'],
          'icon-rotate': ['get', 'heading'], 'icon-rotation-alignment': 'map',
          'icon-allow-overlap': true, 'icon-ignore-placement': true,
        } },
    ];
    for (const capa of capas) mapa.addLayer(capa);
  }

  // ===== Fondo PMTiles (o fondo liso si falla) =====
  function avisar_fondo(mapa, tipo, motivo) {
    const estado = estados.get(mapa);
    if (!estado) return;
    estado.fondo = tipo;
    if (tipo === 'liso' && !estado.aviso_fondo) {
      estado.aviso_fondo = true;
      console.warn('mapa_samati: sin teselas de fondo (' + motivo + '); se usa fondo liso y las capas siguen funcionando.');
    }
    mapa.getContainer().dispatchEvent(new CustomEvent('samati_fondo', { detail: { tipo, motivo: motivo || '' } }));
  }

  function cargar_fondo(mapa, url_api) {
    if (modo_dev) { avisar_fondo(mapa, 'osm_dev'); return; }
    if (!url_api) { avisar_fondo(mapa, 'liso', 'no hay api_url'); return; }
    if (!window.pmtiles || !window.basemaps || !protocolo_pmtiles) {
      avisar_fondo(mapa, 'liso', 'faltan vendor/pmtiles o vendor/protomaps-basemaps');
      return;
    }
    const url_pmtiles = url_api + '/mapas/samati.pmtiles';
    let archivo = protocolo_pmtiles.get(url_pmtiles);
    if (!archivo) {
      archivo = new pmtiles.PMTiles(url_pmtiles);
      protocolo_pmtiles.add(archivo);
    }
    archivo.getHeader().then(() => {
      const estado = estados.get(mapa);
      if (!estado || estado.eliminado) return;
      mapa.setGlyphs(base_mapas + 'fuentes/{fontstack}/{range}.pbf');
      mapa.setSprite(base_mapas + 'sprites/v4/dark');
      mapa.addSource('samati_protomaps', { type: 'vector', url: 'pmtiles://' + url_pmtiles, attribution: atribucion_protomaps });
      const capas_base = basemaps.layers('samati_protomaps', basemaps.namedFlavor('dark'), { lang: 'es' });
      // Debajo de las capas de SAMATI y encima del fondo liso
      const primera_samati = mapa.getStyle().layers.find((capa) => capa.id !== 'samati_fondo').id;
      for (const capa of capas_base) mapa.addLayer({ ...capa, id: 'samati_base_' + capa.id }, primera_samati);
      avisar_fondo(mapa, 'pmtiles');
    }).catch((error) => {
      avisar_fondo(mapa, 'liso', 'no se pudo leer ' + url_pmtiles + ': ' + (error && error.message ? error.message : error));
    });
  }

  // ===== Creación del mapa =====
  function mostrar_aviso(contenedor, texto) {
    const aviso = document.createElement('p');
    aviso.className = 'mapa_samati_aviso';
    aviso.setAttribute('role', 'alert');
    aviso.textContent = texto;
    contenedor.append(aviso);
  }

  function crear_mapa(id_contenedor, opciones) {
    opciones = opciones || {};
    const contenedor = typeof id_contenedor === 'string' ? document.getElementById(id_contenedor) : id_contenedor;
    if (!contenedor) throw new Error('crear_mapa: no existe el contenedor "' + id_contenedor + '"');
    const maplibre = window.maplibregl;
    if (!maplibre) throw new Error('crear_mapa: MapLibre aún no carga; llámala dentro de mapa_samati_listo.then(...)');

    const centro = es_coordenada_valida(opciones.centro) ? opciones.centro : centro_por_defecto;
    const zoom = Number.isFinite(opciones.zoom) ? opciones.zoom : 13;
    // api_url de main.js; opciones.api_url solo la usa la página de prueba (?api=)
    const url_api = (typeof opciones.api_url === 'string' && opciones.api_url)
      ? opciones.api_url
      : (typeof api_url === 'string' ? api_url : '');

    contenedor.classList.add('mapa_samati');
    let mapa;
    try {
      mapa = new maplibre.Map({
        container: contenedor,
        style: estilo_base(),
        center: a_lng_lat(centro),
        zoom,
        attributionControl: false,
        dragRotate: false,
        pitchWithRotate: false,
        touchPitch: false,
        maxPitch: 0,
        locale: {
          'NavigationControl.ZoomIn': 'Acercar',
          'NavigationControl.ZoomOut': 'Alejar',
          'NavigationControl.ResetBearing': 'Orientar al norte',
          'AttributionControl.ToggleAttribution': 'Mostrar atribución',
        },
      });
    } catch (error) {
      console.error('mapa_samati: no se pudo crear el mapa', error);
      mostrar_aviso(contenedor, 'Este navegador no puede dibujar el mapa (WebGL no disponible).');
      return null;
    }

    mapa.touchZoomRotate.disableRotation();
    mapa.addControl(new maplibre.AttributionControl({ compact: false, customAttribution: atribucion_osm }), 'bottom-right');
    mapa.addControl(new maplibre.NavigationControl({ showCompass: false }), 'top-right');
    mapa.addControl(new maplibre.ScaleControl({ unit: 'metric' }), 'bottom-left');

    estados.set(mapa, {
      listo: false,
      eliminado: false,
      fondo: modo_dev ? 'osm_dev' : 'cargando',
      aviso_fondo: false,
      drones: new Map(),
      waypoints: { lista: [], editable: false, al_cambiar: null, invalidos: new Set(), geocerca: null },
      zonas: { datos: coleccion([]), al_clic: null },
      arrastre: null,
      toque: null,
      ignorar_clic_hasta: 0,
    });

    // MapLibre 6: los íconos de SAMATI se generan cuando el estilo los pide (los demás vienen del sprite)
    mapa.setMissingStyleImageResolver((id) => {
      if (String(id).startsWith('samati_')) generar_icono(mapa, id);
    });
    mapa.on('remove', () => { estados.get(mapa).eliminado = true; });
    mapa.on('load', () => {
      crear_capas(mapa);
      registrar_eventos(mapa);
      estados.get(mapa).listo = true;
      renderizar_dron(mapa);
      renderizar_waypoints(mapa);
      renderizar_zonas(mapa);
      cargar_fondo(mapa, url_api.replace(/\/+$/, ''));
    });
    return mapa;
  }

  function poner_datos(mapa, id_fuente, datos) {
    const fuente = mapa.getSource(id_fuente);
    if (fuente) fuente.setData(datos);
  }

  function obtener_estado(mapa) {
    const estado = mapa ? estados.get(mapa) : null;
    return estado && !estado.eliminado ? estado : null;
  }

  // ===== Capa del dron =====
  function capa_dron_actualizar(mapa, machine, posicion) {
    const estado = obtener_estado(mapa);
    if (!estado || !posicion) return;
    const lat = posicion.latitude;
    const lon = posicion.longitude;
    // Coordenadas no numéricas o (0, 0) (GPS sin fix): se ignoran
    if (!es_coordenada_valida({ latitude: lat, longitude: lon }) || (lat === 0 && lon === 0)) return;
    const clave = String(machine);
    let dron = estado.drones.get(clave);
    if (!dron) {
      dron = { posicion: null, heading: null, rastro: [] };
      estado.drones.set(clave, dron);
    }
    const punto = a_lng_lat({ latitude: lat, longitude: lon });
    const ultimo = dron.rastro[dron.rastro.length - 1];
    if (!ultimo || ultimo[0] !== lon || ultimo[1] !== lat) {
      dron.rastro.push(punto);
      if (dron.rastro.length > max_puntos_rastro) dron.rastro.splice(0, dron.rastro.length - max_puntos_rastro);
    }
    dron.posicion = punto;
    const rumbo = posicion.heading;
    dron.heading = typeof rumbo === 'number' && Number.isFinite(rumbo) ? ((rumbo % 360) + 360) % 360 : null;
    renderizar_dron(mapa);
  }

  function capa_dron_limpiar(mapa, machine) {
    const estado = obtener_estado(mapa);
    if (!estado) return;
    if (machine === undefined || machine === null) estado.drones.clear();
    else estado.drones.delete(String(machine));
    renderizar_dron(mapa);
  }

  function renderizar_dron(mapa) {
    const estado = obtener_estado(mapa);
    if (!estado || !estado.listo) return;
    const marcadores = [];
    const rastros = [];
    for (const [machine, dron] of estado.drones) {
      marcadores.push({
        type: 'Feature',
        geometry: { type: 'Point', coordinates: dron.posicion },
        properties: { machine, heading: dron.heading === null ? 0 : dron.heading, tiene_rumbo: dron.heading !== null },
      });
      if (dron.rastro.length >= 2) {
        rastros.push({ type: 'Feature', geometry: { type: 'LineString', coordinates: dron.rastro }, properties: { machine } });
      }
    }
    poner_datos(mapa, 'samati_dron_marcadores', coleccion(marcadores));
    poner_datos(mapa, 'samati_dron_rastros', coleccion(rastros));
  }

  // ===== Capa de waypoints =====
  function limpiar_punto(punto) {
    const limpio = { latitude: punto.latitude, longitude: punto.longitude };
    if (punto.altitude !== undefined && punto.altitude !== null) limpio.altitude = punto.altitude;
    return limpio;
  }

  function capa_waypoints_dibujar(mapa, coordinates_list, opciones) {
    const estado = obtener_estado(mapa);
    if (!estado) return;
    opciones = opciones || {};
    const waypoints = estado.waypoints;
    waypoints.lista = Array.isArray(coordinates_list) ? coordinates_list.map((punto) => ({ ...punto })) : [];
    waypoints.editable = Boolean(opciones.editable);
    waypoints.al_cambiar = typeof opciones.al_cambiar === 'function' ? opciones.al_cambiar : null;
    waypoints.invalidos = new Set(Array.isArray(opciones.invalidos) ? opciones.invalidos.map(Number) : []);
    const geocerca = opciones.geocerca;
    waypoints.geocerca = geocerca && es_coordenada_valida(geocerca.home) && Number(geocerca.radio_m) > 0
      ? { home: geocerca.home, radio_m: Number(geocerca.radio_m) } : null;
    mapa.getContainer().classList.toggle('mapa_samati_editable', waypoints.editable);
    renderizar_waypoints(mapa);
  }

  function renderizar_waypoints(mapa) {
    const estado = obtener_estado(mapa);
    if (!estado || !estado.listo) return;
    const { lista, invalidos, geocerca } = estado.waypoints;
    const puntos = [];
    const linea = [];
    lista.forEach((punto, indice) => {
      if (!es_coordenada_valida(punto)) return;
      const posicion = a_lng_lat(punto);
      linea.push(posicion);
      puntos.push({
        type: 'Feature',
        geometry: { type: 'Point', coordinates: posicion },
        properties: { indice, numero: indice + 1, estado: invalidos.has(indice) ? 'invalido' : 'normal' },
      });
    });
    poner_datos(mapa, 'samati_waypoints_puntos', coleccion(puntos));
    poner_datos(mapa, 'samati_waypoints_linea', coleccion(linea.length >= 2
      ? [{ type: 'Feature', geometry: { type: 'LineString', coordinates: linea }, properties: {} }] : []));
    const cerca = [];
    if (geocerca) {
      cerca.push({ type: 'Feature', geometry: { type: 'Polygon', coordinates: [circulo_lng_lat(geocerca.home, geocerca.radio_m, 64)] }, properties: { radio_m: geocerca.radio_m } });
      cerca.push({ type: 'Feature', geometry: { type: 'Point', coordinates: a_lng_lat(geocerca.home) }, properties: {} });
    }
    poner_datos(mapa, 'samati_geocerca', coleccion(cerca));
  }

  // Tras un cambio hecho en el mapa: los índices inválidos ya no valen (quien llama los recalcula en al_cambiar)
  function notificar_cambio(mapa) {
    const waypoints = estados.get(mapa).waypoints;
    waypoints.invalidos = new Set();
    renderizar_waypoints(mapa);
    if (!waypoints.al_cambiar) return;
    try {
      waypoints.al_cambiar(waypoints.lista.map(limpiar_punto));
    } catch (error) {
      console.error('mapa_samati: error en al_cambiar', error);
    }
  }

  function indice_bajo_puntero(mapa, punto, holgura) {
    const caja = [[punto.x - holgura, punto.y - holgura], [punto.x + holgura, punto.y + holgura]];
    const encontrados = mapa.queryRenderedFeatures(caja, { layers: [capa_puntos_waypoints] });
    return encontrados.length ? Number(encontrados[0].properties.indice) : -1;
  }

  function mover_waypoint(mapa, indice, lng_lat) {
    const lista = estados.get(mapa).waypoints.lista;
    if (!lista[indice]) return;
    // Conserva altitude y cualquier otro campo del punto movido
    lista[indice] = { ...lista[indice], latitude: lng_lat.lat, longitude: lng_lat.lng };
    renderizar_waypoints(mapa);
  }

  function borrar_waypoint(mapa, indice) {
    const lista = estados.get(mapa).waypoints.lista;
    if (indice < 0 || indice >= lista.length) return;
    lista.splice(indice, 1);
    notificar_cambio(mapa);
  }

  function distancia_px(a, b) {
    return Math.hypot(a.x - b.x, a.y - b.y);
  }

  // ===== Eventos (editor de waypoints y clic en zonas) =====
  function registrar_eventos(mapa) {
    const estado = estados.get(mapa);
    const lienzo = mapa.getCanvasContainer();

    mapa.on('click', (evento) => {
      if (estado.waypoints.editable) {
        if (performance.now() < estado.ignorar_clic_hasta) return;
        if (indice_bajo_puntero(mapa, evento.point, 6) >= 0) return;
        estado.waypoints.lista.push({ latitude: evento.lngLat.lat, longitude: evento.lngLat.lng });
        notificar_cambio(mapa);
        return;
      }
      // Con el editor activo, un clic agrega un waypoint y no abre la zona
      const al_clic = estado.zonas.al_clic;
      if (!al_clic) return;
      const zonas = mapa.queryRenderedFeatures(evento.point, { layers: [capa_relleno_zonas] });
      if (!zonas.length) return;
      const original = estado.zonas.datos.features[zonas[0].id];
      try {
        al_clic({ ...(original ? original.properties : zonas[0].properties) });
      } catch (error) {
        console.error('mapa_samati: error en al_clic', error);
      }
    });

    // Ratón: arrastrar un punto lo mueve
    mapa.on('mousedown', (evento) => {
      if (!estado.waypoints.editable || evento.originalEvent.button !== 0) return;
      const indice = indice_bajo_puntero(mapa, evento.point, 6);
      if (indice < 0) return;
      evento.preventDefault();   // evita que el mapa se desplace
      estado.arrastre = { indice, inicio: evento.point, movido: false };
      lienzo.style.cursor = 'grabbing';
    });
    mapa.on('mousemove', (evento) => {
      const arrastre = estado.arrastre;
      if (arrastre) {
        if (!arrastre.movido && distancia_px(evento.point, arrastre.inicio) < 3) return;
        arrastre.movido = true;
        mover_waypoint(mapa, arrastre.indice, evento.lngLat);
        return;
      }
      if (estado.waypoints.editable) {
        lienzo.style.cursor = indice_bajo_puntero(mapa, evento.point, 6) >= 0 ? 'grab' : '';
      } else if (estado.zonas.al_clic) {
        lienzo.style.cursor = mapa.queryRenderedFeatures(evento.point, { layers: [capa_relleno_zonas] }).length ? 'pointer' : '';
      }
    });
    mapa.on('mouseup', () => {
      const arrastre = estado.arrastre;
      if (!arrastre) return;
      estado.arrastre = null;
      lienzo.style.cursor = '';
      if (arrastre.movido) {
        estado.ignorar_clic_hasta = performance.now() + 300;
        notificar_cambio(mapa);
      }
    });

    // Clic derecho sobre un punto: lo borra
    mapa.on('contextmenu', (evento) => {
      if (!estado.waypoints.editable) return;
      // En táctil el navegador manda contextmenu al mantener: lo resuelve el temporizador de 600 ms
      if (estado.toque) { evento.originalEvent.preventDefault(); return; }
      const indice = indice_bajo_puntero(mapa, evento.point, 6);
      if (indice < 0) return;
      evento.originalEvent.preventDefault();
      borrar_waypoint(mapa, indice);
    });

    // Táctil: arrastrar mueve; mantener 600 ms sin mover borra
    mapa.on('touchstart', (evento) => {
      if (!estado.waypoints.editable || evento.points.length !== 1) return;
      const indice = indice_bajo_puntero(mapa, evento.point, 14);
      if (indice < 0) return;
      evento.preventDefault();
      const toque = { indice, inicio: evento.point, movido: false, borrado: false, temporizador: 0 };
      toque.temporizador = setTimeout(() => {
        if (estado.toque !== toque || toque.movido) return;
        toque.borrado = true;
        estado.ignorar_clic_hasta = performance.now() + 800;
        borrar_waypoint(mapa, indice);
      }, tiempo_mantener_ms);
      estado.toque = toque;
    });
    mapa.on('touchmove', (evento) => {
      const toque = estado.toque;
      if (!toque || toque.borrado) return;
      evento.preventDefault();
      if (!toque.movido && distancia_px(evento.point, toque.inicio) < 8) return;
      toque.movido = true;
      clearTimeout(toque.temporizador);
      mover_waypoint(mapa, toque.indice, evento.lngLat);
    });
    const terminar_toque = () => {
      const toque = estado.toque;
      if (!toque) return;
      clearTimeout(toque.temporizador);
      estado.toque = null;
      estado.ignorar_clic_hasta = Math.max(estado.ignorar_clic_hasta, performance.now() + 400);
      if (toque.movido && !toque.borrado) notificar_cambio(mapa);
    };
    mapa.on('touchend', terminar_toque);
    mapa.on('touchcancel', terminar_toque);
  }

  // ===== Capa de zonas =====
  function capa_zonas_dibujar(mapa, feature_collection, opciones) {
    const estado = obtener_estado(mapa);
    if (!estado) return;
    opciones = opciones || {};
    const es_coleccion = feature_collection && feature_collection.type === 'FeatureCollection' && Array.isArray(feature_collection.features);
    estado.zonas.datos = es_coleccion ? feature_collection : coleccion([]);
    estado.zonas.al_clic = typeof opciones.al_clic === 'function' ? opciones.al_clic : null;
    renderizar_zonas(mapa);
  }

  function renderizar_zonas(mapa) {
    const estado = obtener_estado(mapa);
    if (!estado || !estado.listo) return;
    poner_datos(mapa, 'samati_zonas', estado.zonas.datos);
  }

  // ===== Exportación global =====
  Object.assign(window, {
    a_lng_lat,
    distancia_m,
    crear_mapa,
    capa_dron_actualizar,
    capa_dron_limpiar,
    capa_waypoints_dibujar,
    capa_zonas_dibujar,
    mapa_samati_listo,
  });
})();
