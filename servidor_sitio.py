"""Servidor estático de sitio_web sin caché (Cloudflare y el navegador siempre piden la versión actual).

Uso: python servidor_sitio.py <carpeta> [puerto]   (el lanzador usa sitio_web y 5500)

Endurecido tras la auditoría R1 (lote L3):
    - Cuerpo máximo cuerpo_max_bytes por Content-Length, leído en trozos; 400 si el largo no es un
      número o es negativo, 413 si pasa del máximo. Los cuerpos chunked se decodifican con el
      mismo tope (antes llegaban vacíos a la API).
    - timeout por conexión (una conexión lenta no retiene un hilo para siempre) y como mucho
      max_conexiones atendidas a la vez.
    - Sin listado de carpetas (404) y sin servir archivos sensibles (ocultos, claves, código Python,
      copias de respaldo, alias de Windows como "index.html::$DATA" o "INDEX.HTML.").
    - La redirección a https solo usa hosts de la lista blanca (antes copiaba la cabecera Host).
    - Cabeceras nosniff, X-Frame-Options y Referrer-Policy en todo lo que sirve.

Auditoría R7 (R7A-02, R7A-11, R7A-12):
    - Nunca se abren nombres de dispositivo de Windows (CON, PRN, AUX, NUL, COM0-9, LPT0-9, CONIN$,
      CONOUT$, CLOCK$, con o sin extensión, en cualquier carpeta): antes GET /COM8 abría el puerto serie de
      la placa, sin login y desde Internet. Tampoco nombres cortos 8.3 (con "~").
    - Lista BLANCA de extensiones (extensiones_sitio y, solo bajo vendor/ y mapas/, extensiones_terceros)
      en vez de solo la lista negra, que se saltaba con el nombre corto (GUIDE_~1.EXC) o en español
      (credenciales_dron.json).
    - Antes de abrir: la ruta real (os.path.realpath) está dentro de la carpeta, es un archivo regular y su
      nombre real coincide con el pedido (un alias 8.3 o un enlace no cuela).
    - Plazo TOTAL para leer cada petición (cabeceras y cuerpo, plazo_peticion_s): antes el timeout era por
      lectura y 64 conexiones mandando un byte cada 25 s dejaban el sitio sin servicio.
"""
import functools
import http.client
import http.server
import os
import re
import socket
import sys
import threading
import urllib.parse

# Rutas de la API que el túnel (~/.cloudflared/samati_web.yml) NO manda a :8001 y por eso llegan aquí:
# se reenvían a la API local tal cual (método, cabeceras, cuerpo y respuesta, incluido CORS).
api_local = ("127.0.0.1", 8001)
rutas_api = re.compile(r"^/(mapa|mission_plans|missions|alerts|escritor|salud)(/|\?|$)")
cabeceras_salto = {"connection", "keep-alive", "proxy-authenticate", "proxy-authorization", "te", "trailers",
                   "transfer-encoding", "upgrade", "host", "content-length"}
# Lo más grande que manda el panel por aquí es un plan de misión (JSON de pocos KB)
cuerpo_max_bytes = 10 * 1024 * 1024
timeout_conexion_s = 30
# Plazo total para recibir una petición completa (línea, cabeceras y cuerpo) (R7A-12)
plazo_peticion_s = 30.0
max_conexiones = 64
# Hosts a los que se redirige a https. SAMATI_SITIO_HOSTS (separados por coma) la cambia
hosts_permitidos = {h.strip().lower() for h in os.environ.get(
    "SAMATI_SITIO_HOSTS", "api.superbaay.dev,superbaay.dev,www.superbaay.dev").split(",") if h.strip()}
