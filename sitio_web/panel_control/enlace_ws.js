// Cliente WebSocket hacia /ws de la API, compartido por el Home del panel y Control_dron.
// Depende de sesion_panel.js (pedir_api, que sale del panel con un 401) y de logica_panel.js (clasificar_cierre_ws).
// Cada página pone sus textos de registro y su estado del enlace en las funciones al_*; aquí solo vive el socket,
// la reconexión y el rechazo de la sesión.
//
// El navegador no permite cabeceras en WebSocket: el JWT va en el primer mensaje ({"token": "..."}), no en la URL,
// así no queda escrito en los registros del servidor ni en el historial.
//
// crear_enlace_ws({ url, token, al_conectar, al_abrir, al_mensaje, al_mensaje_invalido, al_cerrar, al_rechazo, al_sin_permiso, al_reintento })
//   al_conectar()          justo después de crear un socket nuevo
//   al_abrir()             socket abierto y token ya enviado
//   al_mensaje(mensaje)    cada mensaje de texto ya convertido de JSON
//   al_mensaje_invalido()  el mensaje no era JSON (o al_mensaje lanzó un error)
//   al_cerrar(evento)      el socket se cerró, antes de decidir si se reintenta
//   al_rechazo()           la API cerró con 1008 / "Unauthorized": se comprueba la sesión por HTTP antes de decidir
//   al_sin_permiso()       el token sirve pero el rol no alcanza para /ws: no se reintenta y la sesión NO se cierra
//                          (antes cualquier 1008 sacaba al login, también a un rol 3 que solo abría el Home)
//   al_reintento(espera_ms) se volverá a conectar tras espera_ms
// Devuelve { conectar(), enviar(objeto) → bool, marcar_rechazada(motivo), estado, rechazada, sin_permiso }
//   estado es socket.readyState (WebSocket.CONNECTING, OPEN, CLOSING o CLOSED) o null si aún no hay socket.
// Ruta HTTP barata que exige el mismo rol que /ws (verify_role_Depends_4): 401 = token inválido, 403 = rol insuficiente
const ruta_verificar_sesion_ws = '/ws/drones';

function crear_enlace_ws({ url, token, al_conectar, al_abrir, al_mensaje, al_mensaje_invalido, al_cerrar, al_rechazo, al_sin_permiso, al_reintento }) {
  let socket = null;
  let sesion_rechazada = false;
  let motivo_rechazo = '';
  let sin_permiso = false;
  let intentos_reconexion = 0;
  let temporizador_reconexion = null;

  function conectar() {
    clearTimeout(temporizador_reconexion);
    if (sesion_rechazada) return;
    if (socket && socket.readyState <= WebSocket.OPEN) return;

    const socket_nuevo = new WebSocket(url);
    socket = socket_nuevo;
    al_conectar?.();

    socket_nuevo.addEventListener('open', () => {
      intentos_reconexion = 0;
      socket_nuevo.send(JSON.stringify({ token }));
      al_abrir?.();
    });

    socket_nuevo.addEventListener('message', (evento) => {
      try {
        al_mensaje(JSON.parse(evento.data));
      } catch (error) {
        al_mensaje_invalido?.();
      }
    });

    socket_nuevo.addEventListener('close', (evento) => {
      al_cerrar?.(evento);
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
    // El token y el rol sirven por HTTP: el rechazo fue pasajero (p. ej. la API reiniciando)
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
  };
}
