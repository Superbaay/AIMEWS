// Redirección de las carpetas viejas del panel (nombres mal escritos: machine_shetings, user_shetings,
// ingineer_log) a las corregidas. Conserva ?consulta y #fragmento, EXCEPTO un #sesion=<token>: un enlace
// externo a la carpeta vieja con el token de otra persona llegaría a la nueva con referrer del mismo sitio
// y main.js lo aceptaría (login CSRF, auditoría R2A-07). Quien de verdad usa la sesión en memoria navega
// por los enlaces del panel, que ya apuntan a las carpetas nuevas.
// Va en archivo aparte porque la CSP del sitio no deja correr scripts en línea. Uso:
// <script src="../redirigir_carpeta.js" data-destino="../machine_settings/index.html"></script>
(() => {
  const destino = document.currentScript && document.currentScript.dataset.destino;
  if (!destino) return;
  const fragmento = location.hash.startsWith('#sesion=') ? '' : location.hash;
  location.replace(destino + location.search + fragmento);
})();
