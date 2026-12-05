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
"""
import functools
import http.client
import http.server
import os
import re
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
nombres_prohibidos = re.compile(r"secret|deploy_key|credential|password|token", re.IGNORECASE)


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
        # ":" = flujo alterno de NTFS (::$DATA) o unidad; "." o espacio al final = alias de Windows
        if ":" in parte or parte.endswith((".", " ")) or parte.startswith("."):
            return True
        if "\x00" in parte:
            return True
    if not partes:
        return False
    nombre = partes[-1].lower()
    extension = os.path.splitext(nombre)[1]
    if extension in extensiones_prohibidas or nombres_prohibidos.search(nombre) or nombre.endswith("~"):
        return True
    if extension in extensiones_solo_terceros and partes[0].lower() not in carpetas_terceros:
        return True
    return False


class manejador_sin_cache(http.server.SimpleHTTPRequestHandler):
    # Sin esto una conexión que no manda nada (o manda el cuerpo byte a byte) retiene un hilo para siempre
    timeout = timeout_conexion_s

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
            self.send_error(error.codigo, error.mensaje)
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
        if not os.path.isfile(ruta):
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
