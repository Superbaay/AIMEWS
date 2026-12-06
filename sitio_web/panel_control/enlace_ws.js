// Cliente WebSocket hacia /ws de la API, compartido por el Home del panel y Control_dron.
// Depende de sesion_panel.js (pedir_api, que sale del panel con un 401, y avisar_recargar_pagina) y de logica_panel.js
// (clasificar_cierre_ws).
// Cada página pone sus textos de registro y su estado del enlace en las funciones al_*; aquí solo vive el socket,
// la reconexión y el rechazo de la sesión.
//
// El navegador no permite cabeceras en WebSocket: el JWT va en el primer mensaje ({"token": "..."}), no en la URL,
// así no queda escrito en los registros del servidor ni en el historial.
//
// crear_enlace_ws({ url, token, al_conectar, al_abrir, al_mensaje, al_mensaje_invalido, al_cerrar, al_rechazo, al_sin_permiso,
//                   al_reintento, al_sin_sesion, al_rechazo_persistente })
//   token                  texto o función que lo devuelve. Las páginas pasan token_de_la_pagina (sesion_panel.js): se
//                          lee al abrir CADA socket, así una reconexión no vuelve a mandar un token que otra pestaña ya
//                          reemplazó (cambio de contraseña o nuevo inicio de sesión, R7A-13). null = no hay token que
//                          mandar: el enlace se detiene sin reintentar
//   al_conectar()          justo después de crear un socket nuevo
//   al_abrir()             socket abierto y token ya enviado
//   al_mensaje(mensaje)    cada mensaje de texto ya convertido de JSON
//   al_mensaje_invalido()  el mensaje no era JSON (o al_mensaje lanzó un error)
//   al_cerrar(evento)      el socket se cerró, antes de decidir si se reintenta
//   al_rechazo()           la API cerró con 1008 / "Unauthorized": se comprueba la sesión por HTTP antes de decidir
//   al_sin_permiso()       el token sirve pero el rol no alcanza para /ws: no se reintenta y la sesión NO se cierra
//                          (antes cualquier 1008 sacaba al login, también a un rol 3 que solo abría el Home)
//   al_reintento(espera_ms) se volverá a conectar tras espera_ms
//   al_sin_sesion()        al abrir no había token para esta página (otra pestaña cambió de usuario o cerró la sesión):
//                          el enlace se detiene y sesion_panel.js ya pidió recargar
//   al_rechazo_persistente() la API rechazó el enlace max_rechazos_seguidos veces aunque el token sirve por HTTP: se deja
//                          de reintentar (antes reconectaba cada 1 s para siempre) y se pide recargar la página
// Devuelve { conectar(), enviar(objeto) → bool, marcar_rechazada(motivo), estado, rechazada, sin_permiso }
//   estado es socket.readyState (WebSocket.CONNECTING, OPEN, CLOSING o CLOSED) o null si aún no hay socket.
// Ruta HTTP barata que exige el mismo rol que /ws (verify_role_Depends_4): 401 = token inválido, 403 = rol insuficiente
const ruta_verificar_sesion_ws = '/ws/drones';
// Rechazos seguidos (1008 / "Unauthorized" con la sesión válida por HTTP) antes de rendirse y pedir recargar
const max_rechazos_seguidos = 3;

// La API aceptó el token: "Password received" (drone_ws_rt.panel_auth) o cualquier mensaje con "tipo" (telemetría,
// estado de drones, respuestas a comandos), que solo recibe un panel ya autenticado
function es_sesion_aceptada(mensaje) {
  if (!mensaje || typeof mensaje !== 'object') return false;
  return mensaje.message === 'Password received' || typeof mensaje.tipo === 'string';
}

