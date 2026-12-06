// Control del dron. Depende de ../../main.js (api_url, clave_token y el observador de .revelar),
// de ../sesion_panel.js (leer_sesion, salir_del_panel, mostrar_datos_sesion, pedir_api, formatear_hora, es_numero,
// leer_preferencia y guardar_preferencia), de ../logica_panel.js (leer_bateria, comando_entregado, rechazo_reintentable,
// es_aviso_desconexion, motivo_no_cambiar_maquina) y de ../enlace_ws.js (crear_enlace_ws).
// Pestaña Mapa (marcador en vivo y plan de misión): mapa_vivo.js, que se arranca con iniciar_mapa_vivo() al final
// de iniciar_control() y recibe la telemetría, la respuesta a iniciar_mision y los eventos "mision" de esta página.
//
// Usa dos WebSockets independientes, así un corte del vídeo no tumba los mandos ni al revés:
//   /camera_rt/ws/view (camera_rt.py): frames JPEG binarios y ajustes de la ESP32-CAM.
//       Primer mensaje {"token", "machine"}; comandos {"set": nombre, "value": n} y {"flash": 0..255}.
//   /ws (main.py): mandos, movimiento y PID con el mismo formato que el Home del panel:
//       {"tipo": "comando", "action": "armar"}                         acciones puntuales
//       {"tipo": "control", "action": "movimiento", "ejes": {...}}      palancas a 10 Hz, valores de -1 a 1
//       {"tipo": "comando", "action": "pid", "pid": {alabeo: {kp, ki, kd}, ...}}
//   Los mensajes llevan "machine" con la máquina elegida; la API (drone_ws_rt) los reenvía a ese dron con
//   manager.send_command y devuelve cada uno con api_response; el dron responde con
//   "telemetria", "estado_dron" ({armado, modo}) y "pid" ({pid: {...}}).
//
// Dron v1 mejorado (v1m_01, enbedded/Dron/PROTOCOLO.md). Todo lo nuevo se activa solo si el dron lo manda,
// así el dron grande y el simulador se ven igual que antes:
//   estado_dron trae además "estado" (DESARMADO|ARMADO|FAILSAFE|ERROR), "motivo" y modo "vuelo"|"banco"
//       -> el selector de modo muestra Vuelo/Banco y aparece la pestaña Banco en modo banco.
//   telemetria.datos.vuelo {estado, motores_us, failsafe, ms_sin_control, ...}, batery {voltaje, celdas} y
//       telemetria.comparacion {kalman, complementario} -> tarjeta "Estado del vuelo" y comparación del Banco.
//   pid trae "guardado" y "error"; sus ejes (alabeo, cabeceo, guinada, nivel_alabeo, nivel_cabeceo) mandan.
//   empuje {us, gramos, valida, comun_g, guardado, error} -> tabla de empuje del Banco.
//   Comandos de banco: probar_motor {motor, us}, calibrar_esc {paso}, empuje_guardar {tabla_empuje}, empuje_leer.
// Seguridad: el PARO se dispara al primer toque (o con la barra espaciadora) y, con el dron armado, las palancas
// se mandan a 10 Hz SIEMPRE, aunque estén en 0: el dron v1m entra en failsafe si dejan de llegar (PROTOCOLO §3).
const ws_base_url = api_url.replace(/^http/, 'ws');
const ws_api_url = `${ws_base_url}/ws`;
const ws_camara_url = `${ws_base_url}/camera_rt/ws/view`;
const roles_con_acceso = ['4', 'O5-1'];
const clave_maquina = 'samati_dron_maquina';
const clave_pid = 'samati_dron_pid';
const periodo_movimiento_ms = 100;
const tiempo_max_sin_video_ms = 3000;
const tiempo_max_sin_senal_ms = 5000;
const maximo_registro = 80;
const metros_por_segundo_a_km_h = 3.6;
const pixeles_por_grado_cabeceo = 2.4;
// PARO y desarmado: solo se dan por hechos cuando la API (y el v1m con su estado) los confirma
const tiempo_respuesta_api_ms = 1500;    // sin respuesta de la API en este tiempo: aviso visible y reintento
const tiempo_estado_dron_ms = 3000;      // v1m: tras "Enviado a", su estado_dron debe dejar de decir ARMADO
const reintentos_comando_critico = 3;
const tiempo_confirmar_mando_ms = 3000;  // Armar y Despegar piden un segundo clic antes de que pase este tiempo

// Ejes del dron grande y del simulador; si el dron responde "pid" con otros ejes, mandan los del dron
const ejes_pid_clasicos = ['alabeo', 'cabeceo', 'guinada', 'altitud'];
const ganancias_pid = ['kp', 'ki', 'kd'];
const nombres_ejes_pid = {
  alabeo: 'Alabeo', cabeceo: 'Cabeceo', guinada: 'Guiñada', altitud: 'Altitud',
  nivel_alabeo: 'Nivel alabeo', nivel_cabeceo: 'Nivel cabeceo',
};
// Lista blanca de ejes (R9A-09, la misma que pid_axes de la API): cualquier otra clave del dron se ignora
const ejes_pid_validos = new Set(Object.keys(nombres_ejes_pid));
function eje_pid_conocido(eje) {
  return typeof eje === 'string' && ejes_pid_validos.has(eje);
}
// Topes que acepta el firmware v1m (contratos.h: PID_KP_MAX, PID_KI_MAX, PID_KD_MAX, PID_NIVEL_KP_MAX). Si una
// ganancia se pasa, el dron rechaza el comando completo; el panel limita antes para que eso no pase.
// Los ejes "nivel_*" son el lazo de ángulo: solo usan kp (ki y kd deben ser 0)
const limites_pid_dron = {
  alabeo: { kp: 5, ki: 5, kd: 0.5 },
  cabeceo: { kp: 5, ki: 5, kd: 0.5 },
  guinada: { kp: 5, ki: 5, kd: 0.5 },
  nivel_alabeo: { kp: 15, ki: 0, kd: 0 },
  nivel_cabeceo: { kp: 15, ki: 0, kd: 0 },
};
// PID_DEFECTO de contratos.h: lo que usa "Restablecer eje" con los ejes del dron v1m
const valores_pid_dron_base = {
  alabeo: { kp: 0.002, ki: 0, kd: 0 },
  cabeceo: { kp: 0.002, ki: 0, kd: 0 },
  guinada: { kp: 0.003, ki: 0, kd: 0 },
  nivel_alabeo: { kp: 3, ki: 0, kd: 0 },
  nivel_cabeceo: { kp: 3, ki: 0, kd: 0 },
};
// Las ganancias del lazo interno del v1m son del orden de 0.002: con 3 decimales se perderían
const decimales_pid = 4;
// Punto de partida para ajustar, no los valores del dron: "Leer del dron" trae los reales
const valores_pid_base = {
  alabeo: { kp: 1.2, ki: 0.02, kd: 0.35 },
  cabeceo: { kp: 1.2, ki: 0.02, kd: 0.35 },
  guinada: { kp: 2.0, ki: 0.05, kd: 0 },
  altitud: { kp: 1.5, ki: 0.1, kd: 0.4 },
};
const nombres_modo = { estabilizado: 'Estabilizado', altitud: 'Altitud', posicion: 'Posición', vuelo: 'Vuelo', banco: 'Banco' };
const modos_v1m = ['vuelo', 'banco'];
const nombres_estado_vuelo = { DESARMADO: 'Desarmado', ARMADO: 'Armado', FAILSAFE: 'Failsafe', ERROR: 'Error' };
// ===== Banco (contratos.h y PROTOCOLO.md §3) =====
const us_motor_parado = 1000;
const us_motor_maximo = 2000;
const us_prueba_tope = 1500;            // BANCO_MOTOR_US_MAX: sin hélices nunca más de la mitad
const periodo_prueba_motor_ms = 1000;   // el dron apaga el motor a los 3 s si no se repite (BANCO_MOTOR_TIMEOUT_MS)
const empuje_us = [1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800];    // EMPUJE_US_TABLA
const empuje_maximo_g = 5000;           // lo mismo que valida la API (drone_ws_rt.max_thrust_g)
const numero_motores = 4;
const clave_empuje = 'samati_dron_empuje';
const textos_accion = {
  armar: 'Armar motores',
  desarmar: 'Desarmar motores',
  despegar: 'Despegar',
  aterrizar: 'Aterrizar',
  mantener_posicion: 'Mantener posición',
  regresar_casa: 'Regresar a casa',
  paro_emergencia: 'Paro de emergencia',
  modo: 'Modo de vuelo',
  pid: 'PID',
  pid_leer: 'Solicitud de PID',
  probar_motor: 'Probar motor',
  calibrar_esc: 'Calibración de ESC',
  empuje_guardar: 'Guardar tabla de empuje',
  empuje_leer: 'Leer tabla de empuje',
  iniciar_autoprueba: 'Autoprueba',
  iniciar_mision: 'Iniciar misión',
};

// ===== Pestañas del panel: Vuelo · Banco · PID · Registro =====
// Son solo de interfaz: se conectan siempre, aunque no haya sesión o falle algo en iniciar_control().
// Banco está oculta salvo en modo banco: las flechas y la preferencia guardada la saltan mientras lo esté.
// iniciar_control() la usa para volver a Vuelo cuando el dron sale del modo banco.
let mostrar_pestana_control = () => {};
function iniciar_pestanas_control() {
  const pestanas = [...document.querySelectorAll('.pestana_control')];

  function mostrar_pestana(pestana) {
    if (!pestana || pestana.hidden) return;
    for (const otra of pestanas) {
      const activa = otra === pestana;
      otra.setAttribute('aria-selected', String(activa));
      otra.tabIndex = activa ? 0 : -1;
      document.getElementById(otra.getAttribute('aria-controls')).hidden = !activa;
    }
    if (pestana.id === 'pestana_registro') document.getElementById('aviso_registro').hidden = true;
    guardar_preferencia('pestana_control', pestana.id);
  }

  pestanas.forEach((pestana) => {
    pestana.addEventListener('click', () => mostrar_pestana(pestana));
    // Flechas izquierda y derecha entre pestañas visibles; stopPropagation evita que muevan el dron
    pestana.addEventListener('keydown', (evento) => {
      if (evento.key !== 'ArrowRight' && evento.key !== 'ArrowLeft') return;
      evento.preventDefault();
      evento.stopPropagation();
      const visibles = pestanas.filter((candidata) => !candidata.hidden);
      const indice = visibles.indexOf(pestana);
      const siguiente = visibles[(indice + (evento.key === 'ArrowRight' ? 1 : -1) + visibles.length) % visibles.length];
      mostrar_pestana(siguiente);
      siguiente.focus();
    });
  });
  mostrar_pestana_control = (id) => mostrar_pestana(document.getElementById(id));

  // Vuelve a la última pestaña usada
  const guardada = pestanas.find((pestana) => pestana.id === leer_preferencia('pestana_control'));
  if (guardada) mostrar_pestana(guardada);
}
iniciar_pestanas_control();

// ===== Pruebas del Banco: Motor · ESC · Empuje · Filtro =====
// En escritorio se ve una prueba a la vez (styless.css esconde las demás: .grupo_banco sin .esta_activo); en teléfono y
// en ventanas bajas el selector no se muestra y se ven todas. Solo cambia lo que se ve: no manda nada al dron.
function iniciar_grupos_banco() {
  const panel_banco = document.getElementById('panel_banco');
  const pestanas = [...document.querySelectorAll('.pestana_grupo_banco')];
  function mostrar_grupo(pestana) {
    for (const otra of pestanas) {
      const activa = otra === pestana;
      otra.classList.toggle('pestana_grupo_banco_activa', activa);
      otra.setAttribute('aria-selected', String(activa));
      otra.tabIndex = activa ? 0 : -1;
    }
    panel_banco.dataset.grupo = pestana.getAttribute('aria-controls');
    for (const otra of pestanas) document.getElementById(otra.getAttribute('aria-controls')).classList.toggle('esta_activo', otra === pestana);
  }
  pestanas.forEach((pestana, indice) => {
    pestana.addEventListener('click', () => mostrar_grupo(pestana));
    pestana.addEventListener('keydown', (evento) => {
      if (evento.key !== 'ArrowRight' && evento.key !== 'ArrowLeft') return;
      evento.preventDefault();
      const siguiente = pestanas[(indice + (evento.key === 'ArrowRight' ? 1 : pestanas.length - 1)) % pestanas.length];
      mostrar_grupo(siguiente);
      siguiente.focus();
    });
  });
  if (pestanas.length) mostrar_grupo(pestanas[0]);
}
iniciar_grupos_banco();

// Sin sesión (token vencido o borrado) se vuelve al login: antes la página quedaba en "—" sin decir por qué
const sesion = leer_sesion();
if (!sesion) {
  salir_del_panel();
} else {
  iniciar_control();
}

