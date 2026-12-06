// Mapa en vivo y editor de misión del Control del dron (plan de mapas SAMATI, Fase 2 · D).
// Contrato: docs/mapa/contratos_mapa.md §2.2 (planes de misión), §3 (capas del mapa) y §4 (telemetría).
//
// Depende de ../../main.js (api_url, leer_token), ../sesion_panel.js (salir_del_panel, es_numero, formatear_fecha),
// ../mapa_samati.js (crear_mapa, capa_dron_actualizar, capa_dron_limpiar, capa_waypoints_dibujar, distancia_m,
// mapa_samati_listo) y de main.js de esta carpeta, que lo arranca con iniciar_mapa_vivo(contexto) y le pasa:
//   contexto.leer_estado()  -> {enlace, armado, maquina, admite_mision}   (estado de los mandos en este momento)
//   contexto.enviar_comando(accion, datos) -> bool                        (el MISMO envío que los demás comandos)
//   contexto.registrar(texto, tipo)                                       (pestaña Registro)
// y llama a lo que devuelve: telemetria(machine, datos), refrescar(), respuesta_comando(texto),
// evento_mision(mensaje), cambiar_maquina(nombre).
// Envío (contrato docs/mapa/contratos_mapa.md §7): {"tipo":"comando","action":"iniciar_mision","machine":M,
// "mision":{"plan_number":N,"tipo":"seco|inundado"}}. Nada de waypoints: la API carga el plan guardado, lo revalida,
// exige telemetría con fix de hace ≤ 5 s dentro de la geocerca y le manda al dron home, coordinates_list, geocerca_m,
// altura_max_m y mission_number. Un plan sin guardar se guarda (POST /mission_plans) al pulsar "Enviar".
// Geocerca al enviar: solo vale una posición de LA máquina elegida y reciente (tiempo_sin_posicion_ms, logica_panel.js
// posicion_vigente). Al cambiar de máquina se olvidan su posición y el home que se tomó de ella.
//
// Marcador: cada mensaje "telemetria" del /ws llama a capa_dron_actualizar (setData, sin recrear capas), así el
// marcador sigue la frecuencia de la telemetría. Rumbo: acelerometer_gyroscope.yaw_angle (el mismo dato que el
// HUD muestra como rumbo); sin él, el marcador va sin rotar.
//
// Home (decisión de D): la PRIMERA posición con fix del dron elegido pasa a ser el home, salvo que ya haya uno
// (puesto a mano o de un plan cargado). Respaldo sin fix: "Fijar con un clic en el mapa" (el siguiente clic en el
// mapa pone el home; Esc cancela). El home viaja guardado en el plan: la API valida con él la geocerca al enviar y se
// lo manda al dron (§7.3). Esta página repite la comprobación antes (sin fix reciente del dron, o con el dron fuera de
// la geocerca del home, no deja enviar) para avisar antes de que la API lo rechace.
//
// Validación: ../plan_mision.js (copia EXACTA de API/Library/mapa_bm.validar_nombre + validar_plan (mismas constantes, mismo orden y
// mismos textos). Los waypoints con error se pintan en rojo (capa_waypoints_dibujar con invalidos) y el envío
// queda bloqueado con el motivo visible. Un 422 de la API también marca sus índices en rojo.

// Constantes y validación de planes: ../plan_mision.js (compartido con misiones/)
const tipos_mision = ['seco', 'inundado'];
const tiempo_confirmacion_ms = 15000;   // la confirmación de envío caduca sola
const ventana_frecuencia_ms = 5000;     // la frecuencia del marcador se mide sobre los últimos 5 s
const tiempo_sin_posicion_ms = 5000;

