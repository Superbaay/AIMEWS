// Misiones, rutas y alertas (tablero con el mapa como protagonista).
// Depende de ../../main.js (api_url, leer_token, observador de .revelar), ../sesion_panel.js (sesión, pedir_api,
// enviar_json, formatear_fecha, es_numero, mostrar_resultado, leer/guardar_preferencia), ../mapa_samati.js
// (crear_mapa, capa_zonas_dibujar, capa_waypoints_dibujar, distancia_m, a_lng_lat, mapa_samati_listo) y
// ../plan_mision.js (validar_nombre_plan, validar_plan_mision, leer_errores_api y las constantes del contrato §2).
// Permisos de la API: ver desde nivel 3; atender alertas y guardar o borrar rutas desde nivel 4.
// Las misiones no se crean aquí: nacen cuando Control_dron manda iniciar_mision y el dron la recibe. Esta página
// NO manda comandos al dron: las rutas se guardan (POST /mission_plans) y se vuelan desde Control del dron → Mapa.
// Mapa (contrato docs/mapa/contratos_mapa.md §2.1, §2.2 y §3): zonas = alertas pendientes de GET /mapa/zonas; los
// waypoints de una misión salen de GET /missions/{number} (la lista no los trae). La capa de waypoints es una sola
// por mapa: la usa el editor de rutas mientras está abierto y, si no, la ruta elegida (misión o ruta guardada).
const rango_roles = { '1': 1, '2': 2, '3': 3, '4': 4, 'O5-1': 5 };
const rango_para_ver = 3;
const rango_para_atender = 4;
const rango_para_rutas = 4;                 // POST y DELETE /mission_plans
const intervalo_actualizacion_ms = 10000;   // la meta del Anexo es alerta en < 10 s (también refresca el mapa)
const tiempo_confirmar_ms = 4000;           // el segundo clic de "Borrar", "Atendida" o "Descartar" caduca solo
const centro_mapa = { latitude: 21.1619, longitude: -86.8515 };   // Cancún (contrato §3)
const clave_pestana = 'samati_misiones_pestana';

// Sin sesión (token vencido o borrado) se vuelve al login
const sesion = leer_sesion();
if (sesion) iniciar_misiones();
else salir_del_panel();