function iniciar_control() {
  // ===== Elementos =====
  const aviso_permisos = document.getElementById('aviso_permisos');
  const cuadricula_control = document.getElementById('cuadricula_control');
  const estado_enlace = document.getElementById('estado_enlace');
  const estado_enlace_texto = document.getElementById('estado_enlace_texto');
  const selector_maquina = document.getElementById('selector_maquina');
  // Vídeo
  const estado_camara = document.getElementById('estado_camara');
  const estado_camara_texto = document.getElementById('estado_camara_texto');
  const marco_video = document.getElementById('marco_video');
  const imagen_video = document.getElementById('imagen_video');
  const video_espera = document.getElementById('video_espera');
  const video_espera_texto = document.getElementById('video_espera_texto');
  const hud_en_vivo = document.getElementById('hud_en_vivo');
  const hud_estadisticas = document.getElementById('hud_estadisticas');
  const hud_horizonte = document.getElementById('hud_horizonte');
  const hud_armado = document.getElementById('hud_armado');
  const hud_modo = document.getElementById('hud_modo');
  const texto_resolucion = document.getElementById('texto_resolucion');
  const boton_captura = document.getElementById('boton_captura');
  const boton_hud = document.getElementById('boton_hud');
  const boton_pantalla_completa = document.getElementById('boton_pantalla_completa');
  const texto_pantalla_completa = document.getElementById('texto_pantalla_completa');
  const boton_salir_pantalla = document.getElementById('boton_salir_pantalla');
  const control_flash = document.getElementById('control_flash');
  const controles_ajuste = document.querySelectorAll('[data-ajuste]');
  // Mandos
  const insignia_armado = document.getElementById('insignia_armado');
  const boton_armar = document.getElementById('boton_armar');
  const texto_boton_armar = document.getElementById('texto_boton_armar');
  const botones_mando = document.querySelectorAll('.boton_mando');
  const selector_modo = document.getElementById('selector_modo');
  const segmentos_modo = selector_modo.querySelectorAll('[data-familia_modo]');
  // El PARO de la pestaña Vuelo y su copia dentro del vídeo (la única visible en pantalla completa).
  // En las demás pestañas no hay botón: la barra espaciadora lo dispara desde cualquiera (sección PARO)
  const botones_paro = document.querySelectorAll('[data-paro]');
  // Estado del vuelo (dron v1m)
  const tarjeta_estado_vuelo = document.getElementById('tarjeta_estado_vuelo');
  const insignia_estado_vuelo = document.getElementById('insignia_estado_vuelo');
  const texto_motivo = document.getElementById('texto_motivo');
  const dato_failsafe = document.getElementById('dato_failsafe');
  const dato_sin_control = document.getElementById('dato_sin_control');
  const dato_geocerca = document.getElementById('dato_geocerca');
  const dato_voltaje = document.getElementById('dato_voltaje');
  const dato_celda = document.getElementById('dato_celda');
  // Banco
  const pestana_banco = document.getElementById('pestana_banco');
  const rango_us_prueba = document.getElementById('rango_us_prueba');
  const valor_us_prueba = document.getElementById('valor_us_prueba');
  const boton_probar_motor = document.getElementById('boton_probar_motor');
  const confirmar_sin_helices = document.getElementById('confirmar_sin_helices');
  const confirmar_sin_helices_motor = document.getElementById('confirmar_sin_helices_motor');
  // Aviso persistente de los mandos (PARO o desarmado no entregados, dron desconectado armado, cambio de máquina bloqueado)
  const aviso_mandos = document.getElementById('aviso_mandos');
  const aviso_mandos_texto = document.getElementById('aviso_mandos_texto');
  const boton_cerrar_aviso_mandos = document.getElementById('boton_cerrar_aviso_mandos');
  const estado_calibracion = document.getElementById('estado_calibracion');
  const boton_calibrar_max = document.getElementById('boton_calibrar_max');
  const boton_calibrar_min = document.getElementById('boton_calibrar_min');
  const boton_calibrar_fin = document.getElementById('boton_calibrar_fin');
  const boton_cancelar_calibracion = document.getElementById('boton_cancelar_calibracion');
  const pasos_calibracion = {
    max: document.getElementById('paso_calibracion_max'),
    min: document.getElementById('paso_calibracion_min'),
    fin: document.getElementById('paso_calibracion_fin'),
  };
  const tabla_empuje_cuerpo = document.getElementById('tabla_empuje_cuerpo');
  const estado_empuje = document.getElementById('estado_empuje');
  const respuesta_empuje = document.getElementById('respuesta_empuje');
  const boton_guardar_empuje = document.getElementById('boton_guardar_empuje');
  const boton_leer_empuje = document.getElementById('boton_leer_empuje');
  // Movimiento
  const palancas = document.querySelectorAll('.palanca');
  const control_teclado = document.getElementById('control_teclado');
  const control_limite = document.getElementById('control_limite');
  const valor_limite = document.getElementById('valor_limite');
  const teclas_guia = document.querySelectorAll('.guia_teclas kbd');
  // PID
  const estado_pid = document.getElementById('estado_pid');
  // let: si el dron responde con otros ejes, las pestañas se vuelven a construir (construir_pestanas_pid)
  let pestanas_pid = document.querySelectorAll('.pestana_pid');
  const boton_enviar_pid = document.getElementById('boton_enviar_pid');
  const boton_leer_pid = document.getElementById('boton_leer_pid');
  const boton_restablecer_pid = document.getElementById('boton_restablecer_pid');
  const tabla_pid_cuerpo = document.getElementById('tabla_pid_cuerpo');
  const pestanas_pid_contenedor = document.querySelector('.pestanas_pid');
  const respuesta_pid = document.getElementById('respuesta_pid');
  // Registro
  const lista_registro = document.getElementById('lista_registro');
  const boton_limpiar_registro = document.getElementById('boton_limpiar_registro');
  // Punto de aviso de la pestaña Registro (las pestañas se manejan en iniciar_pestanas_control)
  const pestana_registro = document.getElementById('pestana_registro');
  const aviso_registro = document.getElementById('aviso_registro');

  mostrar_datos_sesion(sesion);

  if (!roles_con_acceso.includes(sesion.rol)) {
    aviso_permisos.hidden = false;
    cuadricula_control.hidden = true;
    selector_maquina.disabled = true;
    return;
  }

  // Mapa en vivo y plan de misión (mapa_vivo.js); se crea en el arranque, al final de esta función
  let mapa_vivo = null;

  // El mapa nunca debe tumbar los mandos: un error suyo solo se anota en la consola
  function llamar_mapa(metodo, ...argumentos) {
    if (!mapa_vivo) return;
    try {
      mapa_vivo[metodo](...argumentos);
    } catch (error) {
      console.error('mapa_vivo:', error);
    }
  }

  // ===== Utilidades =====
  function limitar(valor, minimo, maximo) {
    return Math.min(maximo, Math.max(minimo, valor));
  }

  function escribir_numero(id, valor, decimales) {
    document.getElementById(id).textContent = es_numero(valor) ? valor.toFixed(decimales) : '—';
  }

  // tipo: 'info', 'envio' o 'error'
  function registrar(texto, tipo = 'info') {
    lista_registro.querySelector('.registro_vacio')?.remove();
    const fila = document.createElement('li');
    fila.className = `registro_${tipo}`;
    const hora = document.createElement('time');
    hora.textContent = formatear_hora(new Date());
    const mensaje = document.createElement('span');
    mensaje.textContent = texto;
    fila.append(hora, mensaje);
    lista_registro.prepend(fila);
    while (lista_registro.children.length > maximo_registro) lista_registro.lastElementChild.remove();
    // Un error con el registro oculto enciende el punto de la pestaña
    if (tipo === 'error' && pestana_registro.getAttribute('aria-selected') !== 'true') aviso_registro.hidden = false;
  }

  function vaciar_registro() {
    const vacio = document.createElement('li');
    vacio.className = 'registro_vacio';
    vacio.textContent = 'Sin eventos todavía.';
    lista_registro.replaceChildren(vacio);
  }

  // Los deslizadores pintan su parte llena con --relleno
  function pintar_relleno(deslizador) {
    const minimo = Number(deslizador.min);
    const maximo = Number(deslizador.max);
    const nivel = (Number(deslizador.value) - minimo) / (maximo - minimo);
    deslizador.style.setProperty('--relleno', `${limitar(nivel, 0, 1) * 100}%`);
  }

  // ===== Aviso de los mandos =====
  // Fuera del registro (que puede estar oculto): lo que el operador NO puede pasar por alto. Se queda hasta que se cierra
  // o hasta que la situación se resuelve (ocultar_aviso_mandos con la misma clave)
  let clave_aviso_mandos = '';
  function mostrar_aviso_mandos(texto, clave = 'general') {
    clave_aviso_mandos = clave;
    aviso_mandos_texto.textContent = texto;
    aviso_mandos.hidden = false;
  }
  function ocultar_aviso_mandos(clave = null) {
    if (clave && clave !== clave_aviso_mandos) return;
    clave_aviso_mandos = '';
    aviso_mandos.hidden = true;
  }
  boton_cerrar_aviso_mandos.addEventListener('click', () => ocultar_aviso_mandos());

  // ===== Máquinas =====
  let maquina_actual = '';
  let sin_maquinas = true;            // el selector queda deshabilitado mientras no haya máquinas que elegir

  async function cargar_maquinas() {
    try {
      const maquinas = await pedir_api('/machine_rt/search_all_machine_rt_not');
      maquinas.sort((a, b) => a.number - b.number);
      selector_maquina.replaceChildren();
      sin_maquinas = maquinas.length === 0;
      if (maquinas.length === 0) {
        selector_maquina.append(new Option('Sin máquinas registradas', ''));
        selector_maquina.disabled = true;
        cambiar_estado_camara('sin_maquina', 'No hay máquinas registradas en la API.');
        return;
      }
      maquinas.forEach((maquina) => {
        const numero = `#${String(maquina.number).padStart(2, '0')}`;
        selector_maquina.append(new Option(`${numero} · ${maquina.name}`, maquina.name));
      });
      const guardada = leer_preferencia(clave_maquina);
      const inicial = maquinas.some((maquina) => maquina.name === guardada) ? guardada : maquinas[0].name;
      selector_maquina.value = inicial;
      seleccionar_maquina(inicial);
    } catch (error) {
      if (error.message === 'sesion_invalida') return;
      sin_maquinas = true;
      selector_maquina.disabled = true;
      selector_maquina.replaceChildren(new Option('No disponible', ''));
      cambiar_estado_camara('error', error.message);
      registrar(`Máquinas: ${error.message}`, 'error');
    }
  }

  function seleccionar_maquina(nombre) {
    const anterior = maquina_actual;
    maquina_actual = nombre;
    guardar_preferencia(clave_maquina, nombre);
    registrar(`Máquina seleccionada: ${nombre}.`);
    conectar_camara();
    // El mapa olvida la posición (y el home tomado del dron) de la máquina anterior: la geocerca no debe usarlos
    llamar_mapa('cambiar_maquina', nombre);
    if (anterior !== nombre) aplicar_estado_maquina(anterior);
  }

  // Con el dron armado, calibrando o con un motor girando NO se cambia de máquina: el dron anterior se quedaría sin
  // palancas y el PARO saldría hacia la máquina nueva. refrescar_mandos deshabilita el selector; esto cubre el resto
  selector_maquina.addEventListener('change', () => {
    const motivo = motivo_no_cambiar_maquina({ armado, calibrando: paso_calibracion !== null, probando_motor: prueba_motor !== null });
    if (motivo && selector_maquina.value !== maquina_actual) {
      selector_maquina.value = maquina_actual;
      registrar(motivo, 'error');
      mostrar_aviso_mandos(motivo, 'maquina');
      return;
    }
    seleccionar_maquina(selector_maquina.value);
  });

  // ===== Cámara =====
  const textos_estado_camara = {
    sin_maquina: 'Sin máquina',
    conectando: 'Conectando',
    sin_senal: 'Sin señal',
    en_vivo: 'En vivo',
    error: 'Error',
  };
  let socket_camara = null;
  let intentos_camara = 0;
  let temporizador_camara = null;
  let estado_camara_actual = '';
  let ultimo_frame_ms = 0;
  let ultimo_frame_blob = null;
  let url_frame_actual = null;
  let frame_pendiente = null;
  let decodificando = false;
  let motivo_rechazo = '';

  function cambiar_estado_camara(estado, texto_espera = null) {
    if (estado !== estado_camara_actual) {
      estado_camara_actual = estado;
      estado_camara.className = `estado_camara estado_camara_${estado}`;
      estado_camara_texto.textContent = textos_estado_camara[estado];
      hud_en_vivo.textContent = estado === 'en_vivo' ? 'En vivo' : textos_estado_camara[estado];
      hud_en_vivo.classList.toggle('esta_en_vivo', estado === 'en_vivo');
    }
    const en_vivo = estado === 'en_vivo';
    video_espera.hidden = en_vivo;
    imagen_video.hidden = !en_vivo && !ultimo_frame_blob;
    boton_captura.disabled = !ultimo_frame_blob;
    if (texto_espera) video_espera_texto.textContent = texto_espera;
  }

  function cerrar_camara() {
    clearTimeout(temporizador_camara);
    if (socket_camara) {
      socket_camara.cerrado_a_proposito = true;
      socket_camara.close(1000);
      socket_camara = null;
    }
    ultimo_frame_blob = null;
    frame_pendiente = null;
    imagen_video.hidden = true;
    hud_estadisticas.textContent = '— fps · — kB/s';
  }

  function conectar_camara() {
    cerrar_camara();
    if (!maquina_actual) {
      cambiar_estado_camara('sin_maquina', 'Selecciona una máquina para ver su cámara.');
      return;
    }
    motivo_rechazo = '';
    cambiar_estado_camara('conectando', `Conectando con la cámara de ${maquina_actual}…`);
    const socket = new WebSocket(ws_camara_url);
    socket.binaryType = 'blob';
    socket_camara = socket;

    socket.addEventListener('open', () => {
      // El token se lee al abrir (R7A-13): si otra pestaña lo cambió, se manda el nuevo, no el de cuando cargó la página
      const token = token_de_la_pagina();
      if (!token) {
        socket.cerrado_a_proposito = true;
        socket.close(1000);
        if (socket_camara === socket) socket_camara = null;
        cambiar_estado_camara('error', 'La sesión cambió en otra pestaña: recarga la página para ver la cámara.');
        return;
      }
      socket.token_enviado = token;
      socket.send(JSON.stringify({ token, machine: maquina_actual }));
    });

    socket.addEventListener('message', (evento) => {
      if (socket !== socket_camara) return;
      if (evento.data instanceof Blob) {
        mostrar_frame(evento.data);
        return;
      }
      try {
        procesar_evento_camara(JSON.parse(evento.data));
      } catch (error) {
        registrar('Cámara: mensaje con formato inválido.', 'error');
      }
    });

    socket.addEventListener('close', (evento) => {
      if (socket.cerrado_a_proposito || socket !== socket_camara) return;
      socket_camara = null;
      // 1008: la API rechazó la conexión (token, rol o máquina); reintentar no sirve
      if (evento.code === 1008) {
        const motivo = motivo_rechazo || evento.reason || 'Conexión rechazada';
        if (motivo === 'Unauthorized') {
          // Solo se sale (y se borra el token) si el rechazado sigue siendo el guardado: si otra pestaña ya guardó uno
          // nuevo, se vuelve a conectar con ese en vez de cerrar la sesión de todas las pestañas (R7A-13)
          const token_guardado = leer_token();
          if (token_guardado && token_guardado !== socket.token_enviado) {
            registrar('Cámara: la sesión cambió en otra pestaña. Reconectando con la nueva…', 'error');
            temporizador_camara = setTimeout(conectar_camara, 0);
            return;
          }
          registrar('La API rechazó la sesión. Redirigiendo…', 'error');
          setTimeout(() => { if (leer_token() === socket.token_enviado) salir_del_panel(); else if (!socket_camara) conectar_camara(); }, 1200);
          return;
        }
        const textos = { 'Machine not found': 'La máquina ya no existe en la API.', 'Role insuficiente': 'Tu rol no permite ver la cámara.' };
        cambiar_estado_camara('error', (Object.hasOwn(textos, motivo) && textos[motivo]) || motivo);
        registrar(`Cámara rechazada: ${motivo}.`, 'error');
        return;
      }
      const espera_ms = Math.min(30000, 1000 * 2 ** intentos_camara);
      intentos_camara += 1;
      cambiar_estado_camara('error', `Se perdió la conexión con el servidor de vídeo. Reintento en ${Math.round(espera_ms / 1000)} s.`);
      temporizador_camara = setTimeout(conectar_camara, espera_ms);
    });
  }

  function procesar_evento_camara(evento) {
    switch (evento.type) {
      case 'auth_ok':
        intentos_camara = 0;
        registrar(`Vídeo autorizado para ${evento.machine} (${evento.fps} fps objetivo).`);
        if (evento.status) sincronizar_ajustes(evento.status);
        if (evento.online) cambiar_estado_camara('sin_senal', 'La cámara está en línea. Esperando el primer frame…');
        else cambiar_estado_camara('sin_senal', 'La cámara no está transmitiendo. Enciende la ESP32-CAM o revisa su WiFi.');
        break;
      case 'stats':
        // Un stats sin fps (o con otro tipo) no debe romper el resto del mensaje
        hud_estadisticas.textContent = `${es_numero(evento.fps) ? evento.fps.toFixed(1) : '—'} fps · ${es_numero(evento.kbps) ? evento.kbps : '—'} kB/s${es_numero(evento.dropped) && evento.dropped ? ` · ${evento.dropped} desc.` : ''}`;
        break;
      case 'status':
        sincronizar_ajustes(evento);
        break;
      case 'camera_online':
        registrar('La cámara se conectó.');
        cambiar_estado_camara('sin_senal', 'La cámara está en línea. Esperando el primer frame…');
        break;
      case 'camera_offline':
        registrar('La cámara se desconectó.', 'error');
        hud_estadisticas.textContent = '— fps · — kB/s';
        cambiar_estado_camara('sin_senal', 'La cámara dejó de transmitir. Se mostrará en cuanto vuelva.');
        break;
      case 'error':
        motivo_rechazo = evento.message;
        if (evento.message === 'Camera offline') registrar('El ajuste no se aplicó: la cámara está desconectada.', 'error');
        else if (evento.message === 'Invalid command') registrar('La API rechazó el ajuste de cámara.', 'error');
        break;
      default:
        break;
    }
  }

  // Si llega un frame mientras el anterior se decodifica, solo se guarda el más reciente
  function mostrar_frame(blob) {
    ultimo_frame_ms = Date.now();
    ultimo_frame_blob = blob;
    if (estado_camara_actual !== 'en_vivo') cambiar_estado_camara('en_vivo');
    if (decodificando) {
      frame_pendiente = blob;
      return;
    }
    decodificando = true;
    const url = URL.createObjectURL(blob);
    imagen_video.src = url;
    imagen_video.decode()
      .catch(() => { /* un JPEG cortado: se espera al siguiente */ })
      .finally(() => {
        if (url_frame_actual) URL.revokeObjectURL(url_frame_actual);
        url_frame_actual = url;
        decodificando = false;
        if (frame_pendiente) {
          const siguiente = frame_pendiente;
          frame_pendiente = null;
          mostrar_frame(siguiente);
        }
      });
  }

  // El socket sigue abierto pero no llegan frames (WiFi de la cámara degradado)
  function revisar_video() {
    if (estado_camara_actual === 'en_vivo' && Date.now() - ultimo_frame_ms > tiempo_max_sin_video_ms) {
      cambiar_estado_camara('sin_senal', 'La imagen se congeló: la cámara no envía frames.');
    }
  }

  // Ajusta los controles al estado real que manda esp32cam_status_json()
  function sincronizar_ajustes(estado) {
    if (es_numero(estado.width) && es_numero(estado.height)) {
      texto_resolucion.textContent = `${estado.framesize ?? ''} · ${estado.width}×${estado.height}`;
    }
    controles_ajuste.forEach((control) => {
      const nombre = control.dataset.ajuste;
      const valor = estado[nombre];
      if (valor === undefined || control === document.activeElement) return;
      if (control.type === 'checkbox') control.checked = Boolean(valor);
      else if (nombre === 'framesize') {
        const opcion = [...control.options].find((candidata) => candidata.dataset.nombre === valor);
        if (opcion) control.value = opcion.value;
      } else if (es_numero(valor)) {
        if (control.tagName === 'SELECT' && ![...control.options].some((opcion) => Number(opcion.value) === valor)) {
          control.append(new Option(`Actual (${valor})`, valor));
        }
        control.value = valor;
        if (control.type === 'range') actualizar_salida_rango(control);
      }
    });
  }

  function actualizar_salida_rango(control) {
    pintar_relleno(control);
    const salida = document.querySelector(`output[for="${control.id}"]`);
    if (salida) salida.textContent = control.value;
  }

  function enviar_a_camara(comando) {
    if (!socket_camara || socket_camara.readyState !== WebSocket.OPEN) {
      registrar('Sin conexión con el servidor de vídeo.', 'error');
      return false;
    }
    socket_camara.send(JSON.stringify(comando));
    return true;
  }

  controles_ajuste.forEach((control) => {
    if (control.type === 'range') control.addEventListener('input', () => actualizar_salida_rango(control));
    control.addEventListener('change', () => {
      const valor = control.type === 'checkbox' ? Number(control.checked) : Number(control.value);
      if (enviar_a_camara({ set: control.dataset.ajuste, value: valor })) {
        registrar(`Cámara: ${control.dataset.ajuste} = ${valor}`, 'envio');
      }
    });
  });

  control_flash.addEventListener('input', () => actualizar_salida_rango(control_flash));
  control_flash.addEventListener('change', () => {
    const valor = Number(control_flash.value);
    if (enviar_a_camara({ flash: valor })) registrar(`Cámara: flash = ${valor}`, 'envio');
  });

  boton_captura.addEventListener('click', () => {
    if (!ultimo_frame_blob) return;
    const fecha = new Date().toISOString().replace(/[:.]/g, '-').slice(0, 19);
    const enlace = document.createElement('a');
    const url = URL.createObjectURL(ultimo_frame_blob);
    enlace.href = url;
    enlace.download = `captura_${maquina_actual}_${fecha}.jpg`;
    enlace.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
    registrar('Captura guardada.');
  });

  boton_hud.addEventListener('click', () => {
    const visible = boton_hud.getAttribute('aria-pressed') !== 'true';
    boton_hud.setAttribute('aria-pressed', String(visible));
    marco_video.classList.toggle('hud_oculto', !visible);
  });

  function alternar_pantalla_completa() {
    if (document.fullscreenElement) {
      document.exitFullscreen();
      return;
    }
    marco_video.requestFullscreen().catch(() => registrar('El navegador no permitió la pantalla completa.', 'error'));
  }

  // Safari en iPhone no permite pantalla completa de un div: mejor ocultar el botón que dejarlo sin efecto
  if (!document.fullscreenEnabled) boton_pantalla_completa.hidden = true;
  boton_pantalla_completa.addEventListener('click', alternar_pantalla_completa);
  boton_salir_pantalla.addEventListener('click', () => document.exitFullscreen());
  imagen_video.addEventListener('dblclick', alternar_pantalla_completa);

  // También se sale con Esc o con el gesto del sistema: el estado se lee del evento, no del clic
  document.addEventListener('fullscreenchange', () => {
    const activa = document.fullscreenElement === marco_video;
    boton_pantalla_completa.setAttribute('aria-pressed', String(activa));
    texto_pantalla_completa.textContent = activa ? 'Salir de pantalla completa' : 'Pantalla completa';
    if (activa) boton_salir_pantalla.focus({ preventScroll: true });
    else boton_pantalla_completa.focus({ preventScroll: true });
  });

  // ===== Enlace con la API (/ws) =====
  const textos_estado_enlace = {
    desconectado: 'Sin conexión con la API',
    conectando: 'Conectando…',
    sin_senal: 'API conectada · Dron sin señal',
    en_linea: 'Dron en línea',
  };
  let api_autenticada = false;
  let ultimo_mensaje_dron_ms = 0;
  let estado_enlace_actual = '';

  // enlace_ws.js manda el token en el primer mensaje, reconecta con espera creciente y sale del panel si la API rechaza la sesión
  const enlace_api = crear_enlace_ws({
    url: ws_api_url,
    // Se lee al abrir cada socket (R7A-13): tras un cambio de contraseña en otra pestaña se manda el token nuevo
    token: token_de_la_pagina,
    al_conectar: () => {
      api_autenticada = false;
      refrescar_estado_enlace();
    },
    al_abrir: refrescar_estado_enlace,
    al_mensaje: procesar_mensaje_api,
    al_mensaje_invalido: () => registrar('API: mensaje con formato inválido.', 'error'),
    al_cerrar: () => {
      api_autenticada = false;
      // Sin enlace no hay mandos: se sueltan las palancas para no reanudar con un valor viejo
      soltar_mandos();
      refrescar_estado_enlace();
    },
    al_rechazo: () => registrar('La API cerró el enlace de mandos: comprobando la sesión…', 'error'),
    // El token sirve pero el rol ya no alcanza (lo bajaron): la sesión sigue, los mandos no
    al_sin_permiso: () => {
      registrar('Tu rol ya no permite controlar el dron (requiere nivel 4).', 'error');
      soltar_mandos();
      cerrar_camara();
      aviso_permisos.hidden = false;
      cuadricula_control.hidden = true;
      selector_maquina.disabled = true;
    },
    al_reintento: (espera_ms) => registrar(`Enlace de mandos cerrado. Reintento en ${Math.round(espera_ms / 1000)} s.`, 'error'),
    al_sin_sesion: () => {
      registrar('SIN MANDOS: la sesión cambió en otra pestaña. Recarga la página para volver a conectar.', 'error');
      soltar_mandos();
      refrescar_estado_enlace();
    },
    al_rechazo_persistente: () => {
      registrar('SIN MANDOS: la API sigue rechazando el enlace; se dejó de reintentar. Recarga la página.', 'error');
      soltar_mandos();
      refrescar_estado_enlace();
    },
  });

  function calcular_estado_enlace() {
    const estado_socket = enlace_api.estado;
    if (estado_socket === null || estado_socket === WebSocket.CLOSED || estado_socket === WebSocket.CLOSING) return 'desconectado';
    if (estado_socket === WebSocket.CONNECTING || !api_autenticada) return 'conectando';
    return Date.now() - ultimo_mensaje_dron_ms <= tiempo_max_sin_senal_ms ? 'en_linea' : 'sin_senal';
  }

  function refrescar_estado_enlace() {
    const estado = calcular_estado_enlace();
    if (estado !== estado_enlace_actual) {
      estado_enlace_actual = estado;
      estado_enlace.className = `estado_enlace estado_enlace_${estado}`;
      estado_enlace_texto.textContent = textos_estado_enlace[estado];
    }
    refrescar_mandos();
  }

  function enviar_api(mensaje) {
    if (!api_autenticada) return false;
    return enlace_api.enviar(mensaje);
  }

  function enviar_comando(accion, datos = {}) {
    const enviado = enviar_api({ tipo: 'comando', action: accion, machine: maquina_actual, ...datos });
    if (enviado) registrar(`${textos_accion[accion] ?? accion} enviado.`, 'envio');
    else registrar(`${textos_accion[accion] ?? accion}: sin enlace con la API.`, 'error');
    return enviado;
  }

  function procesar_mensaje_api(mensaje) {
    // Saludo inicial de main.py: {"message": "..."} sin campo tipo
    if (!mensaje.tipo && typeof mensaje.message === 'string') {
      const texto = mensaje.message;
      if (texto === 'Unauthorized' || texto === 'Role insuficiente' || texto.startsWith('WebSocket error')) {
        enlace_api.marcar_rechazada(texto);
        registrar(`La API rechazó el enlace de mandos: ${texto}`, 'error');
      } else if (texto === 'Password received') {
        api_autenticada = true;
        registrar('Enlace de mandos listo.');
      }
      refrescar_estado_enlace();
      return;
    }
    // Lo que manda un dron llega con "machine": solo se pinta lo de la máquina elegida. Con dos drones en
    // línea, el estado_dron de uno no debe armar ni desarmar los mandos del otro
    if (typeof mensaje.machine === 'string') {
      if (mensaje.tipo === 'estado_dron') estados_dron.set(mensaje.machine, mensaje);
      // Solo un aviso de desconexión borra su estado: el "error" por una segunda conexión rechazada
      // (L2-08) llega con el dron vivo y lo dejaba pintado como "Desarmado" (R3A-09)
      if (es_aviso_desconexion(mensaje, mensaje.machine)) estados_dron.delete(mensaje.machine);
      if (maquina_actual && mensaje.machine !== maquina_actual && tipos_del_dron.has(mensaje.tipo)) return;
    }
    // La máquina elegida se desconectó: no se sabe cómo quedó, pero ya no hay a quién mandar palancas
    if (es_aviso_desconexion(mensaje, maquina_actual)) dron_desconectado();
    switch (mensaje.tipo) {
      case 'telemetria':
        ultimo_mensaje_dron_ms = Date.now();
        pintar_telemetria(mensaje.datos ?? mensaje, mensaje.comparacion);
        llamar_mapa('telemetria', mensaje.machine, mensaje.datos ?? mensaje);
        break;
      case 'estado_dron':
        ultimo_mensaje_dron_ms = Date.now();
        procesar_estado_dron(mensaje);
        break;
      case 'pid':
        ultimo_mensaje_dron_ms = Date.now();
        if (mensaje.pid && typeof mensaje.pid === 'object') recibir_pid(mensaje);
        break;
      case 'empuje':
        ultimo_mensaje_dron_ms = Date.now();
        recibir_empuje(mensaje);
        break;
      case 'comando': {
        const texto = mensaje.api_response?.message ?? 'sin respuesta';
        const enviado = comando_entregado(texto);
        if (mensaje.action === 'iniciar_mision') llamar_mapa('respuesta_comando', texto);
        if (confirmaciones_pendientes.has(mensaje.action)) respuesta_comando_critico(mensaje.action, texto);
        // probar_motor se repite cada segundo mientras se mantiene el botón: solo se registra si falla
        if (enviado && mensaje.action === 'probar_motor') break;
        registrar(`API · ${textos_accion[mensaje.action] ?? mensaje.action}: ${texto}`, enviado ? 'info' : 'error');
        break;
      }
      case 'mision':
        // Eventos de la misión del dron (rechazada, waypoint, fin...): los muestra el plan de misión
        llamar_mapa('evento_mision', mensaje);
        break;
      case 'control':
        // Solo llega si la API rechazó un paquete de palancas (ver drone_ws_rt.panel_control)
        break;
      case 'error':
        registrar(mensaje.detalle || 'La API reportó un error.', 'error');
        break;
      default:
        break;
    }
    refrescar_estado_enlace();
  }

  // Último estado_dron de cada máquina: al cambiar de máquina se pinta el de la nueva, no el de la anterior
  const estados_dron = new Map();
  const tipos_del_dron = new Set(['telemetria', 'estado_dron', 'pid', 'empuje', 'autoprueba', 'mision', 'ota']);
  // Lo que declaró el dron en estado_dron.acciones (null = no declaró: se deja todo como antes)
  let acciones_dron = null;
  // "estado" de estado_dron o de telemetria.vuelo (solo el dron v1m lo manda; null en los demás)
  let estado_vuelo_reportado = null;
  let ultimo_motivo = '';

  function dron_admite(accion) {
    return !acciones_dron || acciones_dron.has(accion);
  }

  function procesar_estado_dron(estado) {
    acciones_dron = Array.isArray(estado.acciones) ? new Set(estado.acciones) : null;
    // modo "vuelo" o "banco" = dron v1 mejorado: el selector muestra esos dos en vez de los del dron grande
    if (typeof estado.modo === 'string') establecer_familia_modo(modos_v1m.includes(estado.modo) ? 'v1m' : 'clasico');
    if (typeof estado.estado === 'string') aplicar_estado_vuelo(estado.estado);
    else if (typeof estado.armado === 'boolean') establecer_armado(estado.armado);
    if (nombres_modo[estado.modo]) establecer_modo(estado.modo);
    if (typeof estado.motivo === 'string') mostrar_motivo(estado.motivo);
    refrescar_mandos();
  }

  // Al cambiar de máquina: lo que estaba en curso con la anterior se para y se pinta el estado de la nueva
  function aplicar_estado_maquina(anterior) {
    detener_prueba_motor(true);
    if (paso_calibracion !== null && anterior) {
      enviar_api({ tipo: 'comando', action: 'calibrar_esc', machine: anterior, paso: 'fin' });
    }
    reiniciar_calibracion();
    confirmar_sin_helices_motor.checked = false;
    // El control era de la máquina anterior: con la nueva hay que volver a armar desde esta pestaña
    cancelar_preparacion_armado();
    cancelar_confirmaciones_mando();
    limpiar_confirmaciones_pendientes();
    ocultar_aviso_mandos('maquina');
    tengo_el_control = false;
    armar_pedido_ms = 0;
    acciones_dron = null;
    estado_vuelo_reportado = null;
    ultimo_motivo = '';
    texto_motivo.hidden = true;
    tarjeta_estado_vuelo.hidden = true;
    // El PID mostrado (ejes, topes y "Sincronizado") era del dron anterior
    restablecer_ejes_pid();
    const estado = estados_dron.get(maquina_actual);
    if (estado) {
      procesar_estado_dron(estado);
    } else {
      establecer_familia_modo('clasico');
      establecer_armado(false);
      establecer_modo(nombres_modo[modo_actual] && !modos_v1m.includes(modo_actual) ? modo_actual : 'estabilizado');
    }
    // Si el dron nuevo dice que admite pid_leer, se le piden sus ganancias reales
    if (estado && acciones_dron?.has('pid_leer') && api_autenticada) enviar_comando('pid_leer');
  }

  // El dron se desconectó (aviso de la API): ya no hay a quién mandar palancas ni confirmación posible
  function dron_desconectado() {
    const estaba_armado = armado;
    limpiar_confirmaciones_pendientes();
    detener_prueba_motor(false);
    if (estaba_armado) {
      establecer_armado(false);
      mostrar_aviso_mandos(`${maquina_actual} se desconectó con los motores armados: verifica su estado al reconectar (el panel lo muestra desarmado porque ya no puede mandarle nada).`, 'desconexion');
      registrar(`${maquina_actual} se desconectó estando armado.`, 'error');
    }
  }

  function mostrar_motivo(motivo) {
    texto_motivo.hidden = !motivo;
    texto_motivo.textContent = motivo ? `Último aviso del dron: ${motivo}.` : '';
    if (motivo && motivo !== ultimo_motivo) registrar(`Dron: ${motivo}.`, 'error');
    ultimo_motivo = motivo;
  }

  // estado = DESARMADO | ARMADO | FAILSAFE | ERROR (contratos.h NOMBRES_ESTADO_VUELO)
  function aplicar_estado_vuelo(estado) {
    if (!Object.hasOwn(nombres_estado_vuelo, estado)) return;
    if (estado === 'ERROR' && estado_vuelo_reportado !== 'ERROR') {
      registrar('El dron entró en ERROR (IMU o lazo atrasado): motores parados, solo sale reiniciando.', 'error');
    }
    if (estado === 'FAILSAFE' && estado_vuelo_reportado !== 'FAILSAFE') {
      registrar('FAILSAFE: el dron perdió el control y está bajando solo.', 'error');
    }
    estado_vuelo_reportado = estado;
    insignia_estado_vuelo.textContent = nombres_estado_vuelo[estado];
    insignia_estado_vuelo.dataset.estado = estado.toLowerCase();
    const esta_armado = estado === 'ARMADO' || estado === 'FAILSAFE';
    if (esta_armado !== armado) establecer_armado(esta_armado);
  }

  // ===== Telemetría en el HUD =====
  // Misma forma que sensor_data de la API (base_model_bm.py). El dron v1m agrega "vuelo" y batery {voltaje, celdas};
  // "comparacion" viene fuera de "datos" (PROTOCOLO.md §2.2)
  function pintar_telemetria({ batery = {}, gps = {}, lidar_distance = {}, acelerometer_gyroscope = {}, vuelo = null }, comparacion = null) {
    const alabeo = acelerometer_gyroscope.roll_angle;
    const cabeceo = acelerometer_gyroscope.pitch_angle;
    if (es_numero(alabeo)) hud_horizonte.style.setProperty('--giro', `${-alabeo}deg`);
    if (es_numero(cabeceo)) hud_horizonte.style.setProperty('--desplazamiento', `${limitar(cabeceo, -30, 30) * pixeles_por_grado_cabeceo}px`);
    const guinada = acelerometer_gyroscope.yaw_angle;
    document.getElementById('hud_rumbo').textContent = es_numero(guinada) ? String(Math.round(((guinada % 360) + 360) % 360)).padStart(3, '0') : '—';
    escribir_numero('hud_altitud', gps.altitude, 1);
    escribir_numero('hud_velocidad', es_numero(gps.speed) ? gps.speed * metros_por_segundo_a_km_h : null, 1);
    escribir_numero('hud_satelites', gps.satellites, 0);
    // Debajo del número: si ya hay posición (3D / 2D) o todavía no
    const tipo_fix = gps.fix ? (gps.fix_type === 3 ? '3D' : gps.fix_type === 2 ? '2D' : 'fix') : 'sin fix';
    document.getElementById('hud_fix').textContent = typeof gps.fix === 'boolean' ? `Sat · ${tipo_fix}` : 'GPS · sat';
    escribir_numero('hud_lidar', lidar_distance.distance, 2);
    // Batería: el dron grande manda c1..c6 (voltaje de cada celda); el v1m, el voltaje total y cuántas celdas tiene.
    // leer_bateria (logica_panel.js) entiende los dos formatos; el Home usa la misma función
    const bateria = leer_bateria(batery);
    const hay_total = es_numero(batery.voltaje) && es_numero(batery.celdas) && batery.celdas > 0;
    escribir_numero('hud_bateria', bateria.carga, 0);
    if (vuelo && typeof vuelo === 'object') pintar_vuelo(vuelo, batery, hay_total ? bateria.promedio_celda : null);
    if (comparacion && typeof comparacion === 'object') pintar_comparacion(comparacion);
  }

  // Tarjeta "Estado del vuelo": solo existe para el dron v1m (la telemetría del dron grande no trae "vuelo")
  function pintar_vuelo(vuelo, batery, voltaje_celda) {
    tarjeta_estado_vuelo.hidden = false;
    if (typeof vuelo.estado === 'string') aplicar_estado_vuelo(vuelo.estado);
    if (modos_v1m.includes(vuelo.modo)) {
      establecer_familia_modo('v1m');
      if (vuelo.modo !== modo_actual) establecer_modo(vuelo.modo);
    }
    const motores = Array.isArray(vuelo.motores_us) ? vuelo.motores_us : [];
    for (let indice = 0; indice < numero_motores; indice += 1) {
      const us = motores[indice];
      const nivel = es_numero(us) ? limitar((us - us_motor_parado) / (us_motor_maximo - us_motor_parado), 0, 1) : 0;
      document.getElementById(`barra_motor_${indice + 1}`).style.width = `${nivel * 100}%`;
      document.getElementById(`valor_motor_${indice + 1}`).textContent = es_numero(us) ? `${Math.round(us)} µs` : '—';
    }
    if (typeof vuelo.failsafe === 'boolean') {
      dato_failsafe.textContent = vuelo.failsafe ? 'Activo' : 'No';
      dato_failsafe.classList.toggle('esta_alerta', vuelo.failsafe);
    }
    if (es_numero(vuelo.ms_sin_control)) {
      dato_sin_control.textContent = `${Math.round(vuelo.ms_sin_control)} ms`;
      // Más de CONTROL_VIGENTE_MS (300 ms) sin palancas: el dron ya está nivelando por su cuenta
      dato_sin_control.classList.toggle('esta_alerta', vuelo.ms_sin_control > 300);
    }
    // Firmware sin el campo (anterior a R2F-02): se deja el guion
    if ('geocerca' in vuelo) dato_geocerca.textContent = texto_geocerca_vuelo(vuelo.geocerca);
    if (es_numero(batery.voltaje)) {
      dato_voltaje.textContent = `${batery.voltaje.toFixed(2)} V${es_numero(batery.celdas) ? ` · ${batery.celdas}S` : ''}`;
    } else {
      dato_voltaje.textContent = 'Sin medida';
    }
    dato_celda.textContent = es_numero(voltaje_celda) ? `${voltaje_celda.toFixed(2)} V` : '—';
    // BATERIA_V_CELDA_AVISO (3.5 V): en vuelo hay que aterrizar ya o la LiPo se daña
    dato_celda.classList.toggle('esta_alerta', es_numero(voltaje_celda) && voltaje_celda < 3.5);
  }

  function pintar_comparacion({ kalman = {}, complementario = {} }) {
    ['alabeo', 'cabeceo'].forEach((eje) => {
      const valor_kalman = kalman[eje];
      const valor_complementario = complementario[eje];
      escribir_numero(`comparacion_kalman_${eje}`, valor_kalman, 2);
      escribir_numero(`comparacion_complementario_${eje}`, valor_complementario, 2);
      const diferencia = es_numero(valor_kalman) && es_numero(valor_complementario) ? valor_kalman - valor_complementario : null;
      escribir_numero(`comparacion_diferencia_${eje}`, diferencia, 2);
    });
  }

  // ===== Mandos =====
  let armado = false;
  let modo_actual = 'estabilizado';
  // 'clasico' (estabilizado/altitud/posición: dron grande y simulador) o 'v1m' (vuelo/banco)
  let familia_modo = 'clasico';
  // ===== Quién manda las palancas =====
  // Solo UNA pestaña manda palancas a un dron armado: la que mandó "armar" y vio llegar armado = true en menos
  // de ventana_armado_ms. Si dos pestañas (o dos personas) mandaran a la vez, una intercalaría ceros con las
  // palancas del piloto y, si el piloto se cae, la otra mantendría vivo el enlace y el failsafe nunca saltaría.
  // Las demás pestañas no mandan nada y avisan "otro panel tiene el control" (el PARO sí funciona en todas).
  // Si la pestaña con el control se recarga, nadie manda: el dron entra en failsafe y baja (lo seguro).
  const preparacion_armado_ms = 500;    // ceros antes de "armar": el v1m en modo vuelo arma solo con control vigente
  const ventana_armado_ms = 3000;       // tiempo para que llegue armado = true tras mandar "armar"
  let tengo_el_control = false;
  let armar_pedido_ms = 0;              // cuándo mandó ESTA pestaña "armar" (0 = no lo mandó)
  let latidos_hasta_ms = 0;             // hasta cuándo manda ceros desarmado (preparación del armado)
  let temporizador_armado = null;
  const aviso_control_ajeno = document.getElementById('aviso_control_ajeno');
  let control_ajeno_avisado = false;

  function cancelar_preparacion_armado() {
    clearTimeout(temporizador_armado);
    temporizador_armado = null;
    latidos_hasta_ms = 0;
  }

  // ===== Confirmación de dos pasos: Armar y Despegar =====
  // Un toque accidental no arranca los motores ni levanta el dron: el primer clic cambia el texto ("¿Armar? Pulsa otra
  // vez") y solo el segundo, antes de tiempo_confirmar_mando_ms, manda la orden. Desarmar, aterrizar y el PARO no piden
  // confirmación: son las órdenes que hacen falta en una emergencia
  const confirmaciones_mando = new Map();      // boton -> {temporizador, texto_original, elemento_texto}

  function pedir_confirmacion_mando(boton, elemento_texto, texto_confirmar) {
    const pendiente = confirmaciones_mando.get(boton);
    if (pendiente) {
      cancelar_confirmacion_mando(boton);
      return true;
    }
    const texto_original = elemento_texto.textContent;
    elemento_texto.textContent = texto_confirmar;
    boton.classList.add('esta_confirmando');
    const temporizador = setTimeout(() => cancelar_confirmacion_mando(boton), tiempo_confirmar_mando_ms);
    confirmaciones_mando.set(boton, { temporizador, texto_original, elemento_texto });
    return false;
  }

  function cancelar_confirmacion_mando(boton) {
    const pendiente = confirmaciones_mando.get(boton);
    if (!pendiente) return;
    clearTimeout(pendiente.temporizador);
    pendiente.elemento_texto.textContent = pendiente.texto_original;
    boton.classList.remove('esta_confirmando');
    confirmaciones_mando.delete(boton);
  }

  function cancelar_confirmaciones_mando() {
    [...confirmaciones_mando.keys()].forEach(cancelar_confirmacion_mando);
  }

  // ===== PARO y desarmado: confirmados, no supuestos =====
  // enviar_comando devuelve true si el socket estaba abierto, pero la API puede no entregarlo ("Ningún dron conectado",
  // "El dron X no admite paro_emergencia", "Role insuficiente"...). El dron solo se da por desarmado cuando:
  //   dron grande / simulador: la API responde "Enviado a N dron(es)"
  //   dron v1m (reporta "estado"): además su estado_dron / telemetría deja de decir ARMADO
  // Un rechazo, o el silencio de la API en tiempo_respuesta_api_ms, enciende el aviso rojo y se reintenta si tiene sentido.
  const confirmaciones_pendientes = new Map();  // accion -> {maquina, datos, intentos, temporizador, entregado}
  const nombres_critico = { paro_emergencia: 'PARO', desarmar: 'DESARMADO' };

  function esperar_confirmacion(accion, datos = {}) {
    limpiar_confirmacion(accion);
    const pendiente = { maquina: maquina_actual, datos, intentos: 1, temporizador: null, entregado: false };
    confirmaciones_pendientes.set(accion, pendiente);
    pendiente.temporizador = setTimeout(() => sin_respuesta_critica(accion), tiempo_respuesta_api_ms);
    pintar_insignia_pendiente();
  }

  function limpiar_confirmacion(accion) {
    const pendiente = confirmaciones_pendientes.get(accion);
    if (!pendiente) return;
    clearTimeout(pendiente.temporizador);
    confirmaciones_pendientes.delete(accion);
  }

  function limpiar_confirmaciones_pendientes() {
    const habia = confirmaciones_pendientes.size > 0;
    [...confirmaciones_pendientes.keys()].forEach(limpiar_confirmacion);
    if (habia) {
      ocultar_aviso_mandos('paro_emergencia');
      ocultar_aviso_mandos('desarmar');
    }
  }

  function pintar_insignia_pendiente() {
    if (!armado) return;
    const paro = confirmaciones_pendientes.has('paro_emergencia');
    if (!paro && !confirmaciones_pendientes.has('desarmar')) return;
    insignia_armado.textContent = paro ? 'PARO sin confirmar' : 'Desarmando…';
  }

  function reintentar_critico(accion, motivo) {
    const pendiente = confirmaciones_pendientes.get(accion);
    if (!pendiente) return;
    clearTimeout(pendiente.temporizador);
    const nombre = nombres_critico[accion];
    if (pendiente.intentos >= reintentos_comando_critico || pendiente.maquina !== maquina_actual) {
      mostrar_aviso_mandos(`${nombre} NO ENTREGADO a ${pendiente.maquina}: ${motivo}. El dron puede seguir armado: `
        + (accion === 'paro_emergencia' ? 'repite el PARO o desconecta la batería si puedes hacerlo con seguridad.' : 'vuelve a intentarlo o usa el PARO.'), accion);
      pendiente.temporizador = null;
      return;
    }
    pendiente.intentos += 1;
    mostrar_aviso_mandos(`${nombre} NO ENTREGADO a ${pendiente.maquina}: ${motivo}. Reintentando (${pendiente.intentos}/${reintentos_comando_critico})…`, accion);
    const enviado = enviar_api({ tipo: 'comando', action: accion, machine: pendiente.maquina, ...pendiente.datos });
    if (enviado) registrar(`${textos_accion[accion]}: reintento ${pendiente.intentos}.`, 'envio');
    pendiente.temporizador = setTimeout(() => sin_respuesta_critica(accion), tiempo_respuesta_api_ms);
  }

  function sin_respuesta_critica(accion) {
    const pendiente = confirmaciones_pendientes.get(accion);
    if (!pendiente) return;
    if (pendiente.entregado) {
      // v1m: la API lo entregó pero el dron sigue reportando ARMADO
      mostrar_aviso_mandos(`${nombres_critico[accion]} entregado a ${pendiente.maquina}, pero el dron sigue reportando ARMADO. `
        + (accion === 'paro_emergencia' ? 'Repite el PARO.' : 'Vuelve a desarmar o usa el PARO.'), accion);
      return;
    }
    reintentar_critico(accion, 'la API no respondió');
  }

  function respuesta_comando_critico(accion, texto) {
    const pendiente = confirmaciones_pendientes.get(accion);
    if (!pendiente || pendiente.entregado) return;
    if (!comando_entregado(texto)) {
      if (rechazo_reintentable(texto)) reintentar_critico(accion, texto);
      else {
        pendiente.intentos = reintentos_comando_critico;
        reintentar_critico(accion, texto);
      }
      return;
    }
    clearTimeout(pendiente.temporizador);
    if (!estado_vuelo_reportado) {
      // Dron grande / simulador: "Enviado a" es la única confirmación que hay
      establecer_armado(false);
      return;
    }
    // v1m: falta que su estado deje de decir ARMADO (aplicar_estado_vuelo -> establecer_armado(false) lo limpia)
    pendiente.entregado = true;
    if (!armado) { limpiar_confirmacion(accion); ocultar_aviso_mandos(accion); return; }
    pendiente.temporizador = setTimeout(() => sin_respuesta_critica(accion), tiempo_estado_dron_ms);
  }

  function pintar_control_ajeno() {
    // Tras un PARO sin confirmar esta pestaña soltó el control a propósito: no es "otro panel"
    const ajeno = armado && !tengo_el_control && !confirmaciones_pendientes.size;
    aviso_control_ajeno.hidden = !ajeno;
    if (ajeno && !control_ajeno_avisado) {
      registrar('Otro panel tiene el control de este dron: desde aquí no se mandan palancas (el PARO sí funciona).', 'error');
    }
    control_ajeno_avisado = ajeno;
  }

  function refrescar_mandos() {
    const listo = api_autenticada;
    boton_armar.disabled = !listo;
    // Cambiar de máquina armado, calibrando o con un motor girando dejaría al dron anterior sin palancas (L4-02)
    const motivo_maquina = motivo_no_cambiar_maquina({ armado, calibrando: paso_calibracion !== null, probando_motor: prueba_motor !== null });
    selector_maquina.disabled = sin_maquinas || Boolean(motivo_maquina);
    selector_maquina.title = motivo_maquina || '';
    // El dron v1m solo cambia de modo DESARMADO (PROTOCOLO.md §3)
    selector_modo.disabled = !listo || (familia_modo === 'v1m' && armado);
    // El PARO nunca se deshabilita: sin enlace, al pulsarlo avisa en el registro que no salió
    botones_paro.forEach((boton) => boton.classList.toggle('esta_sin_enlace', !listo));
    botones_mando.forEach((boton) => {
      boton.disabled = !listo || (boton.hasAttribute('data-requiere_armado') && !armado) || !dron_admite(boton.dataset.accion);
    });
    boton_enviar_pid.disabled = !listo || !dron_admite('pid');
    boton_leer_pid.disabled = !listo || !dron_admite('pid_leer');
    palancas.forEach((palanca) => palanca.classList.toggle('esta_deshabilitada', !listo || !armado || !tengo_el_control));
    // Banco: solo en modo banco y DESARMADO (lo mismo que exige el firmware)
    const banco_listo = listo && modo_actual === 'banco' && !armado;
    // Probar motor también exige confirmar que no hay hélices (antes solo la calibración lo pedía)
    boton_probar_motor.disabled = !banco_listo || !dron_admite('probar_motor') || !confirmar_sin_helices_motor.checked;
    boton_probar_motor.title = banco_listo && !confirmar_sin_helices_motor.checked ? 'Marca primero que quitaste las hélices.' : '';
    if (boton_probar_motor.disabled) detener_prueba_motor(true);
    refrescar_calibracion(banco_listo && dron_admite('calibrar_esc'));
    boton_guardar_empuje.disabled = !listo || armado || !dron_admite('empuje_guardar');
    boton_leer_empuje.disabled = !listo || !dron_admite('empuje_leer');
    llamar_mapa('refrescar');
  }

  function establecer_armado(valor) {
    // Al pasar a armado, el control es de esta pestaña solo si fue ella la que acaba de mandar "armar"
    if (valor && !armado) {
      tengo_el_control = armar_pedido_ms > 0 && Date.now() - armar_pedido_ms <= ventana_armado_ms;
      cancelar_preparacion_armado();
    }
    if (!valor) {
      tengo_el_control = false;
      armar_pedido_ms = 0;
      // Desarmado confirmado (por la API o por el estado del dron): ya no hay PARO ni desarmado pendientes
      limpiar_confirmaciones_pendientes();
    }
    if (valor !== armado) cancelar_confirmaciones_mando();
    armado = valor;
    boton_armar.setAttribute('aria-pressed', String(valor));
    texto_boton_armar.textContent = valor ? 'Desarmar motores' : 'Armar motores';
    insignia_armado.textContent = valor ? 'Armado' : 'Desarmado';
    insignia_armado.classList.toggle('esta_armado', valor);
    hud_armado.textContent = valor ? 'Armado' : 'Desarmado';
    hud_armado.parentElement.classList.toggle('esta_armado', valor);
    if (!valor) soltar_mandos();
    pintar_control_ajeno();
    refrescar_mandos();
  }

  function establecer_familia_modo(familia) {
    if (familia === familia_modo) return;
    familia_modo = familia;
    segmentos_modo.forEach((segmento) => { segmento.hidden = segmento.dataset.familia_modo !== familia; });
  }

  function establecer_modo(modo) {
    const anterior = modo_actual;
    modo_actual = modo;
    hud_modo.textContent = nombres_modo[modo];
    const opcion = selector_modo.querySelector(`input[value="${modo}"]`);
    if (opcion) opcion.checked = true;
    // La pestaña Banco solo existe en modo banco; al salir se para todo lo que estaba en curso ahí
    const en_banco = modo === 'banco';
    pestana_banco.hidden = !en_banco;
    if (en_banco && anterior !== 'banco') mostrar_pestana_control('pestana_banco');
    if (!en_banco && anterior === 'banco') {
      detener_prueba_motor(true);
      reiniciar_calibracion();
      confirmar_sin_helices_motor.checked = false;
      if (pestana_banco.getAttribute('aria-selected') === 'true') mostrar_pestana_control('pestana_vuelo');
    }
    refrescar_mandos();
  }

  // Dron grande y simulador: el estado se actualiza al enviar y, si el dron manda "estado_dron", ese valor manda.
  // Dron v1m (reporta "estado"): no se adivina; se espera su estado_dron (puede rechazar el armado, p. ej. "no nivelado")
  function mandar_armar() {
    temporizador_armado = null;
    if (!enviar_comando('armar')) {
      latidos_hasta_ms = 0;
      return;
    }
    armar_pedido_ms = Date.now();
    // Los ceros siguen hasta que llegue armado = true (o hasta que pase la ventana, si el dron lo rechaza)
    if (latidos_hasta_ms) latidos_hasta_ms = armar_pedido_ms + ventana_armado_ms;
    if (!estado_vuelo_reportado) establecer_armado(true);
  }

  boton_armar.addEventListener('click', () => {
    if (armado) {
      // Desarmar no pide confirmación, pero solo se da por hecho cuando la API (y el v1m) lo confirman
      if (enviar_comando('desarmar')) esperar_confirmacion('desarmar');
      else mostrar_aviso_mandos('DESARMADO NO ENVIADO: no hay enlace con la API.', 'desarmar');
      return;
    }
    if (temporizador_armado) return;      // ya se está preparando
    // Una pestaña en segundo plano no arma ni manda latidos
    if (document.visibilityState !== 'visible') return;
    // Primer clic: pide confirmación; el segundo (antes de 3 s) arma
    if (!pedir_confirmacion_mando(boton_armar, texto_boton_armar, '¿Armar motores? Pulsa otra vez')) return;
    if (familia_modo === 'v1m') {
      // Primero ~500 ms de palancas en 0 (solo desde esta pestaña visible) y luego "armar"
      latidos_hasta_ms = Date.now() + preparacion_armado_ms + ventana_armado_ms;
      registrar('Preparando el armado: palancas en 0 durante medio segundo…', 'envio');
      temporizador_armado = setTimeout(mandar_armar, preparacion_armado_ms);
    } else {
      mandar_armar();
    }
  });

  // Despegar pide un segundo clic (levanta el dron); aterrizar, mantener y regresar a casa van al primero
  const acciones_con_confirmacion = { despegar: '¿Despegar? Pulsa otra vez' };
  botones_mando.forEach((boton) => {
    boton.addEventListener('click', () => {
      const texto_confirmar = acciones_con_confirmacion[boton.dataset.accion];
      if (texto_confirmar && !pedir_confirmacion_mando(boton, boton.querySelector('span'), texto_confirmar)) return;
      if (!enviar_comando(boton.dataset.accion)) return;
      boton.classList.add('esta_enviado');
      setTimeout(() => boton.classList.remove('esta_enviado'), 900);
    });
  });

  selector_modo.addEventListener('change', (evento) => {
    const modo = evento.target.value;
    const enviado = enviar_comando('modo', { modo });
    // El v1m puede rechazar el cambio (solo desarmado): el selector vuelve al modo actual hasta que su estado_dron confirme
    if (enviado && familia_modo !== 'v1m') establecer_modo(modo);
    else establecer_modo(modo_actual);
  });

  // ===== PARO de emergencia =====
  // Se dispara AL INSTANTE: en pointerdown (no en click, que espera a soltar) y con la barra espaciadora.
  // Antes había que mantenerlo 600 ms; en una emergencia ese tiempo es lo que tarda el dron en caer o chocar.
  let ultimo_paro_ms = 0;

  function disparar_paro() {
    const ahora = Date.now();
    // pointerdown y keydown del mismo gesto (o dos dedos a la vez) no mandan dos paros seguidos
    if (ahora - ultimo_paro_ms < 250) return;
    ultimo_paro_ms = ahora;
    soltar_mandos();
    detener_prueba_motor(false);
    const calibrando = paso_calibracion !== null;
    reiniciar_calibracion();
    // Tras el PARO esta pestaña pierde el control (establecer_armado(false)) y deja de mandar palancas: si el paro
    // no le hubiera llegado al dron, el silencio hace saltar su failsafe (segunda línea de defensa)
    cancelar_preparacion_armado();
    cancelar_confirmaciones_mando();
    confirmar_sin_helices_motor.checked = false;
    tengo_el_control = false;
    armar_pedido_ms = 0;
    botones_paro.forEach((boton) => {
      boton.classList.add('esta_presionado');
      setTimeout(() => boton.classList.remove('esta_presionado'), 400);
    });
    if (!enviar_comando('paro_emergencia')) {
      const texto = 'PARO NO ENVIADO: no hay enlace con la API. Desconecta la batería si puedes hacerlo con seguridad.';
      registrar(texto, 'error');
      mostrar_aviso_mandos(texto, 'paro_emergencia');
      refrescar_mandos();
      return;
    }
    // Si estaba calibrando, también se cierra la calibración
    if (calibrando) enviar_comando('calibrar_esc', { paso: 'fin' });
    // El dron NO se da por desarmado todavía: espera la respuesta de la API (y el estado del v1m). Mientras tanto
    // esta pestaña ya no manda palancas: si el paro no llegara, el silencio hace saltar el failsafe del v1m
    esperar_confirmacion('paro_emergencia');
    if (!armado) limpiar_confirmacion('paro_emergencia');   // ya estaba desarmado: el paro es solo por si acaso
    pintar_control_ajeno();
    refrescar_mandos();
  }

  botones_paro.forEach((boton) => {
    boton.addEventListener('pointerdown', (evento) => {
      evento.preventDefault();
      disparar_paro();
    });
    // Enter con el foco en el botón (la barra espaciadora la atiende el manejador global de abajo)
    boton.addEventListener('keydown', (evento) => {
      if (evento.key !== 'Enter') return;
      evento.preventDefault();
      evento.stopPropagation();
      if (!evento.repeat) disparar_paro();
    });
    // Un click sin puntero (detail 0) viene de un lector de pantalla o del control por voz
    boton.addEventListener('click', (evento) => { if (evento.detail === 0) disparar_paro(); });
  });

  // Barra espaciadora = PARO en toda la página, salvo al escribir en un campo de texto o número.
  // Se escucha en fase de captura (window) para ganarle a los demás manejadores. También se cancela el keyup:
  // si no, el navegador "pulsaría" al soltar la tecla el botón que tenga el foco (por ejemplo Armar)
  function es_campo_de_escritura(elemento) {
    if (!elemento) return false;
    if (elemento.isContentEditable || elemento.tagName === 'TEXTAREA') return true;
    return elemento.tagName === 'INPUT' && !['range', 'checkbox', 'radio', 'button', 'submit', 'reset'].includes(elemento.type);
  }

  function es_espacio(evento) {
    return evento.key === ' ' || evento.code === 'Space';
  }

  window.addEventListener('keydown', (evento) => {
    if (!es_espacio(evento) || es_campo_de_escritura(evento.target)) return;
    evento.preventDefault();
    evento.stopPropagation();
    if (evento.repeat) return;
    if (document.activeElement && document.activeElement !== document.body) document.activeElement.blur?.();
    disparar_paro();
  }, true);

  window.addEventListener('keyup', (evento) => {
    if (!es_espacio(evento) || es_campo_de_escritura(evento.target)) return;
    evento.preventDefault();
    evento.stopPropagation();
  }, true);

  // ===== Movimiento =====
  // Cada eje va de -1 a 1. Potencia es velocidad vertical: al centro, el dron mantiene altura
  const ejes_palanca = { potencia: 0, guinada: 0, cabeceo: 0, alabeo: 0 };
  const ejes_teclado = { potencia: 0, guinada: 0, cabeceo: 0, alabeo: 0 };
  const teclas_mando = {
    w: ['potencia', 1], s: ['potencia', -1],
    d: ['guinada', 1], a: ['guinada', -1],
    arrowup: ['cabeceo', 1], arrowdown: ['cabeceo', -1],
    arrowright: ['alabeo', 1], arrowleft: ['alabeo', -1],
  };
  const teclas_pulsadas = new Set();

  function calcular_ejes() {
    const limite = Number(control_limite.value) / 100;
    const ejes = {};
    Object.keys(ejes_palanca).forEach((eje) => {
      const valor = limitar(ejes_palanca[eje] + ejes_teclado[eje], -1, 1) * limite;
      ejes[eje] = Math.round(valor * 100) / 100;
    });
    return ejes;
  }

  function pintar_ejes(ejes) {
    Object.entries(ejes).forEach(([eje, valor]) => {
      const relleno = document.getElementById(`barra_${eje}`);
      relleno.style.left = `${valor < 0 ? 50 + valor * 50 : 50}%`;
      relleno.style.width = `${Math.abs(valor) * 50}%`;
      document.getElementById(`valor_${eje}`).textContent = Math.round(valor * 100);
    });
  }

  // Palancas a 10 Hz, solo desde la pestaña que tiene el control (ver "Quién manda las palancas"). Con el dron
  // armado se mandan SIEMPRE, aunque estén en 0: el dron v1m usa estos paquetes como latido del enlace y, si faltan
  // más de 1 s, entra en failsafe (PROTOCOLO.md §3). Desarmado solo se mandan ceros durante la preparación del
  // armado (el v1m en modo vuelo arma solo con control vigente, contratos.h) y solo con la pestaña visible.
  function ciclo_movimiento() {
    const ejes = calcular_ejes();
    pintar_ejes(ejes);
    const preparando = !armado && Date.now() < latidos_hasta_ms && document.visibilityState === 'visible';
    const debe_mandar = (armado && tengo_el_control) || preparando;
    if (!debe_mandar || !maquina_actual) return;
    enviar_api({ tipo: 'control', action: 'movimiento', machine: maquina_actual, ejes });
  }

  function mover_perilla(palanca, x, y) {
    const radio = palanca.clientWidth * 0.32;
    palanca.style.setProperty('--perilla_x', `${x * radio}px`);
    palanca.style.setProperty('--perilla_y', `${-y * radio}px`);
  }

  palancas.forEach((palanca) => {
    const eje_x = palanca.dataset.eje_x;
    const eje_y = palanca.dataset.eje_y;
    let puntero_activo = null;

    function leer_puntero(evento) {
      const caja = palanca.getBoundingClientRect();
      const radio = caja.width * 0.32;
      let dx = (evento.clientX - (caja.left + caja.width / 2)) / radio;
      let dy = (evento.clientY - (caja.top + caja.height / 2)) / radio;
      const distancia = Math.hypot(dx, dy);
      if (distancia > 1) { dx /= distancia; dy /= distancia; }
      ejes_palanca[eje_x] = dx;
      ejes_palanca[eje_y] = -dy;
      mover_perilla(palanca, dx, -dy);
    }

    function soltar() {
      puntero_activo = null;
      palanca.classList.remove('esta_activa');
      ejes_palanca[eje_x] = 0;
      ejes_palanca[eje_y] = 0;
      mover_perilla(palanca, 0, 0);
    }
    palanca.soltar = soltar;

    palanca.addEventListener('pointerdown', (evento) => {
      if (!armado || !api_autenticada) {
        registrar('Arma los motores para usar las palancas.', 'error');
        return;
      }
      if (!tengo_el_control) {
        registrar('Otro panel tiene el control de este dron.', 'error');
        return;
      }
      puntero_activo = evento.pointerId;
      palanca.setPointerCapture(evento.pointerId);
      palanca.classList.add('esta_activa');
      leer_puntero(evento);
    });
    palanca.addEventListener('pointermove', (evento) => {
      if (evento.pointerId === puntero_activo) leer_puntero(evento);
    });
    palanca.addEventListener('pointerup', soltar);
    palanca.addEventListener('pointercancel', soltar);
    palanca.addEventListener('lostpointercapture', () => { if (puntero_activo !== null) soltar(); });
  });

  // Las perillas también muestran lo que se pulsa con el teclado
  function pintar_teclado() {
    palancas.forEach((palanca) => {
      if (palanca.classList.contains('esta_activa')) return;
      const x = ejes_teclado[palanca.dataset.eje_x];
      const y = ejes_teclado[palanca.dataset.eje_y];
      palanca.classList.toggle('esta_teclado', x !== 0 || y !== 0);
      mover_perilla(palanca, x, y);
    });
    teclas_guia.forEach((tecla) => {
      const nombre = { '↑': 'arrowup', '↓': 'arrowdown', '←': 'arrowleft', '→': 'arrowright' }[tecla.textContent] ?? tecla.textContent.toLowerCase();
      tecla.classList.toggle('esta_pulsada', teclas_pulsadas.has(nombre));
    });
  }

  function recalcular_teclado() {
    Object.keys(ejes_teclado).forEach((eje) => { ejes_teclado[eje] = 0; });
    teclas_pulsadas.forEach((tecla) => {
      const mando = teclas_mando[tecla];
      if (mando) ejes_teclado[mando[0]] += mando[1];
    });
    pintar_teclado();
  }

  function soltar_mandos() {
    teclas_pulsadas.clear();
    recalcular_teclado();
    palancas.forEach((palanca) => palanca.soltar?.());
  }

  function es_campo_de_texto(elemento) {
    if (!elemento) return false;
    if (elemento.isContentEditable || elemento.tagName === 'TEXTAREA' || elemento.tagName === 'SELECT') return true;
    return elemento.tagName === 'INPUT' && !['range', 'checkbox', 'radio'].includes(elemento.type);
  }

  document.addEventListener('keydown', (evento) => {
    if (!control_teclado.checked || es_campo_de_texto(evento.target) || evento.ctrlKey || evento.metaKey || evento.altKey) return;
    const tecla = evento.key.toLowerCase();
    // La barra espaciadora es el PARO (manejador en captura de la sección PARO): aquí ya no llega
    // Desarmado, las teclas hacen lo de siempre (desplazar la página, mover deslizadores)
    if (!teclas_mando[tecla] || !armado || !tengo_el_control || !api_autenticada) return;
    // Armado, las flechas son mandos: no deben cambiar el modo de vuelo ni un deslizador enfocado
    evento.preventDefault();
    teclas_pulsadas.add(tecla);
    recalcular_teclado();
  });

  document.addEventListener('keyup', (evento) => {
    const tecla = evento.key.toLowerCase();
    if (teclas_pulsadas.delete(tecla)) recalcular_teclado();
  });

  // Hombre muerto: si la pestaña pierde el foco, el keyup (o el pointerup del banco) nunca llega
  window.addEventListener('blur', () => {
    soltar_mandos();
    detener_prueba_motor(true);
  });
  document.addEventListener('visibilitychange', () => {
    if (!document.hidden) return;
    soltar_mandos();
    detener_prueba_motor(true);
    // Una pestaña que se oculta mientras prepara el armado no lo termina (dejaría de mandar los ceros)
    if (temporizador_armado) {
      cancelar_preparacion_armado();
      registrar('Armado cancelado: la pestaña quedó oculta.', 'error');
    }
    // Con la pestaña oculta el navegador frena los temporizadores (~1 vez por segundo): las palancas dejan de
    // llegar a 10 Hz y el dron v1m puede entrar en failsafe
    if (armado && tengo_el_control) registrar('Pestaña oculta con el dron armado: el navegador frena el envío de palancas.', 'error');
  });
  control_teclado.addEventListener('change', () => { if (!control_teclado.checked) soltar_mandos(); });

  control_limite.addEventListener('input', () => {
    pintar_relleno(control_limite);
    valor_limite.textContent = `${control_limite.value} %`;
  });

  // ===== PID =====
  // Los ejes empiezan siendo los del dron grande. Si el dron responde "pid" con otros (el v1m manda alabeo, cabeceo,
  // guinada, nivel_alabeo y nivel_cabeceo), mandan los del dron: se rehacen las pestañas, la tabla y los topes.
  let ejes_pid = [...ejes_pid_clasicos];
  let ejes_pid_del_dron = false;
  const valores_pid = structuredClone(valores_pid_base);
  let valores_pid_enviados = null;
  let eje_pid_actual = 'alabeo';
  // Topes y paso de los deslizadores del HTML (los del dron grande): se usan si el eje no tiene topes del v1m
  const limites_pid_html = Object.fromEntries(ganancias_pid.map((ganancia) => {
    const rango = document.getElementById(`rango_${ganancia}`);
    return [ganancia, { maximo: Number(rango.max), paso: rango.step }];
  }));
  const texto_nota_pid = document.getElementById('nota_pid').textContent;
  const borrador_pid = leer_preferencia(clave_pid);
  if (borrador_pid) copiar_pid(borrador_pid, valores_pid);

  function redondear_pid(valor) {
    const factor = 10 ** decimales_pid;
    return Math.round(valor * factor) / factor;
  }

  // Solo copia ejes actuales y ganancias con valores numéricos (el borrador o el dron pueden traer otra cosa), y
  // limitadas a los topes del eje: un borrador viejo de localStorage con kp = 50 no debe llegar a "Enviar PID"
  function copiar_pid(origen, destino) {
    ejes_pid.forEach((eje) => {
      if (!eje_pid_conocido(eje)) return;
      if (!Object.hasOwn(destino, eje)) destino[eje] = { kp: 0, ki: 0, kd: 0 };
      const fuente = origen && typeof origen === 'object' && Object.hasOwn(origen, eje) ? origen[eje] : null;
      ganancias_pid.forEach((ganancia) => {
        const valor = fuente && typeof fuente === 'object' && Object.hasOwn(fuente, ganancia) ? fuente[ganancia] : undefined;
        if (es_numero(valor)) destino[eje][ganancia] = redondear_pid(limitar(valor, 0, limite_pid(eje, ganancia)));
      });
    });
  }

  // Al cambiar de máquina: vuelven los ejes del dron grande y "Sin enviar". Si la nueva es un v1m, su respuesta a
  // pid_leer (o su próximo "pid") vuelve a poner sus ejes
  function restablecer_ejes_pid() {
    ejes_pid = [...ejes_pid_clasicos];
    ejes_pid_del_dron = false;
    valores_pid_enviados = null;
    ejes_pid.forEach((eje) => { valores_pid[eje] ??= structuredClone(valores_pid_base[eje]); });
    if (!ejes_pid.includes(eje_pid_actual)) eje_pid_actual = ejes_pid[0];
    construir_pestanas_pid();
    document.getElementById('nota_pid').textContent = texto_nota_pid;
    mostrar_respuesta(respuesta_pid, '', false);
    pintar_pid();
  }

  function limite_pid(eje, ganancia) {
    const del_dron = ejes_pid_del_dron ? limites_pid_dron[eje]?.[ganancia] : undefined;
    return del_dron ?? limites_pid_html[ganancia].maximo;
  }

  function eje_modificado(eje) {
    if (!valores_pid_enviados?.[eje]) return true;
    return ganancias_pid.some((ganancia) => valores_pid[eje][ganancia] !== valores_pid_enviados[eje][ganancia]);
  }

  // Deslizadores y campos con los topes del eje elegido. En los ejes "nivel_*" ki y kd quedan fijos en 0
  function aplicar_limites_pid() {
    ganancias_pid.forEach((ganancia) => {
      const maximo = limite_pid(eje_pid_actual, ganancia);
      const paso = ejes_pid_del_dron ? String(10 ** -decimales_pid) : limites_pid_html[ganancia].paso;
      for (const control of [document.getElementById(`rango_${ganancia}`), document.getElementById(`numero_${ganancia}`)]) {
        control.max = String(maximo);
        control.step = paso;
        control.disabled = maximo === 0;
      }
    });
  }

  function construir_pestanas_pid() {
    pestanas_pid_contenedor.replaceChildren(...ejes_pid.map((eje) => {
      const pestana = document.createElement('button');
      pestana.type = 'button';
      pestana.className = 'pestana_pid';
      pestana.setAttribute('role', 'tab');
      pestana.setAttribute('aria-controls', 'panel_pid');
      pestana.dataset.eje = eje;
      pestana.textContent = nombres_ejes_pid[eje] ?? eje;
      return pestana;
    }));
    pestanas_pid = pestanas_pid_contenedor.querySelectorAll('.pestana_pid');
    pestanas_pid.forEach(conectar_pestana_pid);
  }

  // Los ejes que manda el dron pasan a ser los del panel
  function cambiar_ejes_pid(ejes) {
    ejes_pid = ejes.filter(eje_pid_conocido);
    ejes_pid_del_dron = true;
    ejes_pid.forEach((eje) => {
      if (!Object.hasOwn(valores_pid, eje)) valores_pid[eje] = structuredClone(valores_pid_dron_base[eje] ?? { kp: 0, ki: 0, kd: 0 });
    });
    if (!ejes_pid.includes(eje_pid_actual)) eje_pid_actual = ejes_pid[0];
    construir_pestanas_pid();
    document.getElementById('nota_pid').textContent = ejes.some((eje) => eje.startsWith('nivel_'))
      ? 'Ejes del dron: alabeo, cabeceo y guiñada son el lazo de velocidad (°/s); "nivel" es el lazo de ángulo y solo usa Kp. Sube las ganancias en pasos pequeños, con el dron sujeto.'
      : texto_nota_pid;
    registrar(`PID: el dron usa los ejes ${ejes.map((eje) => nombres_ejes_pid[eje] ?? eje).join(', ')}.`);
  }

  function pintar_pid() {
    aplicar_limites_pid();
    ganancias_pid.forEach((ganancia) => {
      const rango = document.getElementById(`rango_${ganancia}`);
      const numero = document.getElementById(`numero_${ganancia}`);
      rango.value = valores_pid[eje_pid_actual][ganancia];
      if (numero !== document.activeElement) numero.value = valores_pid[eje_pid_actual][ganancia];
      if (Number(rango.max) > Number(rango.min)) pintar_relleno(rango);
      else rango.style.setProperty('--relleno', '0%');
    });
    pestanas_pid.forEach((pestana) => {
      const activa = pestana.dataset.eje === eje_pid_actual;
      pestana.classList.toggle('pestana_pid_activa', activa);
      pestana.setAttribute('aria-selected', String(activa));
      pestana.tabIndex = activa ? 0 : -1;
      pestana.classList.toggle('esta_modificada', valores_pid_enviados !== null && eje_modificado(pestana.dataset.eje));
    });
    tabla_pid_cuerpo.replaceChildren(...ejes_pid.map((eje) => {
      const fila = document.createElement('tr');
      fila.classList.toggle('esta_activa', eje === eje_pid_actual);
      fila.classList.toggle('esta_modificada', valores_pid_enviados !== null && eje_modificado(eje));
      const nombre = document.createElement('td');
      nombre.textContent = nombres_ejes_pid[eje] ?? eje;
      fila.append(nombre, ...ganancias_pid.map((ganancia) => {
        const celda = document.createElement('td');
        celda.textContent = valores_pid[eje][ganancia].toFixed(ejes_pid_del_dron ? decimales_pid : 3);
        return celda;
      }));
      return fila;
    }));
    const sincronizado = valores_pid_enviados !== null && !ejes_pid.some(eje_modificado);
    estado_pid.textContent = sincronizado ? 'Sincronizado' : valores_pid_enviados ? 'Cambios sin enviar' : 'Sin enviar';
    estado_pid.classList.toggle('esta_sincronizado', sincronizado);
  }

  // Los topes se leen al momento: cambian si el dron manda otros ejes
  function cambiar_ganancia(ganancia, valor) {
    if (!es_numero(valor)) return;
    valores_pid[eje_pid_actual][ganancia] = redondear_pid(limitar(valor, 0, limite_pid(eje_pid_actual, ganancia)));
    guardar_preferencia(clave_pid, valores_pid);
    pintar_pid();
  }

  ganancias_pid.forEach((ganancia) => {
    const rango = document.getElementById(`rango_${ganancia}`);
    const numero = document.getElementById(`numero_${ganancia}`);
    rango.addEventListener('input', () => cambiar_ganancia(ganancia, Number(rango.value)));
    numero.addEventListener('input', () => {
      if (numero.value !== '') cambiar_ganancia(ganancia, Number(numero.value));
    });
    // Al salir del campo se muestra el valor ya limitado al rango
    numero.addEventListener('blur', () => { numero.value = valores_pid[eje_pid_actual][ganancia]; });
  });

  function conectar_pestana_pid(pestana) {
    pestana.addEventListener('click', () => {
      eje_pid_actual = pestana.dataset.eje;
      pintar_pid();
    });
    // Flechas izquierda y derecha entre pestañas (patrón ARIA de tablist)
    pestana.addEventListener('keydown', (evento) => {
      if (evento.key !== 'ArrowRight' && evento.key !== 'ArrowLeft') return;
      evento.preventDefault();
      evento.stopPropagation();
      const indice = ejes_pid.indexOf(eje_pid_actual);
      const siguiente = (indice + (evento.key === 'ArrowRight' ? 1 : -1) + ejes_pid.length) % ejes_pid.length;
      eje_pid_actual = ejes_pid[siguiente];
      pintar_pid();
      pestanas_pid[siguiente].focus();
    });
  }
  pestanas_pid.forEach(conectar_pestana_pid);

  function mostrar_respuesta(elemento, texto, es_error) {
    elemento.hidden = !texto;
    elemento.textContent = texto;
    elemento.classList.toggle('esta_error', Boolean(es_error));
  }

  boton_enviar_pid.addEventListener('click', () => {
    // Solo los ejes actuales: al v1m no se le manda "altitud" ni al dron grande "nivel_*"
    const pid = Object.fromEntries(ejes_pid.map((eje) => [eje, { ...valores_pid[eje] }]));
    if (!enviar_comando('pid', { pid })) return;
    valores_pid_enviados = structuredClone(pid);
    if (ejes_pid_del_dron) mostrar_respuesta(respuesta_pid, 'Enviado. Esperando la respuesta del dron…', false);
    pintar_pid();
  });

  boton_leer_pid.addEventListener('click', () => enviar_comando('pid_leer'));

  boton_restablecer_pid.addEventListener('click', () => {
    const base = (ejes_pid_del_dron ? valores_pid_dron_base : valores_pid_base)[eje_pid_actual] ?? { kp: 0, ki: 0, kd: 0 };
    valores_pid[eje_pid_actual] = { ...base };
    guardar_preferencia(clave_pid, valores_pid);
    pintar_pid();
    registrar(`PID de ${(nombres_ejes_pid[eje_pid_actual] ?? eje_pid_actual).toLowerCase()} restablecido a los valores de referencia.`);
  });

  // Lo que manda el dron es lo que tiene aplicado: queda como referencia de "enviado".
  // v1m: "guardado" (true = aplicado y en NVS) y "error" (una ganancia fuera de rango: no aplicó NADA).
  // Con error se conservan los cambios del panel para corregirlos; sin error, los valores del dron pasan al panel.
  function recibir_pid(mensaje) {
    const pid = mensaje.pid;
    // Solo ejes de la lista blanca (R9A-09): una clave "__proto__" del JSON del dron es propia del objeto, y usarla
    // como nombre de propiedad (valores_pid[eje]) llegaba a Object.prototype y a "Enviar PID"
    // R10A-03: un eje en null es uno que el dron tiene pero cuyas ganancias no son finitas (la API lo reenvía así en vez
    // de tirar el mensaje): la pestaña se conserva con los valores del panel y se avisa
    const eje_valido = (eje) => pid[eje] && typeof pid[eje] === 'object'
      && ganancias_pid.every((ganancia) => Object.hasOwn(pid[eje], ganancia) && es_numero(pid[eje][ganancia]));
    const ejes_dron = Object.keys(pid).filter((eje) => eje_pid_conocido(eje) && (pid[eje] === null || eje_valido(eje)));
    const ejes_sin_valor = ejes_dron.filter((eje) => pid[eje] === null);
    const distintos = ejes_dron.length !== ejes_pid.length || ejes_dron.some((eje) => !ejes_pid.includes(eje));
    if (ejes_dron.length && distintos) cambiar_ejes_pid(ejes_dron);
    const aplicados = structuredClone(valores_pid);
    copiar_pid(pid, aplicados);
    const error = typeof mensaje.error === 'string' && mensaje.error ? mensaje.error : null;
    if (!error) copiar_pid(pid, valores_pid);
    valores_pid_enviados = aplicados;
    guardar_preferencia(clave_pid, valores_pid);
    pintar_pid();
    if (ejes_sin_valor.length) {
      registrar(`PID: el dron mandó ${ejes_sin_valor.map((eje) => nombres_ejes_pid[eje] ?? eje).join(', ')} sin valores válidos; se conservan los del panel.`, 'error');
    }
    if (error) {
      mostrar_respuesta(respuesta_pid, `Error del dron: ${error}. No se aplicó ningún cambio.`, true);
      registrar(`PID rechazado por el dron: ${error}.`, 'error');
    } else if (mensaje.guardado === true) {
      mostrar_respuesta(respuesta_pid, 'Guardado en el dron (queda aunque se reinicie).', false);
      registrar('PID aplicado y guardado en el dron.');
    } else {
      if ('guardado' in mensaje) mostrar_respuesta(respuesta_pid, 'Valores leídos del dron.', false);
      registrar('PID recibido del dron.');
    }
  }

  // ===== Banco: probar un motor =====
  // Mantener pulsado = repetir la orden cada segundo. El dron apaga el motor solo a los 3 s si deja de llegar,
  // así que soltar, perder el foco o perder el enlace nunca deja un motor girando
  let prueba_motor = null;           // { maquina, motor, temporizador } mientras se mantiene
  const nombre_motor = { 1: 'M1 (atrás-der.)', 2: 'M2 (frente-der.)', 3: 'M3 (atrás-izq.)', 4: 'M4 (frente-izq.)' };

  function us_prueba() {
    return Math.round(limitar(Number(rango_us_prueba.value), us_motor_parado, us_prueba_tope));
  }

  function motor_elegido() {
    return Number(document.querySelector('input[name="motor_prueba"]:checked')?.value ?? 1);
  }

  function mandar_prueba(us) {
    return enviar_api({ tipo: 'comando', action: 'probar_motor', machine: prueba_motor.maquina, motor: prueba_motor.motor, us });
  }

  function iniciar_prueba_motor() {
    if (boton_probar_motor.disabled || prueba_motor) return;
    prueba_motor = { maquina: maquina_actual, motor: motor_elegido(), temporizador: null };
    if (!mandar_prueba(us_prueba())) {
      registrar('Probar motor: sin enlace con la API.', 'error');
      prueba_motor = null;
      return;
    }
    prueba_motor.temporizador = setInterval(() => mandar_prueba(us_prueba()), periodo_prueba_motor_ms);
    boton_probar_motor.classList.add('esta_presionado');
    boton_probar_motor.textContent = `Girando ${nombre_motor[prueba_motor.motor]} · suelta para parar`;
    registrar(`Probando ${nombre_motor[prueba_motor.motor]} a ${us_prueba()} µs.`, 'envio');
  }

  // parar_ya: manda 1000 µs al soltar. El PARO no lo necesita (ya corta todos los motores)
  function detener_prueba_motor(parar_ya) {
    if (!prueba_motor) return;
    clearInterval(prueba_motor.temporizador);
    if (parar_ya) mandar_prueba(us_motor_parado);
    registrar(`${nombre_motor[prueba_motor.motor]} detenido.`);
    prueba_motor = null;
    boton_probar_motor.classList.remove('esta_presionado');
    boton_probar_motor.textContent = 'Mantén pulsado para girar el motor';
  }

  boton_probar_motor.addEventListener('pointerdown', (evento) => {
    if (boton_probar_motor.disabled) return;
    try { boton_probar_motor.setPointerCapture(evento.pointerId); } catch (error) { /* sin captura: pointerup igual llega */ }
    iniciar_prueba_motor();
  });
  ['pointerup', 'pointercancel', 'lostpointercapture'].forEach((nombre) => {
    boton_probar_motor.addEventListener(nombre, () => detener_prueba_motor(true));
  });
  // Teclado: mantener Enter (la barra espaciadora es el PARO)
  boton_probar_motor.addEventListener('keydown', (evento) => {
    if (evento.key !== 'Enter') return;
    evento.preventDefault();
    if (!evento.repeat) iniciar_prueba_motor();
  });
  boton_probar_motor.addEventListener('keyup', (evento) => { if (evento.key === 'Enter') detener_prueba_motor(true); });
  boton_probar_motor.addEventListener('blur', () => detener_prueba_motor(true));
  // Sin menú contextual con pulsación larga en el teléfono (cortaría el "mantener")
  boton_probar_motor.addEventListener('contextmenu', (evento) => evento.preventDefault());

  rango_us_prueba.addEventListener('input', () => {
    pintar_relleno(rango_us_prueba);
    valor_us_prueba.textContent = `${us_prueba()} µs`;
  });

  // ===== Banco: calibración de ESC (guiada, nunca automática) =====
  // null = sin iniciar · 'max' = máximo enviado · 'min' = mínimo enviado. 'fin' la cierra y vuelve a null
  let paso_calibracion = null;
  let texto_calibracion = 'Sin iniciar';
  const orden_calibracion = ['max', 'min', 'fin'];

  function refrescar_calibracion(disponible) {
    const confirmado = confirmar_sin_helices.checked;
    boton_calibrar_max.disabled = !disponible || !confirmado || paso_calibracion !== null;
    boton_calibrar_min.disabled = !disponible || paso_calibracion !== 'max';
    boton_calibrar_fin.disabled = !disponible || paso_calibracion !== 'min';
    boton_cancelar_calibracion.disabled = !api_autenticada || paso_calibracion === null;
    const actual = paso_calibracion === null ? (confirmado ? 'max' : null) : orden_calibracion[orden_calibracion.indexOf(paso_calibracion) + 1];
    Object.entries(pasos_calibracion).forEach(([paso, elemento]) => {
      elemento.classList.toggle('esta_actual', paso === actual);
      elemento.classList.toggle('esta_hecho', paso_calibracion !== null && orden_calibracion.indexOf(paso) <= orden_calibracion.indexOf(paso_calibracion));
    });
    estado_calibracion.textContent = texto_calibracion;
    estado_calibracion.classList.toggle('esta_sincronizado', texto_calibracion === 'Terminada');
  }

  function reiniciar_calibracion() {
    if (paso_calibracion !== null) texto_calibracion = 'Interrumpida';
    paso_calibracion = null;
    confirmar_sin_helices.checked = false;
    refrescar_calibracion(false);
  }

  function enviar_paso_calibracion(paso) {
    // El máximo se manda con la batería de los motores DESCONECTADA (se conecta después, con los ESC ya
    // en 2000 µs). Sin ADC de batería el dron no puede comprobarlo: exige que el usuario lo confirme
    // con "bateria_desconectada": true (PROTOCOLO.md, calibrar_esc, R3F-04)
    const campos = { paso };
    if (paso === 'max') {
      if (!window.confirm('¿La batería de los motores está DESCONECTADA y el dron sin hélices? Los ESC recibirán 2000 µs; conecta la batería solo cuando el registro lo indique.')) return;
      campos.bateria_desconectada = true;
    }
    if (!enviar_comando('calibrar_esc', campos)) return;
    if (paso === 'fin') {
      paso_calibracion = null;
      texto_calibracion = 'Terminada';
      confirmar_sin_helices.checked = false;
      registrar('Calibración terminada. Desconecta la batería antes de tocar el dron.');
    } else {
      paso_calibracion = paso;
      texto_calibracion = paso === 'max' ? 'Máximo enviado' : 'Mínimo enviado';
      registrar(paso === 'max'
        ? 'ESC a 2000 µs. Conecta ahora la batería y espera los pitidos del máximo.'
        : 'ESC a 1000 µs. Espera los pitidos de confirmación y luego termina.');
    }
    refrescar_mandos();
  }

  confirmar_sin_helices.addEventListener('change', refrescar_mandos);
  confirmar_sin_helices_motor.addEventListener('change', refrescar_mandos);
  boton_calibrar_max.addEventListener('click', () => enviar_paso_calibracion('max'));
  boton_calibrar_min.addEventListener('click', () => enviar_paso_calibracion('min'));
  boton_calibrar_fin.addEventListener('click', () => enviar_paso_calibracion('fin'));
  boton_cancelar_calibracion.addEventListener('click', () => {
    if (!enviar_comando('calibrar_esc', { paso: 'fin' })) return;
    reiniciar_calibracion();
    texto_calibracion = 'Cancelada';
    refrescar_mandos();
  });

  // ===== Banco: tabla de empuje (4 motores x 8 pulsos, gramos) =====
  const campos_empuje = [];         // campos_empuje[motor][punto]

  function construir_tabla_empuje() {
    const borrador = leer_preferencia(clave_empuje);
    tabla_empuje_cuerpo.replaceChildren(...Array.from({ length: numero_motores }, (_, motor) => {
      const fila = document.createElement('tr');
      const nombre = document.createElement('th');
      nombre.scope = 'row';
      nombre.textContent = `M${motor + 1}`;
      campos_empuje[motor] = empuje_us.map((us, punto) => {
        const campo = document.createElement('input');
        campo.type = 'number';
        campo.min = '0';
        campo.max = String(empuje_maximo_g);
        campo.step = '0.1';
        campo.inputMode = 'decimal';
        campo.autocomplete = 'off';
        campo.className = 'campo_entrada campo_numero campo_empuje';
        campo.id = `empuje_m${motor + 1}_${us}`;
        campo.setAttribute('aria-label', `Gramos de M${motor + 1} a ${us} µs`);
        const guardado = borrador?.[motor]?.[punto];
        if (es_numero(guardado)) campo.value = guardado;
        campo.addEventListener('input', () => {
          campo.classList.remove('campo_entrada_invalido');
          guardar_preferencia(clave_empuje, campos_empuje.map((campos) => campos.map((otro) => (otro.value === '' ? null : Number(otro.value)))));
        });
        return campo;
      });
      fila.append(nombre, ...campos_empuje[motor].map((campo) => {
        const celda = document.createElement('td');
        celda.append(campo);
        return celda;
      }));
      return fila;
    }));
  }

  // Devuelve la tabla en gramos (1 decimal) o null si hay celdas vacías o fuera de rango (quedan marcadas)
  function leer_tabla_empuje() {
    let valida = true;
    const tabla = campos_empuje.map((campos) => campos.map((campo) => {
      const valor = campo.value === '' ? NaN : Number(campo.value);
      const correcto = Number.isFinite(valor) && valor >= 0 && valor <= empuje_maximo_g;
      campo.classList.toggle('campo_entrada_invalido', !correcto);
      if (!correcto) valida = false;
      return correcto ? Math.round(valor * 10) / 10 : null;
    }));
    return valida ? tabla : null;
  }

  boton_guardar_empuje.addEventListener('click', () => {
    const tabla = leer_tabla_empuje();
    if (!tabla) {
      mostrar_respuesta(respuesta_empuje, `Revisa las celdas en rojo: las 32 deben tener gramos entre 0 y ${empuje_maximo_g}.`, true);
      return;
    }
    if (!enviar_comando('empuje_guardar', { tabla_empuje: tabla })) return;
    mostrar_respuesta(respuesta_empuje, 'Enviada. Esperando la respuesta del dron…', false);
  });

  boton_leer_empuje.addEventListener('click', () => enviar_comando('empuje_leer'));

  function recibir_empuje(mensaje) {
    const gramos = mensaje.gramos;
    const forma_correcta = Array.isArray(gramos) && gramos.length === numero_motores
      && gramos.every((fila) => Array.isArray(fila) && fila.length === empuje_us.length && fila.every(es_numero));
    if (forma_correcta) {
      gramos.forEach((fila, motor) => fila.forEach((valor, punto) => {
        campos_empuje[motor][punto].value = valor;
        campos_empuje[motor][punto].classList.remove('campo_entrada_invalido');
      }));
      guardar_preferencia(clave_empuje, gramos);
    }
    const mismos_puntos = !Array.isArray(mensaje.us) || mensaje.us.join() === empuje_us.join();
    estado_empuje.textContent = mensaje.valida ? 'Tabla válida' : 'Sin tabla (lineal)';
    estado_empuje.classList.toggle('esta_sincronizado', Boolean(mensaje.valida));
    const comun = es_numero(mensaje.comun_g) ? ` Empuje común máximo: ${mensaje.comun_g.toFixed(0)} g por motor.` : '';
    const aviso_puntos = mismos_puntos ? '' : ` Ojo: el dron usa otros pulsos (${mensaje.us.join(', ')} µs).`;
    const error = typeof mensaje.error === 'string' && mensaje.error ? mensaje.error : null;
    if (error) {
      mostrar_respuesta(respuesta_empuje, `Error del dron: ${error}.${aviso_puntos}`, true);
      registrar(`Tabla de empuje rechazada: ${error}.`, 'error');
    } else if (mensaje.guardado === true) {
      mostrar_respuesta(respuesta_empuje, `Guardada en el dron.${comun}${aviso_puntos}`, false);
      registrar('Tabla de empuje guardada en el dron.');
    } else {
      mostrar_respuesta(respuesta_empuje, `Leída del dron.${comun}${aviso_puntos}`, !mismos_puntos);
      registrar('Tabla de empuje recibida del dron.');
    }
  }

  boton_limpiar_registro.addEventListener('click', vaciar_registro);

  // ===== Arranque =====
  vaciar_registro();
  construir_tabla_empuje();
  document.querySelectorAll('.deslizador').forEach(pintar_relleno);
  establecer_modo(modo_actual);
  establecer_armado(false);
  pintar_pid();
  pintar_ejes(calcular_ejes());
  registrar(`Sesión iniciada como ${sesion.nombre || 'Usuario'}.`);
  if (typeof iniciar_mapa_vivo === 'function') {
    try {
      mapa_vivo = iniciar_mapa_vivo({
        leer_estado: () => ({ enlace: api_autenticada, armado, maquina: maquina_actual, admite_mision: dron_admite('iniciar_mision') }),
        enviar_comando,
        registrar,
      });
    } catch (error) {
      console.error('mapa_vivo: no arrancó', error);
    }
  }
  cargar_maquinas();
  enlace_api.conectar();
  setInterval(ciclo_movimiento, periodo_movimiento_ms);
  setInterval(() => {
    refrescar_estado_enlace();
    revisar_video();
  }, 1000);
}
