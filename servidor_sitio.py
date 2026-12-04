"""Servidor estático de sitio_web sin caché (Cloudflare y el navegador siempre piden la versión actual)."""
import functools
import http.client
import http.server
import os
import re
import shutil
import sys

carpeta = sys.argv[1]
puerto = int(sys.argv[2]) if len(sys.argv) > 2 else 5500

# Rutas de la API que el túnel (~/.cloudflared/samati_web.yml) NO manda a :8001 y por eso llegan aquí:
# se reenvían a la API local tal cual (método, cabeceras, cuerpo y respuesta, incluido CORS).
api_local = ("127.0.0.1", 8001)
rutas_api = re.compile(r"^/(mapa|mission_plans|missions|alerts|escritor|salud)(/|\?|$)")
cabeceras_salto = {"connection", "keep-alive", "proxy-authenticate", "proxy-authorization", "te", "trailers",
                   "transfer-encoding", "upgrade", "host", "content-length"}


class manejador_sin_cache(http.server.SimpleHTTPRequestHandler):
    def redirigir_a_https(self):
        # Cloudflare avisa el esquema original; con http el login falla por CORS, así que se manda a https
        if self.headers.get("X-Forwarded-Proto") != "http":
            return False
        self.send_response(301)
        self.send_header("Location", f"https://{self.headers.get('Host', '')}{self.path}")
        self.send_header("Content-Length", "0")
        self.end_headers()
        return True

    def reenviar_a_api(self):
        """Reenvía la petición a la API local. True si la ruta es de la API (ya respondida)."""
        if not rutas_api.match(self.path):
            return False
        largo = int(self.headers.get("Content-Length") or 0)
        cuerpo = self.rfile.read(largo) if largo > 0 else None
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
        if self.headers.get("Range") and self.enviar_rango():
            return
        super().do_GET()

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
        if not self.redirigir_a_https() and not self.reenviar_a_api():
            super().do_HEAD()

    def end_headers(self):
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()


servidor = http.server.ThreadingHTTPServer(("127.0.0.1", puerto), functools.partial(manejador_sin_cache, directory=carpeta))
print(f"Sirviendo {carpeta} en http://127.0.0.1:{puerto} sin caché", flush=True)
servidor.serve_forever()