cabeceras_seguridad = {
    "X-Content-Type-Options": "nosniff",
    # SAMEORIGIN y no DENY: el panel puede usar iframes de sus propias páginas
    "X-Frame-Options": "SAMEORIGIN",
    # Hacia otros sitios solo se manda el origen, nunca la ruta completa del panel
    "Referrer-Policy": "strict-origin-when-cross-origin",
}
# Archivos que nunca se sirven aunque alguien los deje dentro de la carpeta del sitio
extensiones_prohibidas = {".py", ".pyc", ".pyw", ".pyo", ".bak", ".old", ".orig", ".tmp", ".swp", ".log",
                          ".pem", ".key", ".crt", ".p12", ".pfx", ".env", ".ini", ".cfg", ".conf",
                          ".db", ".sqlite", ".excalidraw", ".bat", ".ps1", ".sh", ".exe", ".zip", ".7z"}
# .txt y .md solo bajo vendor/ y mapas/ (licencias de las librerías y del mapa)
extensiones_solo_terceros = {".txt", ".md"}
carpetas_terceros = ("vendor", "mapas")
nombres_prohibidos = re.compile(r"secret|deploy_key|credential|credencial|password|contrase|clave|token",
                               re.IGNORECASE)
# Lista blanca (R7A-11): solo esto se sirve. Lo de terceros (licencias, mapa, fuentes, sprites, source maps)
# solo bajo carpetas_terceros, igual que antes .txt y .md
extensiones_sitio = {".html", ".htm", ".js", ".mjs", ".css", ".png", ".jpg", ".jpeg", ".webp", ".gif", ".svg",
                     ".ico"}
extensiones_terceros = {".json", ".txt", ".md", ".map", ".pbf", ".pmtiles", ".woff", ".woff2", ".ttf", ".otf", ""}
# Nombres de dispositivo DOS (R7A-02): Windows los reconoce en cualquier carpeta y con cualquier extensión
# ("COM8.html", "nul.txt"); los superíndices ¹²³ también valen para COM y LPT
dispositivos_windows = re.compile(r"^(con|prn|aux|nul|com[0-9¹²³]|lpt[0-9¹²³]|conin\$|conout\$|clock\$)$",
                                  re.IGNORECASE)


def es_dispositivo(parte: str) -> bool:
    """El componente es un nombre de dispositivo de Windows: lo que va antes del primer "." (o ":"),
    sin espacios al final, comparado sin mayúsculas."""
    base = re.split(r"[.:]", parte, maxsplit=1)[0].rstrip(" ")
    return bool(dispositivos_windows.match(base))


class cuerpo_invalido(Exception):
    def __init__(self, codigo: int, mensaje: str):
        super().__init__(mensaje)
        self.codigo = codigo
        self.mensaje = mensaje


def ruta_prohibida(ruta_url: str) -> bool:
    """True si la ruta pedida apunta a algo que no se debe servir. Se revisa la ruta de la URL
    ya decodificada (%2e, %5c...) componente por componente."""
    ruta = urllib.parse.unquote(ruta_url.split("?", 1)[0].split("#", 1)[0]).replace("\\", "/")
    partes = [p for p in ruta.split("/") if p]
    for parte in partes:
        # ":" = flujo alterno de NTFS (::$DATA) o unidad; "." o espacio al final = alias de Windows;
        # "~" = nombre corto 8.3 (R7A-11); nombre de dispositivo (R7A-02)
        if ":" in parte or parte.endswith((".", " ")) or parte.startswith(".") or "~" in parte:
            return True
        if "\x00" in parte or es_dispositivo(parte):
            return True
    if not partes:
        return False
    nombre = partes[-1].lower()
    extension = os.path.splitext(nombre)[1]
    if extension in extensiones_prohibidas or nombres_prohibidos.search(nombre):
        return True
    if extension in extensiones_solo_terceros and partes[0].lower() not in carpetas_terceros:
        return True
    #Sin extensión puede ser una carpeta (se revisa en send_head con el disco); con extensión, lista blanca
    if extension and extension not in extensiones_sitio and not (
            extension in extensiones_terceros and partes[0].lower() in carpetas_terceros):
        return True
    return False


