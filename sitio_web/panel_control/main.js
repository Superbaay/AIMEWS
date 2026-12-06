// Panel de control. Depende de ../main.js (api_url, clave_token y el observador de .revelar),
// de sesion_panel.js (leer_sesion, salir_del_panel, mostrar_datos_sesion, pedir_api, formatear_hora, es_numero y
// preferencias), de logica_panel.js (leer_bateria, estado_anillo_carga, rol_con_telemetria, mensaje_de_maquina...)
// y de enlace_ws.js (crear_enlace_ws)
// La API expone /ws y espera el token en el primer mensaje: {"token": "..."} (main.py). /ws solo acepta los roles 4 y
// O5-1: con otro rol el Home NO abre el socket (antes el 1008 de la API lo sacaba al login a los 1,2 s)
const ws_url = `${api_url.replace(/^http/, 'ws')}/ws`;
const metros_por_segundo_a_km_h = 3.6;
const tiempo_max_sin_senal_ms = 5000;
const tiempo_max_autoprueba_ms = 30000;
const voltaje_celda_bajo = 3.5;
// La misma preferencia que el selector de Control_dron: la máquina elegida en una página es la de la otra
const clave_maquina_home = 'samati_dron_maquina';

// ===== Sesión =====
// Sin sesión (token vencido o borrado) se vuelve al login
const sesion = leer_sesion();
if (!sesion) {
  salir_del_panel();
} else {
  iniciar_panel();
}