function crear_enlace_ws({ url, token, al_conectar, al_abrir, al_mensaje, al_mensaje_invalido, al_cerrar, al_rechazo, al_sin_permiso,
  al_reintento, al_sin_sesion, al_rechazo_persistente }) {
  let socket = null;
  let sesion_rechazada = false;
  let motivo_rechazo = '';
  let sin_permiso = false;
  let intentos_reconexion = 0;
  let temporizador_reconexion = null;
  let rechazos_seguidos = 0;
  // Detenido para siempre (sin token para esta página o rechazos que no se arreglan solos): solo recargar lo reanuda
  let detenido = false;

  function conectar() {
    clearTimeout(temporizador_reconexion);
    if (sesion_rechazada || detenido) return;
    if (socket && socket.readyState <= WebSocket.OPEN) return;

    const socket_nuevo = new WebSocket(url);
    socket = socket_nuevo;
    al_conectar?.();

    socket_nuevo.addEventListener('open', () => {
      // El token se lee AHORA, no al cargar la página (R7A-13). El contador de reintentos ya no se reinicia aquí sino
      // con el primer mensaje aceptado: un socket que abre y la API rechaza no debe reintentar cada 1 s
      const token_envio = typeof token === 'function' ? token() : token;
      if (!token_envio) {
        detenido = true;
        sesion_rechazada = true;
        socket_nuevo.close(1000);
        al_sin_sesion?.();
        return;
      }
      socket_nuevo.send(JSON.stringify({ token: token_envio }));
      al_abrir?.();
    });

    socket_nuevo.addEventListener('message', (evento) => {
      let mensaje = null;
      try {
        mensaje = JSON.parse(evento.data);
        al_mensaje(mensaje);
      } catch (error) {
        al_mensaje_invalido?.();
      }
      // Solo un mensaje de sesión aceptada reinicia los contadores (R8A-04). La API manda SIEMPRE, antes de leer el
      // token, "WebSocket connection established" y "please send a password": antes cualquier mensaje los reiniciaba
      // y un token que solo el /ws rechaza reconectaba cada 1 s para siempre sin llegar a max_rechazos_seguidos
      if (!sesion_rechazada && es_sesion_aceptada(mensaje)) {
        intentos_reconexion = 0;
        rechazos_seguidos = 0;
      }
    });

    socket_nuevo.addEventListener('close', (evento) => {
      al_cerrar?.(evento);
      if (detenido) return;
      const decision = clasificar_cierre_ws({ codigo: evento.code, motivo: motivo_rechazo || evento.reason, rechazada: sesion_rechazada });
      if (decision === 'sin_permiso') {
        marcar_sin_permiso();
        return;
      }
      if (decision === 'verificar_sesion') {
        // Mientras se comprueba no se reconecta; un 401 de pedir_api ya manda al login
        sesion_rechazada = true;
        al_rechazo?.();
        verificar_sesion();
        return;
      }
      programar_reintento();
    });
  }

  function programar_reintento() {
    const espera_ms = Math.min(30000, 1000 * 2 ** intentos_reconexion);
    intentos_reconexion += 1;
    al_reintento?.(espera_ms);
    temporizador_reconexion = setTimeout(conectar, espera_ms);
  }

  function marcar_sin_permiso() {
    sesion_rechazada = true;
    sin_permiso = true;
    al_sin_permiso?.();
  }

  async function verificar_sesion() {
    try {
      await pedir_api(ruta_verificar_sesion_ws);
    } catch (error) {
      if (error.message === 'sesion_invalida') return;       // 401: pedir_api ya cerró la sesión
      if (error.estado === 403) { marcar_sin_permiso(); return; }
      // Sin red o error del servidor: no se sabe, se reintenta como cualquier corte
    }
    // El token y el rol sirven por HTTP: el rechazo fue pasajero (p. ej. la API reiniciando)... salvo que se repita.
    // Antes se reintentaba sin fin: con un token que solo el /ws rechaza, el enlace quedaba muerto sin decir nada
    rechazos_seguidos += 1;
    if (rechazos_seguidos >= max_rechazos_seguidos) {
      detenido = true;
      al_rechazo_persistente?.();
      if (typeof avisar_recargar_pagina === 'function') {
        avisar_recargar_pagina('La API rechaza el enlace en vivo de esta pestaña. Recarga la página para volver a conectar.');
      }
      return;
    }
    sesion_rechazada = false;
    motivo_rechazo = '';
    programar_reintento();
  }

  function enviar(mensaje) {
    if (!socket || socket.readyState !== WebSocket.OPEN) return false;
    socket.send(JSON.stringify(mensaje));
    return true;
  }

  return {
    conectar,
    enviar,
    // La API respondió "Unauthorized", "Role insuficiente" o "WebSocket error…": el próximo cierre no reintenta sin comprobar
    marcar_rechazada(motivo = '') { sesion_rechazada = true; motivo_rechazo = motivo; },
    get estado() { return socket ? socket.readyState : null; },
    get rechazada() { return sesion_rechazada; },
    get sin_permiso() { return sin_permiso; },
    get detenido() { return detenido; },
  };
}