def archivo_servible(carpeta: str, ruta_local: str) -> bool:
    """Revisión con el disco, después de ruta_prohibida (que ya descartó dispositivos sin tocar el disco):
    la ruta real está dentro de la carpeta, es un archivo regular, su nombre real es el pedido (no un
    alias 8.3) y su extensión está en la lista blanca para esa carpeta."""
    raiz = os.path.normcase(os.path.realpath(carpeta))
    real = os.path.realpath(ruta_local)
    if os.path.commonpath([raiz, os.path.normcase(real)]) != raiz or not os.path.isfile(real):
        return False
    if os.path.normcase(os.path.basename(real)) != os.path.normcase(os.path.basename(ruta_local)):
        return False
    relativa = os.path.relpath(real, os.path.realpath(carpeta)).replace(os.sep, "/")
    primera = relativa.split("/", 1)[0].lower()
    extension = os.path.splitext(relativa)[1].lower()
    if extension in extensiones_sitio:
        return True
    return extension in extensiones_terceros and primera in carpetas_terceros and "/" in relativa


class manejador_sin_cache(http.server.SimpleHTTPRequestHandler):
    # Sin esto una conexión que no manda nada (o manda el cuerpo byte a byte) retiene un hilo para siempre
    timeout = timeout_conexion_s

    def handle_one_request(self):
        """Plazo total para recibir la petición (R7A-12): un vigía corta el socket si a los plazo_peticion_s
        todavía se está leyendo (cabeceras o cuerpo). La respuesta (un .pmtiles grande por datos móviles)
        no entra en el plazo: en cuanto se empieza a responder, el vigía ya no corta."""
        self.candado_plazo = threading.Lock()
        self.leyendo, self.cortada = True, False
        vigia = threading.Timer(plazo_peticion_s, self.cortar_si_sigue_leyendo)
        vigia.daemon = True
        vigia.start()
        try:
            super().handle_one_request()
        except OSError:
            if not self.cortada:
                raise
            self.close_connection = True
        finally:
            vigia.cancel()

    def cortar_si_sigue_leyendo(self):
        with self.candado_plazo:
            if not self.leyendo:
                return
            self.cortada = True
        self.close_connection = True
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass

    def termino_de_leer(self):
        with self.candado_plazo:
            self.leyendo = False
        return not self.cortada

    def send_response_only(self, code, message=None):
        if not self.termino_de_leer():
            raise ConnectionAbortedError("petición cortada por el plazo")
        super().send_response_only(code, message)

    def send_head(self):
        """GET/HEAD de archivos: solo un archivo regular de la lista blanca dentro de la carpeta (R7A-02/11).
        ruta_prohibida ya corrió (sin tocar el disco); aquí se revisa con el disco antes de abrir."""
        ruta = self.translate_path(self.path)
        if os.path.isdir(ruta):
            #La carpeta se resuelve a su index.html (o a la redirección con "/"): eso lo hace la base;
            #list_directory ya responde 404
            indice = os.path.join(ruta, "index.html")
            if self.path.split("?", 1)[0].split("#", 1)[0].endswith("/") and not archivo_servible(self.directory, indice):
                self.send_error(404)
                return None
            return super().send_head()
        if not archivo_servible(self.directory, ruta):
            self.send_error(404)
            return None
        return super().send_head()

    def redirigir_a_https(self):
        # Cloudflare avisa el esquema original; con http el login falla por CORS, así que se manda a https.
        # Solo a hosts conocidos: copiar la cabecera Host permitía redirigir a cualquier dominio
        if self.headers.get("X-Forwarded-Proto") != "http":
            return False
        host = (self.headers.get("Host") or "").strip().lower()
        if host not in hosts_permitidos:
            self.send_error(400, "Host no permitido")
            return True
        self.send_response(301)
        self.send_header("Location", f"https://{host}{self.path}")
        self.send_header("Content-Length", "0")
        self.end_headers()
        return True

    def leer_cuerpo(self) -> bytes | None:
        """Cuerpo de la petición con tope de cuerpo_max_bytes, leído en trozos (antes rfile.read(largo)
        reservaba de golpe todo el Content-Length declarado). Lanza cuerpo_invalido."""
        if "chunked" in (self.headers.get("Transfer-Encoding") or "").lower():
            return self.leer_chunked()
        texto = self.headers.get("Content-Length")
        if texto is None or texto.strip() == "":
            return None
        try:
            largo = int(texto)
        except ValueError:
            raise cuerpo_invalido(400, "Content-Length inválido") from None
        if largo < 0:
            raise cuerpo_invalido(400, "Content-Length inválido")
        if largo > cuerpo_max_bytes:
            raise cuerpo_invalido(413, "Cuerpo demasiado grande")
        if largo == 0:
            return None
        trozos, restante = [], largo
        while restante > 0:
            trozo = self.rfile.read(min(65536, restante))
            if not trozo:
                raise cuerpo_invalido(400, "Cuerpo incompleto")
            trozos.append(trozo)
            restante -= len(trozo)
        return b"".join(trozos)

    def leer_chunked(self) -> bytes:
        """Decodifica Transfer-Encoding: chunked (antes el cuerpo llegaba vacío a la API)."""
        trozos, total = [], 0
        while True:
            linea = self.rfile.readline(1024)
            if not linea.endswith(b"\n"):
                raise cuerpo_invalido(400, "Chunk inválido")
            try:
                tam = int(linea.split(b";", 1)[0].strip(), 16)
            except ValueError:
                raise cuerpo_invalido(400, "Chunk inválido") from None
            if tam < 0:
                raise cuerpo_invalido(400, "Chunk inválido")
            if tam == 0:
                # Trailers opcionales hasta la línea vacía
                for _ in range(100):
                    final = self.rfile.readline(8192)
                    if final in (b"\r\n", b"\n", b""):
                        break
                return b"".join(trozos)
            total += tam
            if total > cuerpo_max_bytes:
                raise cuerpo_invalido(413, "Cuerpo demasiado grande")
            restante = tam
            while restante > 0:
                trozo = self.rfile.read(min(65536, restante))
                if not trozo:
                    raise cuerpo_invalido(400, "Cuerpo incompleto")
                trozos.append(trozo)
                restante -= len(trozo)
            if self.rfile.readline(8) not in (b"\r\n", b"\n"):
                raise cuerpo_invalido(400, "Chunk inválido")

    def reenviar_a_api(self):
        """Reenvía la petición a la API local. True si la ruta es de la API (ya respondida)."""
        if not rutas_api.match(self.path):
            return False
        try:
            cuerpo = self.leer_cuerpo()
        except cuerpo_invalido as error:
            self.close_connection = True
            if not self.cortada:
                self.send_error(error.codigo, error.mensaje)
            return True
        #Cuerpo completo: desde aquí el vigía del plazo ya no corta (la espera a la API tiene su timeout)
        if not self.termino_de_leer():
            return True
        cabeceras = {k: v for k, v in self.headers.items() if k.lower() not in cabeceras_salto}
        cabeceras["X-Forwarded-For"] = self.headers.get("X-Forwarded-For", self.client_address[0])
        conexion = http.client.HTTPConnection(*api_local, timeout=30)
        try:
            conexion.request(self.command, self.path, body=cuerpo, headers=cabeceras)
            respuesta = conexion.getresponse()
            datos = respuesta.read()
        except OSError as error:
            mensaje = f'{{"detail": "La API local no responde ({type(error).__name__})"}}'.encode()
            self.send_response(502)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(mensaje)))
            self.end_headers()
            self.wfile.write(mensaje)
            return True
        finally:
            conexion.close()
        self.send_response_only(respuesta.status, respuesta.reason)
        for clave, valor in respuesta.getheaders():
            if clave.lower() not in cabeceras_salto:
                self.send_header(clave, valor)
        self.send_header("Content-Length", str(len(datos)))
        http.server.BaseHTTPRequestHandler.end_headers(self)   # sin no-store: lo decide la API
        if self.command != "HEAD":
            self.wfile.write(datos)
        self.log_request(respuesta.status)
        return True

    def do_POST(self):
        if not self.reenviar_a_api():
            self.send_error(405)

    do_PUT = do_PATCH = do_DELETE = do_POST

    def do_OPTIONS(self):
        if not self.reenviar_a_api():
            self.send_error(405)

    def do_GET(self):
        if self.redirigir_a_https():
            return
        if self.reenviar_a_api():
            return
        if ruta_prohibida(self.path):
            self.send_error(404)
            return
        if self.headers.get("Range") and self.enviar_rango():
            return
        super().do_GET()

    def list_directory(self, path):
        # Sin listado de carpetas: cualquier archivo olvidado en sitio_web quedaba enumerable
        self.send_error(404)
        return None

    def enviar_rango(self):
        """Peticiones por rangos (Range: bytes=a-b): PMTiles lee el mapa a trozos, solo las teselas
        de la zona visible, en vez de bajar el .pmtiles entero (78 MB). SimpleHTTPRequestHandler
        ignora Range y manda todo con 200, y entonces el mapa se queda sin fondo.
        Devuelve False si no aplica (carpeta, archivo inexistente o varios rangos): GET normal."""
        ruta = self.translate_path(self.path)
        if not archivo_servible(self.directory, ruta):
            return False
        pedido = re.fullmatch(r"\s*bytes=(\d*)-(\d*)\s*", self.headers["Range"])
        if not pedido or pedido.group(1) == pedido.group(2) == "":
            return False
        tamano = os.path.getsize(ruta)
        inicio_txt, fin_txt = pedido.groups()
        if inicio_txt == "":                      # bytes=-N: los últimos N bytes
            inicio, fin = max(0, tamano - int(fin_txt)), tamano - 1
        else:
            inicio = int(inicio_txt)
            fin = min(int(fin_txt), tamano - 1) if fin_txt else tamano - 1
        if inicio >= tamano or inicio > fin:
            self.send_response(416)
            self.send_header("Content-Range", f"bytes */{tamano}")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return True
        largo = fin - inicio + 1
        self.send_response(206)
        self.send_header("Content-Type", self.guess_type(ruta))
        self.send_header("Content-Range", f"bytes {inicio}-{fin}/{tamano}")
        self.send_header("Content-Length", str(largo))
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Expose-Headers", "Content-Range, Content-Length, ETag")
        self.end_headers()
        with open(ruta, "rb") as archivo:
            archivo.seek(inicio)
            restante = largo
            while restante > 0:
                trozo = archivo.read(min(65536, restante))
                if not trozo:
                    break
                self.wfile.write(trozo)
                restante -= len(trozo)
        return True

    def do_HEAD(self):
        if self.redirigir_a_https() or self.reenviar_a_api():
            return
        if ruta_prohibida(self.path):
            self.send_error(404)
            return
        super().do_HEAD()

    def end_headers(self):
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Cache-Control", "no-store")
        for clave, valor in cabeceras_seguridad.items():
            self.send_header(clave, valor)
        super().end_headers()


class servidor_limitado(http.server.ThreadingHTTPServer):
    """ThreadingHTTPServer crea un hilo por conexión sin límite; aquí como mucho max_conexiones a la
    vez (las demás esperan en la cola del socket en vez de agotar memoria)."""
    daemon_threads = True

    def __init__(self, *args, **kwargs):
        self.cupos = threading.BoundedSemaphore(max_conexiones)
        super().__init__(*args, **kwargs)

    def process_request(self, request, client_address):
        self.cupos.acquire()
        try:
            super().process_request(request, client_address)
        except BaseException:
            self.cupos.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.cupos.release()


def crear_servidor(carpeta: str, puerto: int, host: str = "127.0.0.1") -> servidor_limitado:
    return servidor_limitado((host, puerto), functools.partial(manejador_sin_cache, directory=carpeta))


def main(argv: list[str]):
    carpeta = argv[1]
    puerto = int(argv[2]) if len(argv) > 2 else 5500
    servidor = crear_servidor(carpeta, puerto)
    print(f"Sirviendo {carpeta} en http://127.0.0.1:{puerto} sin caché", flush=True)
    servidor.serve_forever()


if __name__ == "__main__":
    main(sys.argv)