function iniciar_misiones() {
  const por_id = (id) => document.getElementById(id);
  const aviso_permisos = por_id('aviso_permisos');
  const contenido_misiones = por_id('contenido_misiones');
  const total_pendientes = por_id('total_pendientes');
  const filtro_alertas = por_id('filtro_alertas');
  const estado_alertas = por_id('estado_alertas');
  const lista_alertas = por_id('lista_alertas');
  const estado_misiones = por_id('estado_misiones');
  const lista_misiones = por_id('lista_misiones');
  const vista_lista_misiones = por_id('vista_lista_misiones');
  const detalle_mision = por_id('detalle_mision');
  const detalle_titulo = por_id('detalle_titulo');
  const detalle_meta = por_id('detalle_meta');
  const detalle_cabecera = por_id('detalle_cabecera');
  const detalle_cuerpo = por_id('detalle_cuerpo');
  const detalle_nota = por_id('detalle_nota');
  const dialogo_foto = por_id('dialogo_foto');
  const imagen_alerta = por_id('imagen_alerta');
  const titulo_foto = por_id('titulo_foto');
  const tarjeta_mapa_alertas = por_id('tarjeta_mapa_alertas');
  const contenedor_mapa = por_id('mapa_alertas');
  const resumen_mapa = por_id('resumen_mapa');
  const detalle_zona = por_id('detalle_zona');
  const chip_ruta = por_id('chip_ruta');
  const nota_ruta = por_id('nota_ruta');
  const boton_quitar_ruta = por_id('boton_quitar_ruta');
  const aviso_editor = por_id('aviso_editor');
  // Rutas
  const vista_lista_rutas = por_id('vista_lista_rutas');
  const vista_editor_ruta = por_id('vista_editor_ruta');
  const boton_nueva_ruta = por_id('boton_nueva_ruta');
  const resultado_rutas = por_id('resultado_rutas');
  const estado_rutas = por_id('estado_rutas');
  const guia_rutas = por_id('guia_rutas');
  const lista_rutas = por_id('lista_rutas');
  const titulo_editor = por_id('titulo_editor');
  const insignia_geocerca = por_id('insignia_geocerca');
  const boton_cerrar_editor = por_id('boton_cerrar_editor');
  const texto_home = por_id('texto_home');
  const boton_fijar_home = por_id('boton_fijar_home');
  const campo_altitud_defecto = por_id('campo_altitud_defecto');
  const boton_altitud_todos = por_id('boton_altitud_todos');
  const tabla_waypoints_cuerpo = por_id('tabla_waypoints_cuerpo');
  const tabla_waypoints_vacia = por_id('tabla_waypoints_vacia');
  const resumen_ruta = por_id('resumen_ruta');
  const boton_vaciar_ruta = por_id('boton_vaciar_ruta');
  const lista_errores_ruta = por_id('lista_errores_ruta');
  const campo_nombre_ruta = por_id('campo_nombre_ruta');
  const boton_guardar_ruta = por_id('boton_guardar_ruta');
  const motivo_guardar = por_id('motivo_guardar');
  const resultado_editor = por_id('resultado_editor');
  const aviso_punto_control = por_id('aviso_punto_control');
  if (aviso_punto_control) aviso_punto_control.textContent = texto_aviso_punto_control;   // plan_mision.js (R7A-18)

  mostrar_datos_sesion(sesion);
  const rango = rango_roles[sesion.rol] ?? 0;
  if (rango < rango_para_ver) {
    aviso_permisos.hidden = false;
    contenido_misiones.hidden = true;
    return;
  }
  const puede_atender = rango >= rango_para_atender;
  const puede_editar_rutas = rango >= rango_para_rutas;
  const sin_movimiento = matchMedia('(prefers-reduced-motion: reduce)').matches;
  const es_apilado = matchMedia('(max-width: 899px)');   // teléfono: la página se apila y se desplaza

  // ===== Utilidades =====
  // Todo el texto que viene de la API va con textContent, nunca con innerHTML
  function crear(etiqueta, clase, texto) {
    const elemento = document.createElement(etiqueta);
    if (clase) elemento.className = clase;
    if (texto !== undefined && texto !== null) elemento.textContent = texto;
    return elemento;
  }

  function crear_boton(texto, clase, al_clic) {
    const boton = crear('button', clase, texto);
    boton.type = 'button';
    if (al_clic) boton.addEventListener('click', al_clic);
    return boton;
  }

  function insignia(estado) {
    return crear('span', 'insignia_estado insignia_estado_' + estado, estado.replace('_', ' '));
  }

  function metros(valor, decimales = 2) {
    return es_numero(valor) ? valor.toFixed(decimales) + ' m' : '—';
  }

  function centimetros(valor) {
    return es_numero(valor) ? Math.round(valor * 100) + ' cm' : '—';
  }

  function coordenada(valor, decimales = 5) {
    return es_numero(valor) ? valor.toFixed(decimales) : '—';
  }

  function coordenada_valida(punto) {
    return Boolean(punto) && es_numero(punto.latitude) && es_numero(punto.longitude)
      && Math.abs(punto.latitude) <= 90 && Math.abs(punto.longitude) <= 180;
  }

  function punto_limpio(punto) {
    const limpio = { latitude: punto.latitude, longitude: punto.longitude };
    if (punto.altitude !== undefined && punto.altitude !== null) limpio.altitude = punto.altitude;
    return limpio;
  }

  // En el tablero de escritorio todo cabe en la ventana: solo se desplaza la página apilada del teléfono
  function llevar_a_la_vista(elemento, bloque = 'start') {
    if (es_apilado.matches) elemento.scrollIntoView({ behavior: sin_movimiento ? 'auto' : 'smooth', block: bloque });
  }

  // Acciones destructivas: el primer clic cambia el texto y el segundo (antes de 4 s) confirma
  function con_confirmacion(boton, texto_confirmar, accion) {
    const texto_original = boton.textContent;
    let temporizador = null;
    boton.addEventListener('click', () => {
      if (!temporizador) {
        boton.textContent = texto_confirmar;
        boton.classList.add('esta_confirmando');
        temporizador = setTimeout(reiniciar, tiempo_confirmar_ms);
        return;
      }
      reiniciar();
      accion();
    });
    function reiniciar() {
      clearTimeout(temporizador);
      temporizador = null;
      boton.textContent = texto_original;
      boton.classList.remove('esta_confirmando');
    }
    return reiniciar;
  }

  // fetch propio para las rutas: pedir_api no devuelve el cuerpo de los errores y aquí hace falta el detail del 422
  async function pedir_con_detalle(ruta, opciones = {}) {
    const token = token_para_pedir();      // el de esta página, no el de otra pestaña (R9A-07)
    let respuesta;
    try {
      respuesta = await fetch(api_url + ruta, { ...opciones, headers: { Authorization: 'Bearer ' + token, ...opciones.headers } });
    } catch (error) {
      throw Object.assign(new Error('No se pudo conectar con el servidor.'), { estado: 0 });
    }
    if (respuesta.status === 401) {
      sesion_rechazada(token);
      throw Object.assign(new Error('sesion_invalida'), { estado: 401 });
    }
    if (respuesta.status === 204) return null;
    let cuerpo = null;
    try { cuerpo = await respuesta.json(); } catch (error) { cuerpo = null; }
    if (!respuesta.ok) {
      const detalle = cuerpo && 'detail' in cuerpo ? cuerpo.detail : null;
      const mensaje = typeof detalle === 'string' ? detalle : 'La API respondió con un error (' + respuesta.status + ').';
      throw Object.assign(new Error(mensaje), { estado: respuesta.status, detalle });
    }
    return cuerpo;
  }

  // ===== Pestañas: Rutas, Misiones y Alertas =====
  const pestanas = [...document.querySelectorAll('.pestana_misiones')];

  function elegir_pestana(pestana, enfocar = false) {
    for (const otra of pestanas) {
      const elegida = otra === pestana;
      otra.setAttribute('aria-selected', String(elegida));
      otra.tabIndex = elegida ? 0 : -1;
      por_id(otra.getAttribute('aria-controls')).hidden = !elegida;
    }
    if (enfocar) pestana.focus();
    guardar_preferencia(clave_pestana, pestana.id);
    if (pestana.id === 'pestana_rutas' && !editor.abierto) cargar_rutas();
  }

  pestanas.forEach((pestana, indice) => {
    pestana.addEventListener('click', () => elegir_pestana(pestana));
    pestana.addEventListener('keydown', (evento) => {
      const pasos = { ArrowRight: 1, ArrowLeft: -1 };
      if (evento.key in pasos) {
        evento.preventDefault();
        elegir_pestana(pestanas[(indice + pasos[evento.key] + pestanas.length) % pestanas.length], true);
      } else if (evento.key === 'Home' || evento.key === 'End') {
        evento.preventDefault();
        elegir_pestana(pestanas[evento.key === 'Home' ? 0 : pestanas.length - 1], true);
      }
    });
  });

  // ===== Pedidos en vuelo =====
  // Cada recurso numera sus pedidos y solo pinta la respuesta del último: con la API lenta (más de 10 s) o dos clics
  // seguidos en "Ver en mapa", una respuesta tardía ya no pisa a la nueva
  const pedidos = { alertas: 0, misiones: 0, zonas: 0, rutas: 0, ruta_mapa: 0, detalle: 0, foto: 0 };
  function nuevo_pedido(recurso) {
    pedidos[recurso] += 1;
    return pedidos[recurso];
  }
  function pedido_vigente(recurso, numero) {
    return pedidos[recurso] === numero;
  }

  // ===== Alertas =====
  async function cargar_alertas() {
    const pedido = nuevo_pedido('alertas');
    try {
      const filtro = filtro_alertas.value ? '?estado=' + filtro_alertas.value : '';
      const [alertas, pendientes] = await Promise.all([
        pedir_api('/alerts' + filtro),
        filtro_alertas.value === 'pendiente' ? null : pedir_api('/alerts?estado=pendiente'),
      ]);
      if (!pedido_vigente('alertas', pedido)) return;
      const total = (pendientes ?? alertas).length;
      total_pendientes.textContent = String(total);
      total_pendientes.classList.toggle('contador_pestana_activo', total > 0);
      pintar_alertas(alertas);
    } catch (error) {
      if (!pedido_vigente('alertas', pedido)) return;
      if (error.message !== 'sesion_invalida') {
        estado_alertas.hidden = false;
        estado_alertas.textContent = error.message;
      }
    }
  }

  function pintar_alertas(alertas) {
    lista_alertas.replaceChildren();
    estado_alertas.hidden = alertas.length > 0;
    estado_alertas.textContent = 'Sin alertas con este filtro.';
    for (const alerta of alertas) {
      const tarjeta = crear('li', 'tarjeta_mision');
      tarjeta.dataset.numero = String(alerta.number);
      if (alerta.estado === 'pendiente') tarjeta.classList.add('tarjeta_alerta_pendiente');

      const fila = crear('div', 'tarjeta_mision_fila');
      fila.append(crear('span', 'profundidad_alerta', centimetros(alerta.profundidad_m)), insignia(alerta.estado));
      tarjeta.append(fila);
      tarjeta.append(crear('span', 'tarjeta_mision_detalle',
        'Alerta #' + alerta.number + ' · ' + alerta.machine + ' · misión #' + alerta.mission_number + ' · waypoint ' + (Number(alerta.indice) + 1)));
      tarjeta.append(crear('span', 'tarjeta_mision_detalle',
        '(' + coordenada(alerta.latitud) + ', ' + coordenada(alerta.longitud) + ') · umbral ' + centimetros(alerta.umbral_m) + ' · ' + formatear_fecha(alerta.date)));
      if (alerta.atendida_por) {
        tarjeta.append(crear('span', 'tarjeta_mision_detalle', alerta.estado + ' por ' + alerta.atendida_por + ', ' + formatear_fecha(alerta.fecha_atencion)));
      }

      const acciones = crear('div', 'tarjeta_mision_acciones');
      if (alerta.estado === 'pendiente' && zona_de(alerta.number)) {
        acciones.append(crear_boton('Ver en mapa', 'boton_acceso', () => ubicar_alerta(alerta.number)));
      }
      if (alerta.foto) acciones.append(crear_boton('Ver foto', 'boton_acceso', () => ver_foto(alerta.number)));
      if (puede_atender && alerta.estado === 'pendiente') {
        acciones.append(...botones_cerrar_alerta(alerta.number));
      } else if (puede_atender && (alerta.estado === 'atendida' || alerta.estado === 'descartada')) {
        acciones.append(boton_reabrir(alerta.number));
      }
      if (acciones.childElementCount) tarjeta.append(acciones);
      lista_alertas.append(tarjeta);
    }
  }

  // "Atendida" y "Descartar" piden un segundo clic (R9A-02): la lista se rehace cada 10 s y los botones cambian de
  // lugar ("Ver en mapa" aparece o no), así que un clic suelto podía sacar del mapa un punto de inundación real
  const textos_cerrar_alerta = [
    ['atendida', 'Atendida', '¿Atendida? Pulsa otra vez'],
    ['descartada', 'Descartar', '¿Descartar? Pulsa otra vez'],
  ];
  function botones_cerrar_alerta(numero) {
    return textos_cerrar_alerta.map(([estado, texto, confirmar]) => {
      const boton = crear_boton(texto, 'boton_acceso');
      con_confirmacion(boton, confirmar, () => cambiar_alerta(numero, estado, boton));
      return boton;
    });
  }

  // Una alerta atendida o descartada (por error, o porque el agua volvió) se reabre desde el panel: vuelve a
  // "pendiente", al mapa y al contador. Es la dirección segura, así que basta un clic
  function boton_reabrir(numero, al_terminar = null) {
    const boton = crear_boton('Reabrir', 'boton_acceso');
    boton.title = 'Volver a marcar la alerta #' + numero + ' como pendiente';
    boton.addEventListener('click', () => cambiar_alerta(numero, 'pendiente', boton, al_terminar));
    return boton;
  }

  // Lista y mapa usan esta misma acción. Al cambiar el estado se vuelven a pedir las alertas y las
  // zonas: la alerta atendida o descartada sale del mapa (y la reabierta vuelve) sin recargar la página
  async function cambiar_alerta(numero, estado, boton, al_terminar = null) {
    boton.disabled = true;
    try {
      await enviar_json('/alerts/' + numero, 'PATCH', { estado });
      if (estado !== 'pendiente' && alerta_en_detalle?.alerta === numero) mostrar_alerta_cerrada(numero, estado);
      if (al_terminar) al_terminar();
      await Promise.all([cargar_zonas(), cargar_alertas()]);
    } catch (error) {
      boton.disabled = false;
      if (error.message !== 'sesion_invalida') {
        estado_alertas.hidden = false;
        estado_alertas.textContent = error.message;
        if (alerta_en_detalle?.alerta === numero) mostrar_nota_detalle(error.message, true);
      }
    }
  }

  // La foto pide token: se baja con fetch y se muestra como blob (un <img src> no manda Authorization)
  async function bajar_foto(numero) {
    const token = token_para_pedir();      // el de esta página, no el de otra pestaña (R9A-07)
    const respuesta = await fetch(api_url + '/alerts/' + numero + '/foto', { headers: { Authorization: 'Bearer ' + token } });
    // Igual que el resto de peticiones: un 401 es sesión terminada
    if (respuesta.status === 401) {
      sesion_rechazada(token);
      throw new Error('sesion_invalida');
    }
    if (!respuesta.ok) throw new Error('No se pudo cargar la foto (' + respuesta.status + ').');
    return URL.createObjectURL(await respuesta.blob());
  }

  // Solo se muestra la foto del ÚLTIMO "Ver foto" (R9A-08): si la de la #5 llega después que la de la #6, se descarta.
  // El diálogo dice de qué alerta es la foto
  async function ver_foto(numero) {
    const pedido = nuevo_pedido('foto');
    try {
      const url_foto = await bajar_foto(numero);
      if (!pedido_vigente('foto', pedido)) { URL.revokeObjectURL(url_foto); return; }
      if (imagen_alerta.src) URL.revokeObjectURL(imagen_alerta.src);
      imagen_alerta.src = url_foto;
      imagen_alerta.alt = 'Foto de la ESP32-CAM al registrarse la alerta #' + numero;
      imagen_alerta.dataset.alerta = String(numero);
      if (titulo_foto) titulo_foto.textContent = 'Alerta #' + numero;
      if (!dialogo_foto.open) dialogo_foto.showModal();
    } catch (error) {
      if (error.message === 'sesion_invalida' || !pedido_vigente('foto', pedido)) return;
      estado_alertas.hidden = false;
      estado_alertas.textContent = error.message;
    }
  }

  // ===== Mapa =====
  // mapa_samati.js publica mapa_samati_listo; si no cargó (vendor/ faltante), la página sigue sin mapa
  let mapa_alertas = null;
  let zonas_actuales = { type: 'FeatureCollection', features: [] };
  let ruta_en_mapa = null;            // {tipo: 'mision' | 'plan', numero, nombre?, waypoints, home?}
  let alerta_en_detalle = null;       // properties de la zona abierta en el detalle
  let zonas_encuadradas = false;      // el mapa se encuadra en las zonas solo la primera vez
  let url_foto_zona = null;
  let pedido_foto_zona = 0;           // descarta una foto que llega tarde tras abrir otra zona

  // Encuadra el mapa en una lista de posiciones [lon, lat] (vienen ya en el orden de GeoJSON)
  function encuadrar(posiciones, zoom_maximo) {
    if (!mapa_alertas || !posiciones.length) return;
    const caja = posiciones.reduce((limites, posicion) => limites.extend(posicion),
      new maplibregl.LngLatBounds(posiciones[0], posiciones[0]));
    mapa_alertas.fitBounds(caja, { padding: 64, maxZoom: zoom_maximo, duration: sin_movimiento ? 0 : 600 });
  }

  function encuadrar_zonas() {
    if (zonas_encuadradas || !mapa_alertas || ruta_en_mapa || editor.abierto) return;
    const posiciones = zonas_actuales.features.flatMap((zona) => zona.geometry?.coordinates?.[0] ?? []);
    if (!posiciones.length) return;
    zonas_encuadradas = true;
    encuadrar(posiciones, 16);
  }

  function dibujar_capas() {
    if (!mapa_alertas) return;
    // Con el editor abierto un clic agrega waypoints o fija el home: no abre zonas
    capa_zonas_dibujar(mapa_alertas, zonas_actuales, { al_clic: editor.abierto ? null : abrir_zona });
    if (editor.abierto) {
      capa_waypoints_dibujar(mapa_alertas, editor.waypoints, {
        editable: !editor.esperando_home,
        invalidos: [...indices_con_error()],
        geocerca: editor.home ? { home: editor.home, radio_m: geocerca_radio_m } : null,
        al_cambiar: waypoints_cambiados_en_mapa,
      });
    } else {
      const home = ruta_en_mapa?.home;
      capa_waypoints_dibujar(mapa_alertas, ruta_en_mapa?.waypoints ?? [], {
        editable: false,
        geocerca: coordenada_valida(home) ? { home, radio_m: geocerca_radio_m } : null,
      });
    }
    contenedor_mapa.classList.toggle('mapa_fijando_home', editor.abierto && editor.esperando_home);
  }

  function iniciar_mapa() {
    if (typeof mapa_samati_listo === 'undefined') {
      resumen_mapa.textContent = 'No se pudo cargar el mapa.';
      return;
    }
    mapa_samati_listo.then(() => {
      mapa_alertas = crear_mapa('mapa_alertas', { centro: centro_mapa, zoom: 13 });
      if (!mapa_alertas) return;
      // El tablero cambia de tamaño con la ventana y con la barra lateral retraíble
      new ResizeObserver(() => mapa_alertas.resize()).observe(contenedor_mapa);
      mapa_alertas.on('click', (evento) => {
        if (!editor.abierto || !editor.esperando_home) return;
        // El editor vuelve DESPUÉS de este clic: si volviera ya, mapa_samati.js agregaría además un waypoint aquí
        editor.home = { latitude: evento.lngLat.lat, longitude: evento.lngLat.lng };
        setTimeout(terminar_fijar_home, 0);
        editor_cambiado();
      });
      dibujar_capas();
      encuadrar_zonas();
    }).catch(() => { resumen_mapa.textContent = 'No se pudo cargar el mapa.'; });
  }

  async function cargar_zonas() {
    const pedido = nuevo_pedido('zonas');
    try {
      const zonas = await pedir_api('/mapa/zonas');
      if (!pedido_vigente('zonas', pedido)) return;
      zonas_actuales = zonas?.type === 'FeatureCollection' && Array.isArray(zonas.features)
        ? zonas : { type: 'FeatureCollection', features: [] };
      const total = zonas_actuales.features.length;
      resumen_mapa.textContent = total
        ? total + (total === 1 ? ' zona en el mapa' : ' zonas en el mapa')
        : 'Sin zonas con ubicación';
      dibujar_capas();
      encuadrar_zonas();
      // La alerta abierta ya no está pendiente (la atendió alguien más): se avisa en su detalle
      if (alerta_en_detalle && !zona_de(alerta_en_detalle.alerta)) mostrar_alerta_cerrada(alerta_en_detalle.alerta, null);
    } catch (error) {
      if (pedido_vigente('zonas', pedido) && error.message !== 'sesion_invalida') resumen_mapa.textContent = error.message;
    }
  }

  function zona_de(numero) {
    return zonas_actuales.features.find((zona) => zona.properties?.alerta === numero) ?? null;
  }

  // "Ver en mapa" de una alerta pendiente: encuadra su zona y abre su detalle
  function ubicar_alerta(numero) {
    const zona = zona_de(numero);
    if (!zona) return;
    if (editor.abierto) { avisar_editor_abierto(); return; }
    encuadrar(zona.geometry?.coordinates?.[0] ?? [], 17);
    abrir_zona({ ...zona.properties });
    llevar_a_la_vista(tarjeta_mapa_alertas);
  }

  function soltar_foto_zona() {
    pedido_foto_zona += 1;
    if (url_foto_zona) URL.revokeObjectURL(url_foto_zona);
    url_foto_zona = null;
  }

  function mostrar_nota_detalle(texto, es_error = false) {
    let nota = detalle_zona.querySelector('.nota_detalle_zona');
    if (!nota) {
      nota = crear('p', 'nota_detalle_zona');
      detalle_zona.append(nota);
    }
    nota.classList.toggle('nota_detalle_zona_error', es_error);
    nota.setAttribute('role', es_error ? 'alert' : 'status');
    nota.textContent = texto;
  }

  function cerrar_zona() {
    soltar_foto_zona();
    alerta_en_detalle = null;
    detalle_zona.replaceChildren();
    detalle_zona.hidden = true;
  }

  // Tras atenderla o descartarla (estado) o si dejó de estar pendiente (estado null)
  function mostrar_alerta_cerrada(numero, estado) {
    alerta_en_detalle = null;
    detalle_zona.querySelector('.tarjeta_mision_acciones')?.remove();
    mostrar_nota_detalle(estado
      ? 'Alerta #' + numero + ' marcada como ' + estado + '. Ya no aparece en el mapa.'
      : 'La alerta #' + numero + ' ya no está pendiente.');
    // Deshacer al momento (R9A-02): la alerta recién cerrada se reabre desde el mismo detalle
    if (estado && puede_atender) {
      const reabrir = boton_reabrir(numero, () => {
        reabrir.remove();
        mostrar_nota_detalle('Alerta #' + numero + ' reabierta: vuelve a estar pendiente y en el mapa.');
      });
      detalle_zona.append(reabrir);
    }
    detalle_zona.append(crear_boton('Cerrar', 'boton_texto', cerrar_zona));
  }

  // al_clic de capa_zonas_dibujar: recibe las properties de la zona (contrato §2.1)
  function abrir_zona(zona) {
    soltar_foto_zona();
    alerta_en_detalle = zona;
    const numero = zona.alerta;
    const cabecera = crear('div', 'tarjeta_mision_fila');
    cabecera.append(crear('span', 'etiqueta_mono', 'Alerta #' + numero), crear_boton('Cerrar', 'boton_texto', cerrar_zona));
    const fila = crear('div', 'tarjeta_mision_fila');
    fila.append(crear('span', 'profundidad_alerta', centimetros(zona.profundidad_m)), insignia('pendiente'));
    const elementos = [
      cabecera,
      fila,
      crear('span', 'tarjeta_mision_detalle', (zona.machine ?? '—') + ' · misión #' + (zona.mission_number ?? '—') + ' · umbral ' + centimetros(zona.umbral_m)),
      crear('span', 'tarjeta_mision_detalle', '(' + coordenada(zona.latitude) + ', ' + coordenada(zona.longitude) + ') · radio ' + (zona.radio_m ?? '—') + ' m'),
      crear('span', 'tarjeta_mision_detalle', formatear_fecha(zona.date)),
    ];

    if (zona.tiene_foto) {
      const boton_foto = crear_boton(null, 'detalle_zona_foto', () => ver_foto(numero));
      boton_foto.setAttribute('aria-label', 'Ampliar la foto de la alerta #' + numero);
      boton_foto.append(crear('span', 'tarjeta_mision_detalle', 'Cargando foto…'));
      elementos.push(boton_foto);
      const pedido = pedido_foto_zona;
      bajar_foto(numero).then((url_foto) => {
        if (pedido !== pedido_foto_zona) { URL.revokeObjectURL(url_foto); return; }
        url_foto_zona = url_foto;
        const imagen = crear('img');
        imagen.alt = 'Foto de la ESP32-CAM al registrarse la alerta #' + numero;
        imagen.src = url_foto;
        boton_foto.replaceChildren(imagen);
      }).catch((error) => {
        if (pedido === pedido_foto_zona) boton_foto.replaceChildren(crear('span', 'tarjeta_mision_detalle', error.message));
      });
    } else {
      elementos.push(crear('span', 'tarjeta_mision_detalle', 'Sin foto de la cámara.'));
    }

    if (puede_atender) {
      const acciones = crear('div', 'tarjeta_mision_acciones');
      acciones.append(...botones_cerrar_alerta(numero));
      elementos.push(acciones);
    }
    detalle_zona.replaceChildren(...elementos);
    detalle_zona.hidden = false;
    // En escritorio el detalle flota a la derecha del mapa: la zona se corre a la izquierda para que no quede debajo
    if (!es_apilado.matches && mapa_alertas && coordenada_valida(zona)) {
      mapa_alertas.easeTo({ center: a_lng_lat(zona), offset: [-Math.round(detalle_zona.offsetWidth / 2) - 20, 0], duration: sin_movimiento ? 0 : 400 });
    }
    llevar_a_la_vista(detalle_zona, 'nearest');
  }

  // ===== Ruta dibujada (misión o ruta guardada, solo lectura) =====
  function poner_ruta(ruta, texto) {
    nuevo_pedido('ruta_mapa');          // una misión pedida antes ya no debe reemplazar esta ruta
    ruta_en_mapa = ruta;
    dibujar_capas();
    marcar_elegidas();
    nota_ruta.textContent = texto;
    chip_ruta.hidden = false;
    const validos = ruta.waypoints.filter(coordenada_valida);
    encuadrar([...(coordenada_valida(ruta.home) ? [ruta.home] : []), ...validos].map(a_lng_lat), 17);
  }

  function quitar_ruta() {
    nuevo_pedido('ruta_mapa');
    ruta_en_mapa = null;
    dibujar_capas();
    marcar_elegidas();
    chip_ruta.hidden = true;
  }

  function avisar_editor_abierto() {
    pintar_aviso_editor('Cierra el editor de rutas para ver otra ruta en el mapa.');
  }

  // Waypoints de una misión encima de las zonas. detalle: GET /missions/{number} si ya se tiene
  async function mostrar_ruta_mision(numero, { detalle = null, ir_al_mapa = false } = {}) {
    const pedido = nuevo_pedido('ruta_mapa');
    try {
      const mision = detalle ?? await pedir_api('/missions/' + numero);
      if (!pedido_vigente('ruta_mapa', pedido)) return;    // ya se pidió otra ruta: esta respuesta llegó tarde
      if (editor.abierto) { avisar_editor_abierto(); return; }
      const waypoints = Array.isArray(mision.waypoints) ? mision.waypoints : [];
      const validos = waypoints.filter(coordenada_valida).length;
      poner_ruta({ tipo: 'mision', numero, waypoints }, validos
        ? 'Misión #' + numero + ' · ' + validos + ' waypoints'
        : 'La misión #' + numero + ' no tiene waypoints guardados.');
      if (ir_al_mapa) llevar_a_la_vista(tarjeta_mapa_alertas);
    } catch (error) {
      if (pedido_vigente('ruta_mapa', pedido) && error.message !== 'sesion_invalida') { nota_ruta.textContent = error.message; chip_ruta.hidden = false; }
    }
  }

  function marcar_elegidas() {
    for (const tarjeta of lista_misiones.children) {
      tarjeta.classList.toggle('tarjeta_mision_elegida', ruta_en_mapa?.tipo === 'mision' && Number(tarjeta.dataset.numero) === ruta_en_mapa.numero);
    }
    for (const tarjeta of lista_rutas.children) {
      tarjeta.classList.toggle('tarjeta_mision_elegida', ruta_en_mapa?.tipo === 'plan' && Number(tarjeta.dataset.numero) === ruta_en_mapa.numero);
    }
  }

  // ===== Misiones =====
  async function cargar_misiones() {
    const pedido = nuevo_pedido('misiones');
    try {
      const misiones = await pedir_api('/missions?limit=50');
      if (pedido_vigente('misiones', pedido)) pintar_misiones(misiones);
    } catch (error) {
      if (pedido_vigente('misiones', pedido) && error.message !== 'sesion_invalida') { estado_misiones.hidden = false; estado_misiones.textContent = error.message; }
    }
  }

  function pintar_misiones(misiones) {
    lista_misiones.replaceChildren();
    estado_misiones.hidden = misiones.length > 0;
    estado_misiones.textContent = 'Todavía no hay misiones. Se crean al enviar una ruta desde Control del dron.';
    for (const mision of misiones) {
      const tarjeta = crear('li', 'tarjeta_mision');
      tarjeta.dataset.numero = String(mision.number);
      const fila = crear('div', 'tarjeta_mision_fila');
      fila.append(crear('span', 'tarjeta_mision_titulo', '#' + mision.number + ' · ' + (mision.tipo ?? 'sin tipo') + ' · ' + mision.machine), insignia(mision.estado));
      tarjeta.append(fila);
      const progreso = es_numero(mision.waypoint_actual) ? 'waypoint ' + (mision.waypoint_actual + 1) + ' de ' + mision.total_waypoints : mision.total_waypoints + ' waypoints';
      tarjeta.append(crear('span', 'tarjeta_mision_detalle', formatear_fecha(mision.inicio) + ' · ' + progreso + ' · ' + mision.n_alertas + ' alerta(s)'));
      if (mision.motivo) tarjeta.append(crear('span', 'tarjeta_mision_detalle', 'Motivo: ' + mision.motivo));
      const acciones = crear('div', 'tarjeta_mision_acciones');
      acciones.append(
        crear_boton('Ver lecturas', 'boton_acceso', () => ver_mision(mision)),
        crear_boton('Ver en mapa', 'boton_acceso', () => mostrar_ruta_mision(mision.number, { ir_al_mapa: true })),
      );
      tarjeta.append(acciones);
      lista_misiones.append(tarjeta);
    }
    marcar_elegidas();
  }

  function pintar_tabla(columnas, filas) {
    const encabezado = crear('tr');
    for (const columna of columnas) encabezado.append(crear('th', null, columna));
    detalle_cabecera.replaceChildren(encabezado);
    detalle_cuerpo.replaceChildren(...filas.map(({ celdas, alerta }) => {
      const fila = crear('tr', alerta ? 'fila_alerta' : null);
      for (const celda of celdas) fila.append(crear('td', null, celda));
      return fila;
    }));
  }

  // Lecturas de una misión: reemplaza la lista dentro de la sección Misiones ("Volver a misiones" la devuelve)
  // Cada clic en "Ver lecturas" es un pedido 'detalle': si llega tarde la respuesta de una misión anterior (API lenta),
  // se descarta en vez de pintar sus profundidades bajo el título de la misión nueva (R7A-14)
  async function ver_mision(mision) {
    const pedido = nuevo_pedido('detalle');
    vista_lista_misiones.hidden = true;
    detalle_mision.hidden = false;
    detalle_titulo.textContent = 'Misión #' + mision.number + ' · ' + (mision.tipo ?? '');
    detalle_meta.textContent = '';
    detalle_cabecera.replaceChildren();
    detalle_cuerpo.replaceChildren();
    detalle_nota.textContent = 'Cargando…';
    try {
      // Una misión inundada se muestra junto a su misión en seco de referencia
      if (mision.tipo === 'inundado') {
        const comparacion = await pedir_api('/missions/' + mision.number + '/comparacion');
        if (!pedido_vigente('detalle', pedido)) return;
        mostrar_ruta_mision(mision.number);
        detalle_meta.textContent = comparacion.referencia
          ? 'Comparada con la misión en seco #' + comparacion.referencia + '. La profundidad es la que calculó el dron con las correcciones del barómetro.'
          : 'Sin misión en seco de referencia: no hay con qué comparar.';
        pintar_tabla(['Wp', 'Dist. seco', 'Dist. inundado', 'Δ niveles', 'Profundidad', 'Alerta'],
          comparacion.filas.map((fila) => ({
            alerta: fila.alerta,
            celdas: [String(fila.indice + 1), metros(fila.seco?.distancia_m), metros(fila.inundado?.distancia_m),
              metros(fila.diferencia_niveles_m, 3), centimetros(fila.profundidad_m), fila.alerta ? 'Sí' : '—'],
          })));
        detalle_nota.textContent = comparacion.filas.length ? '' : 'La misión todavía no tiene lecturas.';
      } else {
        const detalle = await pedir_api('/missions/' + mision.number);
        if (!pedido_vigente('detalle', pedido)) return;
        mostrar_ruta_mision(mision.number, { detalle });
        detalle_meta.textContent = detalle.machine + ' · creada por ' + detalle.creada_por + ' · ' + formatear_fecha(detalle.inicio);
        pintar_tabla(['Wp', 'Válida', 'Dist. LiDAR', 'Altura dron', 'Nivel sup.', 'Lecturas'],
          detalle.lecturas.map((lectura) => ({
            celdas: [String(lectura.indice + 1), lectura.valida ? 'Sí' : 'No', metros(lectura.distancia_m),
              metros(lectura.altura_dron_m), metros(lectura.nivel_superficie_m, 3), String(lectura.n_lecturas ?? '—')],
          })));
        detalle_nota.textContent = detalle.lecturas.length ? '' : 'La misión todavía no tiene lecturas.';
      }
      llevar_a_la_vista(detalle_mision);
    } catch (error) {
      if (pedido_vigente('detalle', pedido) && error.message !== 'sesion_invalida') detalle_nota.textContent = error.message;
    }
  }

  function cerrar_detalle_mision() {
    nuevo_pedido('detalle');            // "Volver a misiones": una respuesta que llegue después ya no abre nada
    detalle_mision.hidden = true;
    vista_lista_misiones.hidden = false;
  }

  // ===== Rutas guardadas (GET /mission_plans) =====
  let rutas = [];

  async function cargar_rutas() {
    const pedido = nuevo_pedido('rutas');
    let respuesta;
    try {
      respuesta = await pedir_con_detalle('/mission_plans?limit=100');
    } catch (error) {
      if (!pedido_vigente('rutas', pedido) || error.message === 'sesion_invalida') return;
      estado_rutas.hidden = false;
      estado_rutas.textContent = error.estado === 403 ? 'Tu rol no permite ver rutas.' : error.message;
      return;
    }
    if (!pedido_vigente('rutas', pedido)) return;
    rutas = respuesta;
    pintar_rutas();
  }

  function pintar_rutas() {
    lista_rutas.replaceChildren();
    estado_rutas.hidden = rutas.length > 0;
    estado_rutas.textContent = 'Todavía no hay rutas guardadas.';
    guia_rutas.hidden = rutas.length > 0 || !puede_editar_rutas;
    for (const ruta of rutas) {
      const cantidad = Array.isArray(ruta.coordinates_list) ? ruta.coordinates_list.length : 0;
      const tarjeta = crear('li', 'tarjeta_mision tarjeta_ruta');
      tarjeta.dataset.numero = String(ruta.number);
      const fila = crear('div', 'tarjeta_mision_fila');
      fila.append(crear('span', 'tarjeta_mision_titulo', ruta.nombre), crear('span', 'insignia_estado', '#' + ruta.number));
      tarjeta.append(fila);
      const lejano = coordenada_valida(ruta.home) && cantidad
        ? Math.max(...ruta.coordinates_list.filter(coordenada_valida).map((punto) => distancia_m(ruta.home, punto))) : null;
      tarjeta.append(crear('span', 'tarjeta_mision_detalle', cantidad + ' waypoints'
        + (es_numero(lejano) ? ' · hasta ' + Math.round(lejano) + ' m del home' : '')));
      tarjeta.append(crear('span', 'tarjeta_mision_detalle', formatear_fecha(ruta.date) + (ruta.creado_por ? ' · ' + ruta.creado_por : '')));
      const acciones = crear('div', 'tarjeta_mision_acciones');
      acciones.append(crear_boton('Ver', 'boton_acceso', () => ver_ruta(ruta)));
      if (puede_editar_rutas) {
        acciones.append(crear_boton('Editar como nueva', 'boton_acceso', () => abrir_editor(ruta)));
        const boton_borrar = crear_boton('Borrar', 'boton_texto boton_texto_peligro');
        con_confirmacion(boton_borrar, '¿Borrar #' + ruta.number + '? Pulsa otra vez', () => borrar_ruta(ruta, boton_borrar));
        acciones.append(boton_borrar);
      }
      tarjeta.append(acciones);
      lista_rutas.append(tarjeta);
    }
    marcar_elegidas();
  }

  function ver_ruta(ruta) {
    if (editor.abierto) { avisar_editor_abierto(); return; }
    const waypoints = Array.isArray(ruta.coordinates_list) ? ruta.coordinates_list : [];
    poner_ruta({ tipo: 'plan', numero: ruta.number, nombre: ruta.nombre, waypoints, home: ruta.home },
      'Ruta «' + ruta.nombre + '» · ' + waypoints.length + ' waypoints');
    llevar_a_la_vista(tarjeta_mapa_alertas);
  }

  async function borrar_ruta(ruta, boton) {
    boton.disabled = true;
    try {
      await pedir_con_detalle('/mission_plans/' + ruta.number, { method: 'DELETE' });
      if (ruta_en_mapa?.tipo === 'plan' && ruta_en_mapa.numero === ruta.number) quitar_ruta();
      if (ruta_guardada?.number === ruta.number) ruta_guardada = null;
      mostrar_resultado(resultado_rutas, 'Ruta #' + ruta.number + ' «' + ruta.nombre + '» borrada.');
      await cargar_rutas();
    } catch (error) {
      boton.disabled = false;
      if (error.message === 'sesion_invalida') return;
      if (error.estado === 403) mostrar_resultado(resultado_rutas, 'No puedes borrar rutas: hace falta rol 4 o superior.', true);
      else if (error.estado === 404) { mostrar_resultado(resultado_rutas, 'La ruta #' + ruta.number + ' ya no existe.', true); await cargar_rutas(); }
      else mostrar_resultado(resultado_rutas, error.message, true);
    }
  }

  // ===== Editor de rutas (contrato §2.2 y §3: capa_waypoints_dibujar con editable) =====
  const editor = { abierto: false, home: null, waypoints: [], esperando_home: false, errores_cliente: [], errores_api: [], guardando: false };
  let ruta_guardada = null;            // {number, nombre, firma} de la última ruta guardada desde el editor

  function firma_editor() {
    return JSON.stringify({ home: editor.home, coordinates_list: editor.waypoints.map(punto_limpio), nombre: campo_nombre_ruta.value.trim() });
  }

  function altitud_por_defecto() {
    const valor = Number.parseFloat(campo_altitud_defecto.value);
    return Number.isFinite(valor) ? valor : null;
  }

  // Ayudas del editor que no son errores: falta el home o faltan waypoints para el mínimo
  function es_pendiente(error) {
    return (error.campo === 'cantidad' && editor.waypoints.length < min_waypoints)
      || (error.indice === null && error.campo === 'coordenada' && !editor.home);
  }

  function indices_con_error() {
    return new Set([...editor.errores_cliente, ...editor.errores_api].map((error) => error.indice).filter(Number.isInteger));
  }

  function abrir_editor(ruta = null) {
    cerrar_zona();
    quitar_ruta();
    editor.abierto = true;
    editor.home = ruta && coordenada_valida(ruta.home) ? { latitude: ruta.home.latitude, longitude: ruta.home.longitude } : null;
    editor.waypoints = ruta && Array.isArray(ruta.coordinates_list) ? ruta.coordinates_list.map(punto_limpio) : [];
    editor.errores_api = [];
    ruta_guardada = null;
    const nombre = ruta ? ruta.nombre + ' (copia)' : '';
    campo_nombre_ruta.value = nombre.length <= max_nombre_plan ? nombre : (ruta ? ruta.nombre : '');
    campo_altitud_defecto.value = String(altitud_defecto_m);
    titulo_editor.textContent = ruta ? 'Copia de la ruta #' + ruta.number : 'Nueva ruta';
    mostrar_resultado(resultado_editor, ruta ? 'Al guardar se crea una ruta nueva; la #' + ruta.number + ' no cambia.' : '');
    mostrar_resultado(resultado_rutas, '');
    vista_lista_rutas.hidden = true;
    vista_editor_ruta.hidden = false;
    tarjeta_mapa_alertas.classList.add('esta_editando');
    if (editor.home) {
      terminar_fijar_home();
      encuadrar([editor.home, ...editor.waypoints.filter(coordenada_valida)].map(a_lng_lat), 17);
    } else {
      empezar_fijar_home();
    }
    editor_cambiado();
    // En teléfono lo siguiente es tocar el mapa (home o waypoints)
    llevar_a_la_vista(tarjeta_mapa_alertas);
  }

  function cerrar_editor() {
    editor.abierto = false;
    editor.esperando_home = false;
    editor.home = null;
    editor.waypoints = [];
    editor.errores_cliente = [];
    editor.errores_api = [];
    boton_fijar_home.setAttribute('aria-pressed', 'false');
    vista_editor_ruta.hidden = true;
    vista_lista_rutas.hidden = false;
    tarjeta_mapa_alertas.classList.remove('esta_editando');
    dibujar_capas();
    pintar_aviso_editor();
  }

  function empezar_fijar_home() {
    editor.esperando_home = true;
    boton_fijar_home.setAttribute('aria-pressed', 'true');
    boton_fijar_home.textContent = 'Clic en el mapa…';
    dibujar_capas();
    pintar_aviso_editor();
  }

  function terminar_fijar_home() {
    editor.esperando_home = false;
    boton_fijar_home.setAttribute('aria-pressed', 'false');
    boton_fijar_home.textContent = editor.home ? 'Mover home' : 'Fijar home';
    dibujar_capas();
    pintar_aviso_editor();
  }

  // al_cambiar de capa_waypoints_dibujar: los puntos nuevos llegan sin altitude y toman la altitud por defecto
  function waypoints_cambiados_en_mapa(nueva_lista) {
    const altitud = altitud_por_defecto();
    editor.waypoints = nueva_lista.map((punto) => (punto.altitude === undefined && altitud !== null ? { ...punto, altitude: altitud } : punto));
    editor_cambiado();
  }

  function editor_cambiado() {
    editor.errores_api = [];
    editor.errores_cliente = validar_plan_mision(editor.home, editor.waypoints);
    dibujar_capas();
    pintar_editor();
  }

  function pintar_editor() {
    texto_home.textContent = editor.home ? coordenada(editor.home.latitude, 6) + ', ' + coordenada(editor.home.longitude, 6) : 'Sin home';
    if (!editor.esperando_home) boton_fijar_home.textContent = editor.home ? 'Mover home' : 'Fijar home';
    pintar_tabla_waypoints();
    pintar_errores();
    pintar_estado_guardar();
  }

  function pintar_tabla_waypoints() {
    const invalidos = indices_con_error();
    const motivos = new Map();
    for (const error of [...editor.errores_api, ...editor.errores_cliente]) {
      if (Number.isInteger(error.indice) && !motivos.has(error.indice)) motivos.set(error.indice, error.mensaje);
    }
    tabla_waypoints_vacia.hidden = editor.waypoints.length > 0;
    tabla_waypoints_vacia.textContent = editor.home
      ? 'Sin waypoints. Haz clic en el mapa para agregarlos.'
      : 'Primero fija el home con un clic en el mapa.';
    tabla_waypoints_cuerpo.replaceChildren(...editor.waypoints.map((punto, indice) => {
      const fila = crear('tr');
      fila.dataset.indice = String(indice);
      if (invalidos.has(indice)) {
        fila.classList.add('fila_waypoint_invalido');
        fila.title = motivos.get(indice) ?? '';
      }
      const distancia = editor.home && coordenada_valida(punto) ? Math.round(distancia_m(editor.home, punto)) + ' m' : '—';
      for (const valor of [indice + 1, coordenada(punto.latitude), coordenada(punto.longitude)]) fila.append(crear('td', null, String(valor)));
      marcar_punto_control(fila, indice);
      const celda_altitud = crear('td');
      const campo = crear('input', 'campo_entrada campo_numero campo_altitud_waypoint');
      campo.type = 'number';
      campo.min = '0.5';
      campo.max = String(altura_max_m);
      campo.step = '0.5';
      campo.autocomplete = 'off';
      campo.value = es_numero(punto.altitude) ? String(punto.altitude) : '';
      campo.setAttribute('aria-label', 'Altitud del waypoint ' + (indice + 1) + ' en metros');
      campo.addEventListener('change', () => {
        const valor = Number.parseFloat(campo.value);
        const nuevo = { latitude: punto.latitude, longitude: punto.longitude };
        if (Number.isFinite(valor)) nuevo.altitude = valor;
        editor.waypoints = editor.waypoints.map((otro, otro_indice) => (otro_indice === indice ? nuevo : otro));
        editor_cambiado();
      });
      celda_altitud.append(campo);
      fila.append(celda_altitud, crear('td', 'celda_distancia', distancia));
      const celda_quitar = crear('td');
      const boton = crear_boton('×', 'boton_quitar_waypoint', () => {
        editor.waypoints = editor.waypoints.filter((_, otro_indice) => otro_indice !== indice);
        editor_cambiado();
      });
      boton.title = 'Quitar el waypoint ' + (indice + 1);
      boton.setAttribute('aria-label', 'Quitar el waypoint ' + (indice + 1));
      celda_quitar.append(boton);
      fila.append(celda_quitar);
      return fila;
    }));
    const fuera = editor.errores_cliente.filter((error) => error.campo === 'distancia').length;
    resumen_ruta.textContent = editor.waypoints.length + ' de ' + max_waypoints + ' · '
      + (!editor.home ? 'sin home' : fuera ? fuera + ' fuera de la geocerca' : editor.waypoints.length ? 'todos dentro de la geocerca' : 'geocerca de ' + geocerca_radio_m + ' m');
    resumen_ruta.classList.toggle('esta_error', fuera > 0);
  }

  function pintar_errores() {
    const errores = [...editor.errores_api.map((error) => ({ ...error, de_api: true })), ...editor.errores_cliente.filter((error) => !es_pendiente(error))];
    lista_errores_ruta.replaceChildren(...errores.map((error) => crear('li', null, (error.de_api ? 'API: ' : '') + error.mensaje)));
  }

  // Primer motivo que impide guardar (null = se puede)
  function motivo_bloqueo() {
    if (!editor.home) return 'Fija el home: pulsa «Fijar home» y haz clic en el mapa.';
    if (editor.waypoints.length < min_waypoints) {
      return 'Agrega al menos ' + min_waypoints + ' waypoints con clics en el mapa (llevas ' + editor.waypoints.length + ').';
    }
    const errores = editor.errores_cliente.length + editor.errores_api.length;
    if (errores) return 'Corrige ' + (errores === 1 ? 'el error marcado' : 'los ' + errores + ' errores marcados') + ' en rojo para guardar.';
    if (validar_nombre_plan(campo_nombre_ruta.value).length) return 'Escribe un nombre para la ruta (1 a ' + max_nombre_plan + ' caracteres).';
    return null;
  }

  function pintar_estado_guardar() {
    const motivo = motivo_bloqueo();
    const guardada = ruta_guardada && ruta_guardada.firma === firma_editor();
    boton_guardar_ruta.disabled = Boolean(motivo) || editor.guardando || Boolean(guardada);
    motivo_guardar.textContent = motivo ?? (guardada ? 'Esta ruta ya está guardada como #' + ruta_guardada.number + '.' : 'Lista para guardar.');
    motivo_guardar.classList.toggle('esta_bloqueado', Boolean(motivo));
  }

  function pintar_aviso_editor(texto = null) {
    if (!editor.abierto && !texto) { aviso_editor.hidden = true; return; }
    aviso_editor.hidden = false;
    aviso_editor.classList.toggle('mapa_aviso_resaltado', editor.esperando_home);
    aviso_editor.textContent = texto ?? (editor.esperando_home
      ? 'Haz clic en el mapa para fijar el home (Esc cancela).'
      : 'Clic: agrega un waypoint · arrastra: lo mueve · clic derecho o mantener: lo borra.');
  }

  async function guardar_ruta() {
    if (motivo_bloqueo() || editor.guardando) { pintar_estado_guardar(); return; }
    editor.guardando = true;
    boton_guardar_ruta.classList.add('esta_cargando');
    pintar_estado_guardar();
    const cuerpo = { nombre: campo_nombre_ruta.value.trim(), home: editor.home, coordinates_list: editor.waypoints.map(punto_limpio) };
    try {
      const ruta = await pedir_con_detalle('/mission_plans', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(cuerpo),
      });
      // Guardada: el editor se cierra y la ruta queda dibujada y marcada en la lista
      ruta_guardada = { number: ruta.number, nombre: ruta.nombre, firma: firma_editor() };
      cerrar_editor();
      await cargar_rutas();
      ver_ruta(ruta);
      mostrar_resultado(resultado_rutas, 'Ruta #' + ruta.number + ' «' + ruta.nombre + '» guardada.');
    } catch (error) {
      if (error.message === 'sesion_invalida') return;
      if (error.estado === 422) {
        editor.errores_api = leer_errores_api(error.detalle);
        dibujar_capas();
        pintar_tabla_waypoints();
        pintar_errores();
        mostrar_resultado(resultado_editor, 'La API rechazó la ruta (' + editor.errores_api.length + (editor.errores_api.length === 1 ? ' error' : ' errores') + ').', true);
      } else if (error.estado === 403) {
        mostrar_resultado(resultado_editor, 'Tu rol no permite guardar rutas (hace falta rol 4 o superior).', true);
      } else {
        mostrar_resultado(resultado_editor, error.message, true);
      }
    } finally {
      editor.guardando = false;
      boton_guardar_ruta.classList.remove('esta_cargando');
      if (editor.abierto) pintar_estado_guardar();
    }
  }

  // ===== Eventos =====
  filtro_alertas.addEventListener('change', cargar_alertas);
  por_id('boton_cerrar_detalle').addEventListener('click', cerrar_detalle_mision);
  // Cerrar el diálogo descarta también una foto que siga en camino: no se vuelve a abrir sola
  por_id('boton_cerrar_foto').addEventListener('click', () => { nuevo_pedido('foto'); dialogo_foto.close(); });
  boton_quitar_ruta.addEventListener('click', quitar_ruta);

  if (puede_editar_rutas) {
    boton_nueva_ruta.addEventListener('click', () => abrir_editor());
  } else {
    boton_nueva_ruta.hidden = true;
  }
  // Cerrar con waypoints sin guardar pide un segundo clic
  boton_cerrar_editor.addEventListener('click', () => {
    const sin_guardar = editor.waypoints.length > 0 && !(ruta_guardada && ruta_guardada.firma === firma_editor());
    if (!sin_guardar || boton_cerrar_editor.classList.contains('esta_confirmando')) {
      reiniciar_cierre();
      cerrar_editor();
      return;
    }
    boton_cerrar_editor.textContent = '¿Descartar la ruta? Pulsa otra vez';
    boton_cerrar_editor.classList.add('esta_confirmando');
    temporizador_cierre = setTimeout(reiniciar_cierre, tiempo_confirmar_ms);
  });
  let temporizador_cierre = null;
  function reiniciar_cierre() {
    clearTimeout(temporizador_cierre);
    boton_cerrar_editor.textContent = 'Cerrar editor';
    boton_cerrar_editor.classList.remove('esta_confirmando');
  }
  boton_fijar_home.addEventListener('click', () => (editor.esperando_home ? terminar_fijar_home() : empezar_fijar_home()));
  document.addEventListener('keydown', (evento) => {
    if (evento.key === 'Escape' && editor.abierto && editor.esperando_home) terminar_fijar_home();
  });
  boton_altitud_todos.addEventListener('click', () => {
    const altitud = altitud_por_defecto();
    if (altitud === null || !editor.waypoints.length) return;
    editor.waypoints = editor.waypoints.map((punto) => ({ latitude: punto.latitude, longitude: punto.longitude, altitude: altitud }));
    editor_cambiado();
  });
  boton_vaciar_ruta.addEventListener('click', () => {
    editor.waypoints = [];
    editor_cambiado();
  });
  campo_nombre_ruta.addEventListener('input', pintar_estado_guardar);
  campo_nombre_ruta.addEventListener('keydown', (evento) => { if (evento.key === 'Enter') guardar_ruta(); });
  boton_guardar_ruta.addEventListener('click', guardar_ruta);
  insignia_geocerca.textContent = 'Geocerca ' + (geocerca_radio_m >= 1000 ? geocerca_radio_m / 1000 + ' km' : geocerca_radio_m + ' m')
    + ' · máx. ' + altura_max_m + ' m';
  campo_altitud_defecto.max = String(altura_max_m);
  campo_altitud_defecto.value = String(altitud_defecto_m);

  // ===== Arranque =====
  const pestana_guardada = pestanas.find((pestana) => pestana.id === leer_preferencia(clave_pestana)) ?? pestanas[0];
  elegir_pestana(pestana_guardada);
  if (pestana_guardada.id !== 'pestana_rutas') cargar_rutas();
  iniciar_mapa();
  // Primero las zonas: la lista de alertas usa sus ubicaciones para el botón "Ver en mapa"
  cargar_zonas().then(cargar_alertas);
  cargar_misiones();
  // Se actualiza solo; en una pestaña oculta no se gastan peticiones
  // Un ciclo no empieza mientras el anterior sigue esperando a la API (con la API lenta se apilaban)
  let sondeo_en_curso = false;
  setInterval(() => {
    if (document.hidden || sondeo_en_curso) return;
    sondeo_en_curso = true;
    Promise.all([cargar_zonas().then(cargar_alertas), cargar_misiones()]).finally(() => { sondeo_en_curso = false; });
  }, intervalo_actualizacion_ms);
}