function iniciar_panel() {
  const estado_enlace = document.getElementById('estado_enlace');
  const estado_enlace_texto = document.getElementById('estado_enlace_texto');
  const titulo_dron = document.getElementById('titulo_dron');
  const ultima_telemetria = document.getElementById('ultima_telemetria');
  const boton_autoprueba = document.getElementById('boton_autoprueba');
  const texto_boton_autoprueba = document.getElementById('texto_boton_autoprueba');
  const resumen_prueba = document.getElementById('resumen_prueba');
  const filas_prueba = document.querySelectorAll('#lista_prueba [data-componente]');
  const celdas_bateria = document.querySelectorAll('#celdas_bateria .celda_bateria');
  const anillo_carga = document.getElementById('anillo_carga');
  const selector_maquina = document.getElementById('selector_maquina_home');
  const titulo_dron_inicial = titulo_dron.textContent;
  const tiene_telemetria = rol_con_telemetria(sesion.rol);

  const textos_estado_enlace = {
    desconectado: 'Sin conexión con la API',
    conectando: 'Conectando…',
    sin_senal: 'API conectada · Dron sin señal',
    en_linea: 'Dron en línea',
    sin_permiso: 'Telemetría en vivo: requiere nivel 4',
  };
  const textos_estado_prueba = {
    pendiente: 'Pendiente',
    en_curso: 'En curso',
    correcto: 'Correcto',
    falla: 'Falla',
    sin_respuesta: 'Sin respuesta',
  };

  let ultimo_mensaje_dron_ms = 0;
  let estado_enlace_actual = '';
  let temporizador_autoprueba = null;
  // Máquina cuyos datos se pintan: con dos drones en línea, sus telemetrías ya no se mezclan
  let maquina_actual = '';
  // enlace_ws (null si el rol no tiene acceso a /ws)
  let enlace = null;

  // ===== Datos del usuario =====
  const nombre_usuario = sesion.nombre || 'Usuario';
  mostrar_datos_sesion(sesion);

  // ===== Utilidades =====
  function escribir_valor(id, valor, decimales) {
    document.getElementById(id).textContent = es_numero(valor) ? valor.toFixed(decimales) : '—';
  }

  // El panel ya no tiene tarjeta de registro: los eventos del enlace van a la consola del navegador
  function registrar_evento(texto, es_error = false) {
    const linea = `[${formatear_hora(new Date())}] ${texto}`;
    if (es_error) console.warn(linea);
    else console.info(linea);
  }

  // ===== Estado del enlace =====
  // Devuelve una clave de textos_estado_enlace: 'desconectado', 'conectando', 'sin_senal' o 'en_linea'.
  // estado_socket es socket.readyState (WebSocket.CONNECTING, OPEN, CLOSING o CLOSED) o null si no hay socket.
  // ultimo_mensaje_dron_ms es Date.now() del último mensaje del dron (0 si nunca llegó ninguno).
  function calcular_estado_enlace(estado_socket, ultimo_mensaje_dron_ms, ahora_ms) {
    if (estado_socket === WebSocket.CONNECTING) return 'conectando';
    // null (sin socket), CLOSING o CLOSED: no hay camino hasta el dron
    if (estado_socket !== WebSocket.OPEN) return 'desconectado';
    // Socket abierto: la API responde, pero el dron solo cuenta si habló hace poco.
    // El dron manda telemetría 10 veces por segundo, así que 5 s de silencio es un corte real
    const dron_reciente = ultimo_mensaje_dron_ms > 0 && ahora_ms - ultimo_mensaje_dron_ms <= tiempo_max_sin_senal_ms;
    return dron_reciente ? 'en_linea' : 'sin_senal';
  }

  function refrescar_estado_enlace() {
    const sin_permiso = !tiene_telemetria || Boolean(enlace?.sin_permiso);
    const estado = sin_permiso ? 'sin_permiso' : calcular_estado_enlace(enlace.estado, ultimo_mensaje_dron_ms, Date.now());
    if (estado === estado_enlace_actual) return;
    estado_enlace_actual = estado;
    estado_enlace.className = `estado_enlace estado_enlace_${estado}`;
    estado_enlace_texto.textContent = textos_estado_enlace[estado];
    refrescar_boton_autoprueba();
  }

  function refrescar_boton_autoprueba() {
    const autoprueba_en_curso = boton_autoprueba.classList.contains('esta_cargando');
    boton_autoprueba.disabled = autoprueba_en_curso || estado_enlace_actual !== 'en_linea' || !maquina_actual;
    boton_autoprueba.title = estado_enlace_actual === 'sin_permiso' ? 'La autoprueba requiere nivel 4.'
      : !maquina_actual ? 'Elige una máquina.' : '';
  }

  // ===== Máquinas =====
  // Lista de la API (rol 4) más las que aparezcan por el /ws. La elegida se guarda en la misma preferencia que Control_dron
  function agregar_maquina(nombre, texto = nombre) {
    if (!nombre || [...selector_maquina.options].some((opcion) => opcion.value === nombre)) return;
    selector_maquina.querySelector('option[value=""]')?.remove();
    selector_maquina.append(new Option(texto, nombre));
    selector_maquina.disabled = false;
  }

  async function cargar_maquinas() {
    try {
      const maquinas = await pedir_api('/machine_rt/search_all_machine_rt_not');
      maquinas.sort((a, b) => a.number - b.number);
      maquinas.forEach((maquina) => agregar_maquina(maquina.name, `#${String(maquina.number).padStart(2, '0')} · ${maquina.name}`));
    } catch (error) {
      if (error.message === 'sesion_invalida') return;
      registrar_evento(`Máquinas: ${error.message}`, true);
    }
    const guardada = leer_preferencia(clave_maquina_home);
    const opciones = [...selector_maquina.options].map((opcion) => opcion.value).filter(Boolean);
    if (!maquina_actual && opciones.length) elegir_maquina(opciones.includes(guardada) ? guardada : opciones[0]);
    if (!opciones.length) selector_maquina.replaceChildren(new Option('Sin máquinas', ''));
  }

  function elegir_maquina(nombre) {
    if (nombre === maquina_actual) return;
    maquina_actual = nombre;
    selector_maquina.value = nombre;
    guardar_preferencia(clave_maquina_home, nombre);
    // Lo pintado era de la máquina anterior
    ultimo_mensaje_dron_ms = 0;
    titulo_dron.textContent = titulo_dron_inicial;
    limpiar_telemetria();
    if (boton_autoprueba.classList.contains('esta_cargando')) terminar_autoprueba(estados_prueba(), 'Interrumpida al cambiar de máquina');
    filas_prueba.forEach((fila) => pintar_resultado_prueba(fila.dataset.componente, 'pendiente'));
    resumen_prueba.textContent = 'Sin ejecutar';
    registrar_evento(`Máquina del Home: ${nombre}.`);
    refrescar_estado_enlace();
    refrescar_boton_autoprueba();
  }

  selector_maquina.addEventListener('change', () => elegir_maquina(selector_maquina.value));

  // ===== WebSocket =====
  // enlace_ws.js manda el token en el primer mensaje y reconecta con espera creciente. Si la API cierra con 1008, comprueba
  // la sesión por HTTP: un token vencido vuelve al login; un rol insuficiente solo apaga la telemetría en vivo
  function crear_enlace() {
    return crear_enlace_ws({
      url: ws_url,
      // Se lee al abrir cada socket (R7A-13): otra pestaña pudo cambiar el token (cambio de contraseña o de usuario)
      token: token_de_la_pagina,
      al_conectar: refrescar_estado_enlace,
      al_abrir: () => {
        registrar_evento('Conectado a la API. Enviando sesión…');
        refrescar_estado_enlace();
      },
      al_mensaje: procesar_mensaje,
      al_mensaje_invalido: () => registrar_evento('Se recibió un mensaje con formato inválido.', true),
      al_cerrar: refrescar_estado_enlace,
      al_rechazo: () => registrar_evento('La API cerró el enlace: comprobando la sesión…', true),
      al_sin_permiso: () => {
        registrar_evento('Tu rol no tiene acceso a la telemetría en vivo (requiere nivel 4).', true);
        refrescar_estado_enlace();
      },
      al_reintento: (espera_ms) => registrar_evento(`Conexión cerrada. Reintento en ${Math.round(espera_ms / 1000)} s.`, true),
      al_sin_sesion: () => {
        registrar_evento('La sesión cambió en otra pestaña: recarga la página para volver a conectar.', true);
        refrescar_estado_enlace();
      },
      al_rechazo_persistente: () => {
        registrar_evento('La API sigue rechazando el enlace: se dejó de reintentar. Recarga la página.', true);
        refrescar_estado_enlace();
      },
    });
  }

  // La API (drone_ws_rt) reenvía el comando al dron elegido con manager.send_command y devuelve el mismo mensaje con
  // api_response. Siempre con "machine": sin él, la API manda la autoprueba a TODOS los drones (broadcast_actions)
  function enviar_comando(accion) {
    if (!enlace || !maquina_actual) return false;
    return enlace.enviar({ tipo: 'comando', action: accion, machine: maquina_actual });
  }

  // Mensajes del saludo inicial de la API: {"message": "..."} sin campo tipo
  function procesar_mensaje_api(texto) {
    if (texto === 'Unauthorized' || texto === 'Role insuficiente' || texto.startsWith('WebSocket error')) {
      enlace.marcar_rechazada(texto);
      registrar_evento(`La API rechazó el enlace: ${texto}`, true);
      return;
    }
    registrar_evento(`API: ${texto}`);
  }

  function procesar_mensaje(mensaje) {
    if (!mensaje.tipo && typeof mensaje.message === 'string') {
      procesar_mensaje_api(mensaje.message);
      return;
    }
    // Lo que manda un dron trae "machine": se ofrece en el selector y solo se pinta lo de la máquina elegida
    if (typeof mensaje.machine === 'string' && mensaje.machine && mensaje.tipo !== 'error') {
      agregar_maquina(mensaje.machine);
      if (!maquina_actual) elegir_maquina(mensaje.machine);
    }
    if (!mensaje_de_maquina(mensaje, maquina_actual)) return;
    switch (mensaje.tipo) {
      case 'estado_dron':
        ultimo_mensaje_dron_ms = Date.now();
        if (mensaje.version) titulo_dron.textContent = `Dron SAMATI ${mensaje.version}`;
        break;
      case 'telemetria':
        ultimo_mensaje_dron_ms = Date.now();
        pintar_telemetria(mensaje.datos ?? mensaje);
        break;
      case 'autoprueba':
        ultimo_mensaje_dron_ms = Date.now();
        // resultado tiene la forma de auto_test_machine: {gps: true, camera: false, ...}
        if (mensaje.resultado) pintar_autoprueba_completa(mensaje.resultado);
        else pintar_resultado_prueba(mensaje.componente, mensaje.estado);
        break;
      case 'comando': {
        const texto = mensaje.api_response?.message ?? 'sin respuesta';
        registrar_evento(`Comando ${mensaje.action}: ${texto}`, !comando_entregado(texto));
        // La autoprueba no llegó al dron: se cierra ya en vez de esperar 30 s a que se agote
        if (mensaje.action === 'iniciar_autoprueba' && !comando_entregado(texto) && boton_autoprueba.classList.contains('esta_cargando')) {
          filas_prueba.forEach((fila) => pintar_resultado_prueba(fila.dataset.componente, 'sin_respuesta', false));
          terminar_autoprueba(estados_prueba(), `No entregada: ${texto}`);
        }
        break;
      }
      case 'error':
        registrar_evento(mensaje.detalle || 'La API reportó un error.', true);
        break;
      default:
        registrar_evento(`Mensaje no reconocido: ${mensaje.tipo}`, true);
    }
    refrescar_estado_enlace();
  }

  // ===== Telemetría =====
  // Los datos tienen la forma del BaseModel sensor_data de la API (base_model_bm.py)
  // Batería: dron grande (c1..c6 y voltage) o v1m (voltaje total y número de celdas); leer_bateria entiende los dos
  function pintar_telemetria({ batery = {}, gps = {}, lidar_distance = {}, magnetometer = {}, acelerometer_gyroscope = {}, barometer = {} }) {
    ultima_telemetria.textContent = formatear_hora(new Date());
    const bateria = leer_bateria(batery);
    escribir_valor('bateria_voltaje', bateria.voltaje_total, 1);
    escribir_valor('bateria_porcentaje', bateria.carga, 0);
    pintar_anillo_carga(bateria.carga);
    escribir_valor('bateria_corriente', batery.current, 1);
    escribir_valor('bateria_temperatura', batery.temperature, 1);
    escribir_valor('imu_cabeceo', acelerometer_gyroscope.pitch_angle, 1);
    escribir_valor('imu_alabeo', acelerometer_gyroscope.roll_angle, 1);
    escribir_valor('imu_guinada', acelerometer_gyroscope.yaw_angle, 1);
    escribir_valor('imu_vel_cabeceo', acelerometer_gyroscope.pitch_velocity, 1);
    escribir_valor('imu_vel_alabeo', acelerometer_gyroscope.roll_velocity, 1);
    escribir_valor('imu_vel_guinada', acelerometer_gyroscope.yaw_velocity, 1);
    escribir_valor('barometro_presion', barometer.pressure, 1);
    escribir_valor('barometro_temperatura', barometer.temperature, 1);
    escribir_valor('barometro_altitud', barometer.altitude, 1);
    escribir_valor('magnetometro_x', magnetometer.x, 2);
    escribir_valor('magnetometro_y', magnetometer.y, 2);
    escribir_valor('magnetometro_z', magnetometer.z, 2);
    escribir_valor('telemetria_latitud', gps.latitude, 6);
    escribir_valor('telemetria_longitud', gps.longitude, 6);
    escribir_valor('telemetria_altitud', gps.altitude, 1);
    // La API manda gps.speed en m/s y el panel lo muestra en km/h
    const velocidad = typeof gps.speed === 'number' ? gps.speed * metros_por_segundo_a_km_h : null;
    escribir_valor('telemetria_velocidad', velocidad, 1);
    escribir_valor('gps_satelites', gps.satellites, 0);
    escribir_valor('gps_satelites_vista', gps.satellites_in_view, 0);
    escribir_valor('gps_hdop', gps.hdop, 1);
    document.getElementById('gps_fix').textContent = texto_fix_gps(gps);
    escribir_valor('lidar_distancia', lidar_distance.distance, 2);
    pintar_celdas(bateria.celdas);
  }

  // Anillo: --carga es un número de 0 a 100 (sin %). Rojo debajo del 20 % (.esta_baja); sin dato, vacío y atenuado (.sin_dato)
  function pintar_anillo_carga(carga) {
    const { carga: valor, clase } = estado_anillo_carga(carga);
    anillo_carga.style.setProperty('--carga', valor);
    anillo_carga.classList.toggle('esta_baja', clase === 'esta_baja');
    anillo_carga.classList.toggle('sin_dato', clase === 'sin_dato');
  }

  // Al cambiar de máquina: todo vuelve a "—" hasta que hable la nueva
  function limpiar_telemetria() {
    pintar_telemetria({});
    ultima_telemetria.textContent = '—';
    document.getElementById('gps_fix').textContent = '—';
  }

  // fix_type del GPS (NMEA GSA): 1 sin fix, 2 = 2D (sin altitud fiable), 3 = 3D
  function texto_fix_gps(gps) {
    if (typeof gps.fix !== 'boolean') return '—';
    if (!gps.fix) return 'Sin fix';
    return gps.fix_type === 3 ? '3D' : gps.fix_type === 2 ? '2D' : 'Fix';
  }

  // Celdas sueltas: solo el dron grande las manda (el v1m solo da el total; sus celdas quedan en "—")
  function pintar_celdas(voltajes) {
    celdas_bateria.forEach((celda, indice) => {
      const voltaje = voltajes[indice];
      const es_valido = es_numero(voltaje);
      const nivel = es_valido ? carga_por_celda(voltaje) / 100 : 0;
      celda.style.setProperty('--nivel', nivel);
      celda.classList.toggle('celda_bateria_baja', es_valido && voltaje < voltaje_celda_bajo);
      celda.querySelector('.celda_bateria_valor').textContent = es_valido ? voltaje.toFixed(2) : '—';
    });
  }

  // ===== Autoprueba =====
  // revisar: false cuando quien llama cierra la autoprueba por su cuenta
  function pintar_resultado_prueba(componente, estado, revisar = true) {
    const fila = document.querySelector(`#lista_prueba [data-componente="${componente}"]`);
    if (!fila || !textos_estado_prueba[estado]) return;
    const etiqueta = fila.querySelector('.estado_prueba');
    etiqueta.className = `estado_prueba estado_prueba_${estado}`;
    etiqueta.textContent = textos_estado_prueba[estado];
    etiqueta.dataset.estado = estado;
    if (estado === 'falla') registrar_evento(`Autoprueba: falla en ${fila.firstElementChild.textContent}.`, true);
    if (revisar) revisar_fin_autoprueba();
  }

  function estados_prueba() {
    return [...filas_prueba].map((fila) => fila.querySelector('.estado_prueba').dataset.estado);
  }

  // Cada data-componente del HTML coincide con un campo bool de auto_test_machine
  function pintar_autoprueba_completa(resultado) {
    filas_prueba.forEach((fila) => {
      const valor = resultado[fila.dataset.componente];
      if (typeof valor === 'boolean') pintar_resultado_prueba(fila.dataset.componente, valor ? 'correcto' : 'falla');
    });
  }

  function establecer_autoprueba_en_curso(en_curso) {
    boton_autoprueba.classList.toggle('esta_cargando', en_curso);
    texto_boton_autoprueba.textContent = en_curso ? 'Probando…' : 'Iniciar autoprueba';
    refrescar_estado_enlace();
    refrescar_boton_autoprueba();
  }

  function revisar_fin_autoprueba() {
    if (!boton_autoprueba.classList.contains('esta_cargando')) return;
    const estados = estados_prueba();
    if (estados.includes('en_curso')) return;
    terminar_autoprueba(estados);
  }

  function terminar_autoprueba(estados, aviso = '') {
    clearTimeout(temporizador_autoprueba);
    const correctos = estados.filter((estado) => estado === 'correcto').length;
    resumen_prueba.textContent = aviso || `${correctos}/${estados.length} correctos · ${formatear_hora(new Date())}`;
    registrar_evento(`Autoprueba terminada: ${correctos} de ${estados.length} componentes correctos.`, correctos < estados.length);
    establecer_autoprueba_en_curso(false);
  }

  boton_autoprueba.addEventListener('click', () => {
    if (!enviar_comando('iniciar_autoprueba')) return;
    filas_prueba.forEach((fila) => pintar_resultado_prueba(fila.dataset.componente, 'en_curso'));
    resumen_prueba.textContent = 'En curso';
    registrar_evento('Autoprueba solicitada al dron.');
    establecer_autoprueba_en_curso(true);
    temporizador_autoprueba = setTimeout(() => {
      filas_prueba.forEach((fila) => {
        if (fila.querySelector('.estado_prueba').dataset.estado === 'en_curso') {
          pintar_resultado_prueba(fila.dataset.componente, 'sin_respuesta');
        }
      });
    }, tiempo_max_autoprueba_ms);
  });

  // ===== Arranque =====
  registrar_evento(`Sesión iniciada como ${nombre_usuario}.`);
  pintar_anillo_carga(null);
  if (!tiene_telemetria) {
    // Rol 1-3: el Home queda como vista estática; sin socket no hay expulsión ni reintentos
    selector_maquina.disabled = true;
    selector_maquina.replaceChildren(new Option('Requiere nivel 4', ''));
    refrescar_estado_enlace();
    return;
  }
  enlace = crear_enlace();
  cargar_maquinas();
  enlace.conectar();
  setInterval(refrescar_estado_enlace, 1000);
}