function iniciar_mapa_vivo(contexto) {
  // ===== Elementos =====
  const contenedor_mapa = document.getElementById('mapa_dron');
  const estado_posicion = document.getElementById('estado_posicion');
  const dato_latitud = document.getElementById('dato_latitud');
  const dato_longitud = document.getElementById('dato_longitud');
  const dato_rumbo_mapa = document.getElementById('dato_rumbo_mapa');
  const dato_distancia_home = document.getElementById('dato_distancia_home');
  const boton_centrar_dron = document.getElementById('boton_centrar_dron');
  const boton_limpiar_rastro = document.getElementById('boton_limpiar_rastro');
  const interruptor_editor = document.getElementById('interruptor_editor_mision');
  const nota_editor_mapa = document.getElementById('nota_editor_mapa');
  const texto_home = document.getElementById('texto_home');
  const origen_home = document.getElementById('origen_home');
  const boton_home_dron = document.getElementById('boton_home_dron');
  const boton_home_mapa = document.getElementById('boton_home_mapa');
  const campo_altitud_defecto = document.getElementById('campo_altitud_defecto');
  const boton_altitud_todos = document.getElementById('boton_altitud_todos');
  const tabla_waypoints_cuerpo = document.getElementById('tabla_waypoints_cuerpo');
  const aviso_punto_control = document.getElementById('aviso_punto_control');
  if (aviso_punto_control) aviso_punto_control.textContent = texto_aviso_punto_control;   // plan_mision.js (R7A-18)
  const tabla_waypoints_vacia = document.getElementById('tabla_waypoints_vacia');
  const resumen_plan = document.getElementById('resumen_plan');
  const boton_vaciar_plan = document.getElementById('boton_vaciar_plan');
  const lista_errores_plan = document.getElementById('lista_errores_plan');
  const campo_nombre_plan = document.getElementById('campo_nombre_plan');
  const boton_guardar_plan = document.getElementById('boton_guardar_plan');
  const resultado_plan = document.getElementById('resultado_plan');
  const selector_planes = document.getElementById('selector_planes');
  const boton_cargar_plan = document.getElementById('boton_cargar_plan');
  const boton_borrar_plan = document.getElementById('boton_borrar_plan');
  const boton_actualizar_planes = document.getElementById('boton_actualizar_planes');
  const boton_enviar_mision = document.getElementById('boton_enviar_mision');
  const motivo_envio = document.getElementById('motivo_envio');
  const confirmacion_mision = document.getElementById('confirmacion_mision');
  const texto_confirmacion_mision = document.getElementById('texto_confirmacion_mision');
  const boton_confirmar_mision = document.getElementById('boton_confirmar_mision');
  const boton_cancelar_mision = document.getElementById('boton_cancelar_mision');
  const respuesta_mision = document.getElementById('respuesta_mision');

  // ===== Estado =====
  let mapa = null;
  let maquina_mapa = '';
  let posicion_dron = null;               // {latitude, longitude, heading} con fix
  let ultima_posicion_ms = 0;
  let tiempos_posicion = [];              // para medir la frecuencia real del marcador
  let centrado_inicial = false;
  let home = null;                        // {latitude, longitude}
  let origen = '';                        // 'dron' | 'mapa' | 'plan'
  let esperando_clic_home = false;
  let waypoints = [];
  let errores_cliente = [];
  let errores_api = [];                   // del último 422 (se borran al editar)
  let plan_guardado = null;               // {number, nombre, firma}
  let planes = [];
  let guardando = false;
  let temporizador_confirmacion = null;
  let envio_pendiente = null;             // {coordinates_list, tipo, maquina} mientras se confirma

  // ===== Utilidades =====
  function formatear_coordenada(valor) {
    return es_numero(valor) ? valor.toFixed(6) : '—';
  }

  function altitud_por_defecto() {
    const valor = Number.parseFloat(campo_altitud_defecto.value);
    return Number.isFinite(valor) ? valor : null;
  }

  function punto_limpio(punto) {
    const limpio = { latitude: punto.latitude, longitude: punto.longitude };
    if (punto.altitude !== undefined && punto.altitude !== null) limpio.altitude = punto.altitude;
    return limpio;
  }

  // Huella del plan (home + waypoints): si cambia, el plan ya no es el guardado
  function firma_plan() {
    return JSON.stringify({ home: home ? { latitude: home.latitude, longitude: home.longitude } : null,
                            coordinates_list: waypoints.map(punto_limpio) });
  }

  function plan_esta_guardado() {
    return Boolean(plan_guardado) && plan_guardado.firma === firma_plan();
  }

  function tipo_elegido() {
    const marcado = document.querySelector('input[name="tipo_mision"]:checked');
    return marcado && tipos_mision.includes(marcado.value) ? marcado.value : 'seco';
  }

  // fetch propio: pedir_api no devuelve el cuerpo de los errores y aquí hace falta el detail del 422
  async function pedir_mision(ruta, opciones = {}) {
    const token = token_para_pedir();      // el de esta página, no el de otra pestaña (R9A-07)
    let respuesta;
    try {
      respuesta = await fetch(api_url + ruta, {
        ...opciones,
        headers: { Authorization: 'Bearer ' + token, ...opciones.headers },
      });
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

  // ===== Mapa =====
  function dibujar_waypoints() {
    if (!mapa) return;
    const invalidos = [...new Set([...errores_cliente, ...errores_api].map((error) => error.indice).filter(Number.isInteger))];
    capa_waypoints_dibujar(mapa, waypoints, {
      editable: interruptor_editor.checked && !esperando_clic_home,
      invalidos,
      geocerca: home ? { home, radio_m: geocerca_radio_m } : null,
      al_cambiar: (nueva_lista) => {
        // Los puntos nuevos (clic en el mapa) llegan sin altitude: toman la altitud por defecto
        const altitud = altitud_por_defecto();
        waypoints = nueva_lista.map((punto) => (punto.altitude === undefined && altitud !== null ? { ...punto, altitude: altitud } : punto));
        plan_cambiado();
      },
    });
  }

  function fijar_home(punto, nuevo_origen) {
    home = { latitude: punto.latitude, longitude: punto.longitude };
    origen = nuevo_origen;
    plan_cambiado();
  }

  function terminar_clic_home() {
    esperando_clic_home = false;
    boton_home_mapa.setAttribute('aria-pressed', 'false');
    boton_home_mapa.textContent = 'Fijar en el mapa';
    dibujar_waypoints();
  }

  function crear_mapa_vivo() {
    mapa_samati_listo.then(() => {
      mapa = crear_mapa(contenedor_mapa, { centro: home || undefined, zoom: 16 });
      window.mapa_control_dron = mapa;   // para las pruebas con Playwright
      if (!mapa) {
        estado_posicion.textContent = 'Sin WebGL';
        return;
      }
      // El panel vive en una pestaña: el contenedor cambia de tamaño al mostrarla (0 px oculto)
      new ResizeObserver(() => mapa.resize()).observe(contenedor_mapa);
      mapa.on('click', (evento) => {
        if (!esperando_clic_home) return;
        // El editor vuelve DESPUÉS de este clic: si volviera ya, mapa_samati.js agregaría además un waypoint aquí
        setTimeout(terminar_clic_home, 0);
        fijar_home({ latitude: evento.lngLat.lat, longitude: evento.lngLat.lng }, 'mapa');
        contexto.registrar('Home fijado en el mapa.');
      });
      dibujar_waypoints();
      if (posicion_dron) capa_dron_actualizar(mapa, maquina_mapa, posicion_dron);
    }).catch(() => {
      estado_posicion.textContent = 'Mapa no disponible';
    });
  }

  // ===== Telemetría =====
  // Otra máquina: su rastro, su posición y el home tomado de ella no son los de la anterior
  function cambiar_maquina(nombre) {
    if (nombre === maquina_mapa) return;
    if (mapa && maquina_mapa) capa_dron_limpiar(mapa);
    maquina_mapa = nombre || '';
    posicion_dron = null;
    ultima_posicion_ms = 0;
    tiempos_posicion = [];
    if (origen === 'dron') { home = null; origen = ''; plan_cambiado(); }
    pintar_posicion('Sin GPS');
    refrescar();
  }

  function telemetria(machine, datos) {
    const { maquina } = contexto.leer_estado();
    if (machine && maquina && machine !== maquina) return;
    if (machine && machine !== maquina_mapa) cambiar_maquina(machine);
    const gps = datos && typeof datos.gps === 'object' && datos.gps ? datos.gps : {};
    const hay_fix = gps.fix !== false && es_coordenada_mision(gps.latitude, gps.longitude)
      && !(gps.latitude === 0 && gps.longitude === 0);
    if (!hay_fix) {
      posicion_dron = null;
      pintar_posicion(gps.fix === false ? 'Sin fix' : 'Sin GPS');
      return;
    }
    const giro = datos.acelerometer_gyroscope;
    const heading = giro && es_numero(giro.yaw_angle) ? ((giro.yaw_angle % 360) + 360) % 360 : undefined;
    posicion_dron = { latitude: gps.latitude, longitude: gps.longitude, heading };
    const ahora = Date.now();
    ultima_posicion_ms = ahora;
    tiempos_posicion.push(ahora);
    tiempos_posicion = tiempos_posicion.filter((tiempo) => ahora - tiempo <= ventana_frecuencia_ms);
    if (mapa) {
      capa_dron_actualizar(mapa, maquina_mapa, posicion_dron);
      if (!centrado_inicial) {
        centrado_inicial = true;
        mapa.jumpTo({ center: a_lng_lat(posicion_dron) });
      }
    }
    if (!home) {
      fijar_home(posicion_dron, 'dron');
      contexto.registrar('Home tomado de la posición del dron (' + formatear_coordenada(gps.latitude) + ', ' + formatear_coordenada(gps.longitude) + ').');
    }
    pintar_posicion(null);
    refrescar();
  }

  function frecuencia_hz() {
    if (tiempos_posicion.length < 2) return null;
    const lapso = tiempos_posicion[tiempos_posicion.length - 1] - tiempos_posicion[0];
    return lapso > 0 ? (tiempos_posicion.length - 1) * 1000 / lapso : null;
  }

  function pintar_posicion(sin_posicion) {
    const vigente = posicion_dron && Date.now() - ultima_posicion_ms <= tiempo_sin_posicion_ms;
    if (sin_posicion || !vigente) {
      estado_posicion.textContent = sin_posicion || 'Sin posición';
      estado_posicion.classList.remove('esta_en_vivo');
    } else {
      const hz = frecuencia_hz();
      estado_posicion.textContent = hz ? 'En vivo · ' + hz.toFixed(1) + ' Hz' : 'En vivo';
      estado_posicion.classList.add('esta_en_vivo');
    }
    dato_latitud.textContent = formatear_coordenada(posicion_dron?.latitude);
    dato_longitud.textContent = formatear_coordenada(posicion_dron?.longitude);
    dato_rumbo_mapa.textContent = posicion_dron && es_numero(posicion_dron.heading) ? Math.round(posicion_dron.heading) + '°' : '—';
    dato_distancia_home.textContent = posicion_dron && home ? Math.round(distancia_m(home, posicion_dron)) + ' m' : '—';
    boton_centrar_dron.disabled = !posicion_dron;
    boton_home_dron.disabled = !posicion_dron;
  }

  // ===== Plan =====
  function plan_cambiado() {
    errores_api = [];
    errores_cliente = validar_plan_mision(home, waypoints);
    cancelar_confirmacion();
    dibujar_waypoints();
    pintar_home();
    pintar_tabla();
    pintar_errores();
    refrescar();
  }

  function pintar_home() {
    if (!home) {
      texto_home.textContent = 'Sin home';
      origen_home.textContent = 'Se toma la posición del dron en cuanto tenga fix, o fíjalo con un clic en el mapa.';
      return;
    }
    texto_home.textContent = formatear_coordenada(home.latitude) + ', ' + formatear_coordenada(home.longitude);
    origen_home.textContent = { dron: 'Posición del dron.', mapa: 'Fijado en el mapa.', plan: 'Del plan cargado.' }[origen] || '';
  }

  function indices_con_error() {
    return new Set([...errores_cliente, ...errores_api].map((error) => error.indice).filter(Number.isInteger));
  }

  function pintar_tabla() {
    const invalidos = indices_con_error();
    tabla_waypoints_vacia.hidden = waypoints.length > 0;
    tabla_waypoints_cuerpo.replaceChildren(...waypoints.map((punto, indice) => {
      const fila = document.createElement('tr');
      fila.dataset.indice = String(indice);
      if (invalidos.has(indice)) fila.classList.add('fila_waypoint_invalido');
      const distancia = home && es_coordenada_mision(punto.latitude, punto.longitude) ? Math.round(distancia_m(home, punto)) + ' m' : '—';
      for (const valor of [indice + 1, formatear_coordenada(punto.latitude), formatear_coordenada(punto.longitude)]) {
        const celda = document.createElement('td');
        celda.textContent = valor;
        fila.append(celda);
      }
      marcar_punto_control(fila, indice);
      const celda_altitud = document.createElement('td');
      const campo = document.createElement('input');
      campo.type = 'number';
      campo.className = 'campo_entrada campo_numero campo_altitud_waypoint';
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
        waypoints = waypoints.map((otro, otro_indice) => (otro_indice === indice ? nuevo : otro));
        plan_cambiado();
      });
      celda_altitud.append(campo);
      fila.append(celda_altitud);
      const celda_distancia = document.createElement('td');
      celda_distancia.textContent = distancia;
      fila.append(celda_distancia);
      const celda_quitar = document.createElement('td');
      const boton = document.createElement('button');
      boton.type = 'button';
      boton.className = 'boton_quitar_waypoint';
      boton.textContent = '×';
      boton.title = 'Quitar el waypoint ' + (indice + 1);
      boton.setAttribute('aria-label', 'Quitar el waypoint ' + (indice + 1));
      boton.addEventListener('click', () => {
        waypoints = waypoints.filter((_, otro_indice) => otro_indice !== indice);
        plan_cambiado();
      });
      celda_quitar.append(boton);
      fila.append(celda_quitar);
      return fila;
    }));
    const fuera = errores_cliente.filter((error) => error.campo === 'distancia').length;
    resumen_plan.textContent = waypoints.length + ' de ' + max_waypoints + ' waypoints · '
      + (!home ? 'sin home' : fuera ? fuera + ' fuera de la geocerca' : waypoints.length ? 'todos dentro de la geocerca' : 'geocerca de ' + geocerca_radio_m + ' m alrededor del home');
  }

  function pintar_errores() {
    const errores = [...errores_api.map((error) => ({ ...error, de_api: true })), ...errores_cliente];
    lista_errores_plan.replaceChildren(...errores.map((error) => {
      const elemento = document.createElement('li');
      elemento.textContent = (error.de_api ? 'API: ' : '') + error.mensaje;
      return elemento;
    }));
  }

  // ===== Envío =====
  // Primer motivo que impide enviar (null = se puede)
  function motivo_bloqueo() {
    const { enlace, armado, maquina, admite_mision } = contexto.leer_estado();
    if (!maquina) return 'Elige una máquina.';
    if (!enlace) return 'Sin enlace con la API: espera a que se conecte el WebSocket de mandos.';
    if (errores_cliente.length) {
      return 'El plan no es válido (' + errores_cliente.length + (errores_cliente.length === 1 ? ' error' : ' errores') + '): ' + errores_cliente[0].mensaje + '.';
    }
    if (errores_api.length) return 'La API rechazó el plan: corrígelo y vuelve a guardarlo.';
    // La API solo acepta planes guardados (contrato §7): si no lo está, "Enviar" lo guarda primero, para lo que hace
    // falta un nombre válido
    if (!plan_esta_guardado() && validar_nombre_plan(campo_nombre_plan.value).length) {
      return 'Escribe un nombre para el plan: la API solo acepta planes guardados y se guarda al enviarlo.';
    }
    if (guardando) return 'Guardando el plan…';
    if (!admite_mision) return 'El dron ' + maquina + ' no admite iniciar_mision.';
    if (!armado) return 'El dron está desarmado: ármalo en la pestaña Vuelo para enviar la misión.';
    // Sin fix no se puede saber si el dron está dentro de la geocerca del plan (revisión fase 2, M3). La posición tiene
    // que ser de la máquina elegida y reciente: una de hace minutos (o de otro dron) no prueba nada (L4-05)
    if (!posicion_dron || maquina_mapa !== maquina) return 'El dron no tiene fix de GPS: espera a que reporte su posición para comprobar la geocerca.';
    if (!posicion_vigente(ultima_posicion_ms, Date.now(), tiempo_sin_posicion_ms)) {
      return 'La posición del dron tiene más de ' + Math.round(tiempo_sin_posicion_ms / 1000) + ' s: espera telemetría con fix para comprobar la geocerca.';
    }
    if (home && distancia_m(home, posicion_dron) > geocerca_radio_m) {
      return 'El dron está a ' + Math.round(distancia_m(home, posicion_dron)) + ' m del home del plan (máx. ' + geocerca_radio_m + ' m).';
    }
    return null;
  }

  function refrescar() {
    const nombre_valido = validar_nombre_plan(campo_nombre_plan.value).length === 0;
    const guardado = plan_esta_guardado();
    boton_guardar_plan.disabled = guardando || errores_cliente.length > 0 || !nombre_valido || guardado;
    boton_guardar_plan.title = errores_cliente.length ? 'Corrige el plan antes de guardarlo'
      : !nombre_valido ? 'Escribe un nombre de 1 a ' + max_nombre_plan + ' caracteres'
      : guardado ? 'Este plan ya está guardado' : '';
    const motivo = motivo_bloqueo();
    boton_enviar_mision.disabled = Boolean(motivo) || Boolean(envio_pendiente);
    motivo_envio.textContent = motivo ? motivo : envio_pendiente ? '' : 'Listo para enviar ' + waypoints.length + ' waypoints a '
      + contexto.leer_estado().maquina + (guardado ? ' (plan #' + plan_guardado.number + ').' : ' (primero se guardará el plan).');
    motivo_envio.classList.toggle('esta_bloqueado', Boolean(motivo));
    if (motivo && envio_pendiente) cancelar_confirmacion();
  }

  function cancelar_confirmacion() {
    clearTimeout(temporizador_confirmacion);
    temporizador_confirmacion = null;
    envio_pendiente = null;
    confirmacion_mision.hidden = true;
  }

  // Contrato §7: se manda SOLO {plan_number, tipo}; los waypoints, el home y la geocerca los pone la API desde el plan
  // guardado. Si el plan del editor no está guardado (o cambió), se guarda primero con POST /mission_plans
  async function pedir_confirmacion() {
    if (motivo_bloqueo()) { refrescar(); return; }
    if (!plan_esta_guardado()) {
      await guardar_plan();
      if (!plan_esta_guardado()) { refrescar(); return; }     // la API lo rechazó: el motivo ya está a la vista
      if (motivo_bloqueo()) { refrescar(); return; }
    }
    const { maquina } = contexto.leer_estado();
    const mision = cuerpo_mision_plan(plan_guardado, tipo_elegido());
    if (!mision) { refrescar(); return; }
    envio_pendiente = { mision, maquina, firma: plan_guardado.firma, cantidad: waypoints.length };
    const altitud = waypoints[0]?.altitude;
    texto_confirmacion_mision.textContent = '¿Enviar el plan #' + mision.plan_number + ' "' + plan_guardado.nombre + '" (' + mision.tipo + ', '
      + envio_pendiente.cantidad + ' waypoints) a ' + maquina + '? Con el dron armado en tierra, despega'
      + (es_numero(altitud) ? ' a ' + altitud + ' m' : '') + ' hacia el primer waypoint. Ese waypoint es el punto de control en seco: '
      + 'debe estar fuera del agua.';
    confirmacion_mision.hidden = false;
    refrescar();
    boton_confirmar_mision.focus();
    temporizador_confirmacion = setTimeout(() => { cancelar_confirmacion(); refrescar(); }, tiempo_confirmacion_ms);
  }

  function confirmar_envio() {
    const pendiente = envio_pendiente;
    cancelar_confirmacion();
    // Se revisa otra vez: algo pudo cambiar mientras se confirmaba (desarmado, enlace caído, otra máquina)
    const motivo = motivo_bloqueo();
    const plan_igual = pendiente && plan_esta_guardado() && plan_guardado.firma === pendiente.firma;
    if (!pendiente || motivo || pendiente.maquina !== contexto.leer_estado().maquina || !plan_igual) {
      mostrar_respuesta_mision(motivo || (!plan_igual ? 'El plan cambió: vuelve a enviar.' : 'La máquina cambió: vuelve a enviar.'), true);
      refrescar();
      return;
    }
    // Solo el número del plan (y el tipo): la API ignora y ya no acepta coordinates_list del panel
    const enviado = contexto.enviar_comando('iniciar_mision', { mision: pendiente.mision });
    mostrar_respuesta_mision(enviado ? 'Misión enviada; esperando la respuesta de la API…' : 'Sin enlace con la API: no se envió.', !enviado);
    refrescar();
  }

  function mostrar_respuesta_mision(texto, es_error) {
    respuesta_mision.hidden = !texto;
    respuesta_mision.textContent = texto;
    respuesta_mision.classList.toggle('esta_error', Boolean(es_error));
  }

  // Respuesta de la API (drone_ws_rt.start_mission): "Enviado a N dron(es)" o el rechazo (plan inexistente o inválido,
  // sin telemetría reciente, sin fix, fuera de la geocerca, misión demasiado grande para el dron...), explicado
  function respuesta_comando(texto) {
    const respuesta = explicar_respuesta_mision(texto);
    mostrar_respuesta_mision(respuesta.texto, !respuesta.entregada);
    if (!respuesta.entregada) contexto.registrar('Misión no enviada · ' + respuesta.texto, 'error');
  }

  // Eventos de misión del dron (rechazada, waypoint, fin, abortada...)
  // El dron devuelve mission_number (contrato §7.3): se muestra para distinguir reenvíos
  function evento_mision(mensaje) {
    const evento = typeof mensaje.evento === 'string' ? mensaje.evento : '';
    const numero = Number.isInteger(mensaje.mission_number) ? ' #' + mensaje.mission_number : '';
    if (evento === 'rechazada') {
      const motivo = typeof mensaje.motivo === 'string' ? mensaje.motivo : 'sin motivo';
      mostrar_respuesta_mision('El dron rechazó la misión' + numero + ': ' + motivo + '.', true);
      contexto.registrar('Misión' + numero + ' rechazada por el dron: ' + motivo + '.', 'error');
    } else if (evento) {
      mostrar_respuesta_mision('Dron · misión' + numero + ': ' + evento + (Number.isInteger(mensaje.indice) ? ' (waypoint ' + (mensaje.indice + 1) + ')' : '') + '.', evento === 'abortada');
    }
  }

  // ===== Planes guardados =====
  async function guardar_plan() {
    const errores = validar_nombre_plan(campo_nombre_plan.value).concat(validar_plan_mision(home, waypoints));
    if (errores.length) { plan_cambiado(); return; }
    guardando = true;
    boton_guardar_plan.classList.add('esta_cargando');
    refrescar();
    const firma = firma_plan();
    try {
      const plan = await pedir_mision('/mission_plans', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ nombre: campo_nombre_plan.value.trim(), home, coordinates_list: waypoints.map(punto_limpio) }),
      });
      plan_guardado = { number: plan.number, nombre: plan.nombre, firma };
      if (errores_api.length) {
        errores_api = [];
        dibujar_waypoints();
        pintar_tabla();
        pintar_errores();
      }
      mostrar_resultado(resultado_plan, 'Plan #' + plan.number + ' "' + plan.nombre + '" guardado.');
      contexto.registrar('Plan de misión #' + plan.number + ' guardado.');
      await cargar_planes(plan.number);
    } catch (error) {
      if (error.message === 'sesion_invalida') return;
      if (error.estado === 422) {
        errores_api = leer_errores_api(error.detalle);
        dibujar_waypoints();
        pintar_tabla();
        pintar_errores();
        mostrar_resultado(resultado_plan, 'La API rechazó el plan (' + errores_api.length + (errores_api.length === 1 ? ' error' : ' errores') + ').', true);
      } else if (error.estado === 403) {
        mostrar_resultado(resultado_plan, 'Sin permiso para guardar planes: ' + error.message + '.', true);
      } else {
        mostrar_resultado(resultado_plan, error.message, true);
      }
    } finally {
      guardando = false;
      boton_guardar_plan.classList.remove('esta_cargando');
      refrescar();
    }
  }

  function plan_elegido() {
    const numero = Number.parseInt(selector_planes.value, 10);
    return planes.find((plan) => plan.number === numero) || null;
  }

  function refrescar_selector() {
    const hay = Boolean(plan_elegido());
    boton_cargar_plan.disabled = !hay;
    boton_borrar_plan.disabled = !hay;
    if (!hay) reiniciar_borrado();
  }

  async function cargar_planes(seleccionar = null) {
    try {
      planes = await pedir_mision('/mission_plans?limit=100');
    } catch (error) {
      if (error.message === 'sesion_invalida') return;
      planes = [];
      selector_planes.replaceChildren(new Option(error.estado === 403 ? 'Sin permiso para ver planes' : 'No disponible', ''));
      mostrar_resultado(resultado_plan, 'Planes guardados: ' + error.message, true);
      refrescar_selector();
      return;
    }
    const anterior = seleccionar ?? Number.parseInt(selector_planes.value, 10);
    selector_planes.replaceChildren(new Option(planes.length ? 'Elige un plan…' : 'Sin planes guardados', ''));
    for (const plan of planes) {
      const cantidad = Array.isArray(plan.coordinates_list) ? plan.coordinates_list.length : 0;
      selector_planes.append(new Option('#' + plan.number + ' · ' + plan.nombre + ' · ' + cantidad + ' wp · ' + formatear_fecha(plan.date), String(plan.number)));
    }
    if (planes.some((plan) => plan.number === anterior)) selector_planes.value = String(anterior);
    refrescar_selector();
  }

  function cargar_plan_elegido() {
    const plan = plan_elegido();
    if (!plan || !plan.home || !Array.isArray(plan.coordinates_list)) return;
    terminar_clic_home();
    home = { latitude: plan.home.latitude, longitude: plan.home.longitude };
    origen = 'plan';
    waypoints = plan.coordinates_list.map(punto_limpio);
    campo_nombre_plan.value = plan.nombre;
    plan_guardado = { number: plan.number, nombre: plan.nombre, firma: firma_plan() };
    plan_cambiado();
    mostrar_resultado(resultado_plan, 'Plan #' + plan.number + ' cargado.');
    if (mapa && waypoints.length) {
      const puntos = [home, ...waypoints].map(a_lng_lat);
      const limites = puntos.reduce((caja, punto) => caja.extend(punto), new maplibregl.LngLatBounds(puntos[0], puntos[0]));
      mapa.fitBounds(limites, { padding: 40, duration: 0, maxZoom: 17 });
    }
  }

  // Borrar pide un segundo clic (4 s) en vez de un diálogo del navegador
  let temporizador_borrado = null;
  function reiniciar_borrado() {
    clearTimeout(temporizador_borrado);
    temporizador_borrado = null;
    boton_borrar_plan.textContent = 'Borrar';
    boton_borrar_plan.classList.remove('esta_confirmando');
  }

  async function borrar_plan_elegido() {
    const plan = plan_elegido();
    if (!plan) return;
    if (!temporizador_borrado) {
      boton_borrar_plan.textContent = '¿Borrar #' + plan.number + '? Pulsa otra vez';
      boton_borrar_plan.classList.add('esta_confirmando');
      temporizador_borrado = setTimeout(reiniciar_borrado, 4000);
      return;
    }
    reiniciar_borrado();
    try {
      await pedir_mision('/mission_plans/' + plan.number, { method: 'DELETE' });
      if (plan_guardado && plan_guardado.number === plan.number) plan_guardado = null;
      mostrar_resultado(resultado_plan, 'Plan #' + plan.number + ' borrado.');
      contexto.registrar('Plan de misión #' + plan.number + ' borrado.');
      await cargar_planes();
      refrescar();
    } catch (error) {
      if (error.message === 'sesion_invalida') return;
      if (error.estado === 403) mostrar_resultado(resultado_plan, 'No puedes borrar planes (hace falta rol 4 o superior): ' + error.message + '.', true);
      else if (error.estado === 404) { mostrar_resultado(resultado_plan, 'El plan #' + plan.number + ' ya no existe.', true); await cargar_planes(); }
      else mostrar_resultado(resultado_plan, error.message, true);
    }
  }

  // ===== Eventos =====
  boton_centrar_dron.addEventListener('click', () => {
    if (mapa && posicion_dron) mapa.easeTo({ center: a_lng_lat(posicion_dron), duration: 400 });
  });
  boton_limpiar_rastro.addEventListener('click', () => {
    if (mapa) capa_dron_limpiar(mapa);
    if (mapa && posicion_dron) capa_dron_actualizar(mapa, maquina_mapa, posicion_dron);
  });
  interruptor_editor.addEventListener('change', () => {
    nota_editor_mapa.textContent = interruptor_editor.checked
      ? 'Editor activo: clic en el mapa agrega un waypoint · arrastrar lo mueve · clic derecho o mantener 600 ms lo borra.'
      : 'Editor apagado: el mapa solo se desplaza y acerca.';
    dibujar_waypoints();
  });
  boton_home_dron.addEventListener('click', () => {
    if (!posicion_dron) return;
    terminar_clic_home();
    fijar_home(posicion_dron, 'dron');
  });
  boton_home_mapa.addEventListener('click', () => {
    if (esperando_clic_home) { terminar_clic_home(); return; }
    esperando_clic_home = true;
    boton_home_mapa.setAttribute('aria-pressed', 'true');
    boton_home_mapa.textContent = 'Haz clic en el mapa… (Esc cancela)';
    dibujar_waypoints();
  });
  document.addEventListener('keydown', (evento) => {
    if (evento.key === 'Escape' && esperando_clic_home) terminar_clic_home();
  });
  boton_altitud_todos.addEventListener('click', () => {
    const altitud = altitud_por_defecto();
    if (altitud === null || !waypoints.length) return;
    waypoints = waypoints.map((punto) => ({ latitude: punto.latitude, longitude: punto.longitude, altitude: altitud }));
    plan_cambiado();
  });
  boton_vaciar_plan.addEventListener('click', () => {
    waypoints = [];
    plan_cambiado();
  });
  campo_nombre_plan.addEventListener('input', refrescar);
  boton_guardar_plan.addEventListener('click', guardar_plan);
  selector_planes.addEventListener('change', refrescar_selector);
  boton_cargar_plan.addEventListener('click', cargar_plan_elegido);
  boton_borrar_plan.addEventListener('click', borrar_plan_elegido);
  boton_actualizar_planes.addEventListener('click', () => cargar_planes());
  boton_enviar_mision.addEventListener('click', pedir_confirmacion);
  boton_confirmar_mision.addEventListener('click', confirmar_envio);
  boton_cancelar_mision.addEventListener('click', () => { cancelar_confirmacion(); refrescar(); });
  document.querySelectorAll('input[name="tipo_mision"]').forEach((opcion) => opcion.addEventListener('change', () => { cancelar_confirmacion(); refrescar(); }));

  // ===== Arranque =====
  campo_altitud_defecto.value = String(altitud_defecto_m);
  plan_cambiado();
  pintar_posicion('Sin GPS');
  crear_mapa_vivo();
  cargar_planes();
  // La etiqueta "En vivo" caduca si deja de llegar la posición, y con ella el permiso de enviar (motivo_bloqueo)
  setInterval(() => {
    if (estado_posicion.classList.contains('esta_en_vivo')) pintar_posicion(null);
    refrescar();
  }, 1000);

  return { telemetria, refrescar, respuesta_comando, evento_mision, cambiar_maquina };
}
