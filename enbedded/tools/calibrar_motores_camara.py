"""Prueba de motores con la webcam: qué motor gira, dónde está y a qué velocidad relativa.

Para cada motor (1..4) manda "probar_motor" por el WebSocket del panel (/ws, modo banco, desarmado)
mientras graba video + audio de la webcam con ffmpeg. Luego:
  - VIDEO: compara cada cuadro con la foto de antes de girar; donde más cambia (campana borrosa,
    cables que vibran) está el motor que giró -> se compara con la posición esperada (pines.h).
  - AUDIO: busca el tono que aparece con el motor y sube con el acelerador. Entre motores con el
    mismo comando, la razón entre tonos es la razón entre velocidades (sirve aunque no se sepa qué
    armónico es). La velocidad absoluta se estima con --polos (tono = rpm/60 * pares de polos).

Límite medido el 30-nov con la webcam de 30 fps: con la exposición de interior la campana de un motor
sin hélice gira tan rápido que sale borrosa de forma pareja en cada cuadro, así que el VIDEO casi no
distingue qué motor gira (la posición no quedó verificada). El AUDIO sí: arranque y tono por motor.
Para la posición, una tira de cinta en cada campana o una cámara de más fps.

Por qué no se mide la velocidad con la imagen: a 30 fps se ven como mucho 15 vueltas/s y un motor
sin hélice gira a cientos de vueltas/s: la imagen sólo da un giro falso (aliasing).

Uso:
    python enbedded/tools/calibrar_motores_camara.py --login        # pide usuario/clave una vez (24 h)
    python enbedded/tools/calibrar_motores_camara.py --us 1150 1250 1350
SEGURIDAD: sin hélices o con el dron sujeto. Tope del firmware: 1500 us, 3 s por orden.
"""
import argparse
import getpass
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import urllib.request
from pathlib import Path

import numpy as np

ruta_token = Path(tempfile.gettempdir()) / "samati_token_banco.txt"
# Posición de cada ESC según enbedded/Dron/main/pines.h (frente = arriba de la imagen)
posiciones = {1: "atrás-derecha", 2: "frente-derecha", 3: "atrás-izquierda", 4: "frente-izquierda"}
giro_esperado = {1: "CW", 2: "CCW", 3: "CCW", 4: "CW"}


# ---------------------------------------------------------------------------
#  API
# ---------------------------------------------------------------------------
def login(api):
    usuario = input("Usuario del panel: ").strip()
    clave = getpass.getpass("Contraseña: ")
    cuerpo = urllib.parse.urlencode({"username": usuario, "password": clave}).encode()
    with urllib.request.urlopen(urllib.request.Request(api + "/token", data=cuerpo), timeout=10) as r:
        token = json.loads(r.read())
    token = token.get("access_token", token) if isinstance(token, dict) else token
    ruta_token.write_text(token, encoding="utf-8")
    print(f"Token guardado en {ruta_token} (vale 24 h)")


def leer_token():
    token = os.environ.get("SAMATI_TOKEN") or (ruta_token.read_text(encoding="utf-8").strip()
                                               if ruta_token.exists() else "")
    if not token:
        sys.exit("Falta el token: corre primero con --login")
    return token


def drones_conectados(api, token):
    req = urllib.request.Request(api + "/ws/drones", headers={"Authorization": "Bearer " + token})
    with urllib.request.urlopen(req, timeout=10) as r:
        return json.loads(r.read())


def buscar(dato, clave):
    """Primer dict que tenga esa clave dentro de un mensaje (la telemetría viene anidada)."""
    if isinstance(dato, dict):
        if clave in dato:
            return dato
        for v in dato.values():
            encontrado = buscar(v, clave)
            if encontrado is not None:
                return encontrado
    elif isinstance(dato, list):
        for v in dato:
            encontrado = buscar(v, clave)
            if encontrado is not None:
                return encontrado
    return None


class panel:
    """WebSocket /ws del panel en un hilo: guarda el último estado de vuelo y las respuestas."""

    def __init__(self, api, token, maquina):
        from websockets.sync.client import connect
        url = api.replace("http", "ws", 1) + "/ws"
        self.ws = connect(url, open_timeout=10)
        self.maquina = maquina
        self.vuelo = None
        self.respuestas = []
        self.motores_vistos = []        # (t, motores_us) durante la prueba
        self.ws.send(json.dumps({"token": token, "machine": maquina}))
        threading.Thread(target=self.leer, daemon=True).start()

    def leer(self):
        try:
            for texto in self.ws:
                try:
                    msg = json.loads(texto)
                except ValueError:
                    continue
                if msg.get("message") == "Unauthorized":
                    print("La API rechazó el token: corre --login otra vez")
                vuelo = buscar(msg, "motores_us")
                if vuelo is not None:
                    self.vuelo = vuelo
                    self.motores_vistos.append((time.monotonic(), list(vuelo["motores_us"])))
                if msg.get("tipo") == "comando":
                    self.respuestas.append(msg)
        except Exception:
            pass

    def comando(self, accion, **datos):
        self.ws.send(json.dumps({"tipo": "comando", "action": accion, "machine": self.maquina, **datos}))

    def esperar_estado(self, limite_s=8):
        fin = time.monotonic() + limite_s
        while self.vuelo is None and time.monotonic() < fin:
            time.sleep(0.1)
        return self.vuelo


# ---------------------------------------------------------------------------
#  Grabación
# ---------------------------------------------------------------------------
def grabar(destino, segundos, camara, microfono):
    """Arranca ffmpeg (sin ventana): MJPEG sin recomprimir + audio PCM."""
    return subprocess.Popen(
        ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "dshow", "-vcodec", "mjpeg",
         "-video_size", "1280x720", "-framerate", "30", "-i", f"video={camara}:audio={microfono}",
         "-t", str(segundos), "-c:v", "copy", "-c:a", "pcm_s16le", str(destino)],
        stdin=subprocess.DEVNULL, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def cuadros_gris(video, ancho=320, alto=180):
    crudo = subprocess.run(["ffmpeg", "-loglevel", "error", "-i", str(video), "-vf", f"scale={ancho}:{alto}",
                            "-f", "rawvideo", "-pix_fmt", "gray", "-"], capture_output=True, check=True).stdout
    return np.frombuffer(crudo, np.uint8).reshape(-1, alto, ancho).astype(np.float32), 30.0


def audio_mono(video, fs=44100):
    crudo = subprocess.run(["ffmpeg", "-loglevel", "error", "-i", str(video), "-vn", "-ac", "1", "-ar", str(fs),
                            "-f", "s16le", "-"], capture_output=True, check=True).stdout
    return np.frombuffer(crudo, np.int16).astype(np.float32) / 32768.0, fs


# ---------------------------------------------------------------------------
#  Análisis (una sola grabación continua: la cámara abre una vez y su exposición automática se
#  asienta; cada cuadro se divide entre su brillo medio para que un cambio de exposición no
#  parezca movimiento)
# ---------------------------------------------------------------------------
def tramo(cuadros, fps, t0, t1):
    return cuadros[max(0, int(t0 * fps)):max(int(t0 * fps) + 1, int(t1 * fps))]


def mapa_movimiento(cuadros, fps, t_cmd):
    ref = np.median(tramo(cuadros, fps, t_cmd - 1.0, t_cmd - 0.1), axis=0)
    giro = tramo(cuadros, fps, t_cmd + 0.8, t_cmd + 2.8)
    return np.abs(giro - ref).mean(axis=0)


def centro_movimiento(diff):
    umbral = np.percentile(diff, 99.7)
    ys, xs = np.nonzero(diff >= umbral)
    if len(xs) == 0:
        return None
    pesos = diff[ys, xs]
    return float(np.average(xs, weights=pesos)) / diff.shape[1], float(np.average(ys, weights=pesos)) / diff.shape[0]


def espectro(senal, fs, t0, t1):
    trozo = senal[max(0, int(t0 * fs)):int(t1 * fs)]
    n = 1 << 14
    if len(trozo) < n:
        return None, None
    ventanas = [trozo[i:i + n] for i in range(0, len(trozo) - n + 1, n // 4)]
    p = np.mean([np.abs(np.fft.rfft(v * np.hanning(n))) ** 2 for v in ventanas], axis=0)
    return np.fft.rfftfreq(n, 1 / fs), p


def tono_motor(senal, fs, t_cmd, f_min=60, f_max=6000):
    """Pico que más crece respecto a los 1.5 s previos (dB) y los 3 picos siguientes."""
    f, p_giro = espectro(senal, fs, t_cmd + 0.8, t_cmd + 2.8)
    _, p_base = espectro(senal, fs, t_cmd - 1.6, t_cmd - 0.1)
    if f is None or p_base is None:
        return None, 0.0, []
    banda = (f >= f_min) & (f <= f_max)
    fb = f[banda]
    ganancia = 10 * np.log10((p_giro[banda] + 1e-12) / (p_base[banda] + 1e-12))
    orden = np.argsort(ganancia)[::-1]
    picos = []
    for k in orden:
        if all(abs(fb[k] - fp) > 20 for fp, _ in picos):
            picos.append((float(fb[k]), float(ganancia[k])))
        if len(picos) == 4:
            break
    return picos[0][0], picos[0][1], picos


def cuadrante(cx, cy, centro):
    lado = "derecha" if cx > centro[0] else "izquierda"
    altura = "frente" if cy < centro[1] else "atrás"     # frente = arriba de la imagen (las pinzas)
    return f"{altura}-{lado}"


# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--api", default=os.environ.get("SAMATI_API_URL", "http://127.0.0.1:8001"))
    ap.add_argument("--login", action="store_true")
    ap.add_argument("--maquina", default=None, help="por defecto, el único dron conectado")
    ap.add_argument("--motores", type=int, nargs="+", default=[1, 2, 3, 4])
    ap.add_argument("--us", type=int, nargs="+", default=[1150, 1250, 1350])
    ap.add_argument("--polos", type=int, default=14, help="imanes del motor (2212: 14)")
    ap.add_argument("--camara", default="GENERAL WEBCAM")
    ap.add_argument("--microfono", default="Micrófono (GENERAL WEBCAM)")
    ap.add_argument("--salida", default=str(Path(tempfile.gettempdir()) / "samati_motores"))
    ap.add_argument("--solo-analizar", action="store_true", help="reusa grabacion.mkv de --salida")
    args = ap.parse_args()
    if args.login:
        return login(args.api)
    if any(not 1000 <= u <= 1500 for u in args.us):
        sys.exit("--us entre 1000 y 1500 (tope del firmware)")
    salida = Path(args.salida)
    salida.mkdir(parents=True, exist_ok=True)
    video = salida / "grabacion.mkv"
    asentar_s, ciclo_s, retraso_ffmpeg_s = 4.0, 5.5, 0.4

    if not args.solo_analizar:
        token = leer_token()
        maquina = args.maquina
        if maquina is None:
            drones = drones_conectados(args.api, token)
            nombres = [d.get("name") or d.get("machine") for d in drones] if isinstance(drones, list) else list(drones)
            if len(nombres) != 1:
                sys.exit(f"Elige --maquina; conectados: {nombres}")
            maquina = nombres[0]
        p = panel(args.api, token, maquina)
        vuelo = p.esperar_estado()
        if vuelo is None:
            sys.exit("El dron no manda telemetría: ¿está conectado?")
        if vuelo.get("estado") != "DESARMADO":
            sys.exit(f"El dron está {vuelo.get('estado')}: tiene que estar DESARMADO")
        if vuelo.get("modo") != "banco":
            p.comando("modo", modo="banco")
            time.sleep(1.5)
            if (p.vuelo or {}).get("modo") != "banco":
                sys.exit(f"No pasó a modo banco: {p.respuestas[-1:] or p.vuelo}")
        pruebas = [(m, us) for us in args.us for m in args.motores]
        duracion = asentar_s + len(pruebas) * ciclo_s + 1.0
        print(f"Dron {maquina} en banco. {len(pruebas)} pruebas, {duracion:.0f} s de grabación.")
        proc = grabar(video, duracion, args.camara, args.microfono)
        t_video0 = time.monotonic() + retraso_ffmpeg_s
        time.sleep(asentar_s)
        registro = []
        for m, us in pruebas:
            print(f"  M{m} ({posiciones[m]}) a {us} us…", flush=True)
            p.motores_vistos.clear()
            t_cmd = time.monotonic() - t_video0
            p.comando("probar_motor", motor=m, us=us)
            time.sleep(ciclo_s)
            vistos = [mu for _, mu in p.motores_vistos if any(v > 1000 for v in mu)]
            registro.append({"motor": m, "us": us, "t_cmd": round(t_cmd, 3), "motores_us": vistos[:2],
                             "respuesta": (p.respuestas[-1:] or [{}])[0].get("api_response")})
        (salida / "registro.json").write_text(json.dumps(registro, indent=1, ensure_ascii=False), encoding="utf-8")
        try:
            proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.terminate()

    registro = json.loads((salida / "registro.json").read_text(encoding="utf-8"))
    cuadros, fps = cuadros_gris(video)
    cuadros = cuadros / cuadros.mean(axis=(1, 2), keepdims=True) * 128.0
    senal, fs = audio_mono(video)
    resultados = []
    for r in registro:
        diff = mapa_movimiento(cuadros, fps, r["t_cmd"])
        frec, gan, picos = tono_motor(senal, fs, r["t_cmd"])
        res = {**r, "centro": centro_movimiento(diff), "mov_max": float(diff.max()),
               "mov_p99": float(np.percentile(diff, 99)), "tono_hz": frec, "tono_db": gan, "picos": picos}
        resultados.append(res)
        mapa = (255 * np.clip(diff / max(1e-6, np.percentile(diff, 99.9)), 0, 1)).astype(np.uint8)
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "gray",
                        "-s", f"{diff.shape[1]}x{diff.shape[0]}", "-i", "-",
                        str(salida / f"mov_m{r['motor']}_{r['us']}.png")], input=mapa.tobytes(), check=True)
    for us in sorted({r["us"] for r in resultados}):
        grupo = [r for r in resultados if r["us"] == us]
        centros = [r["centro"] for r in grupo if r["centro"]]
        centro_dron = ((float(np.mean([c[0] for c in centros])), float(np.mean([c[1] for c in centros])))
                       if len(centros) >= 4 else (0.5, 0.5))
        for r in grupo:
            r["visto_en"] = cuadrante(*r["centro"], centro_dron) if r["centro"] else "sin movimiento"
    for r in resultados:
        r["esperado"] = posiciones[r["motor"]]
        r["rpm_estimada"] = round(r["tono_hz"] * 60 / (args.polos / 2)) if r["tono_hz"] else None
    (salida / "resultados.json").write_text(json.dumps(resultados, indent=1, ensure_ascii=False), encoding="utf-8")
    print(f"\n{'M':>2} {'us':>5} {'esperado':>17} {'visto en':>17} {'mov':>6} {'tono Hz':>8} {'dB':>5}  picos")
    for r in resultados:
        ok = "OK" if r["visto_en"] == r["esperado"] else "<-- revisar"
        picos = " ".join(f"{f:.0f}({g:.0f})" for f, g in r["picos"][1:])
        print(f"{r['motor']:>2} {r['us']:>5} {r['esperado']:>17} {r['visto_en']:>17} {r['mov_p99']:6.1f} "
              f"{(r['tono_hz'] or 0):8.1f} {r['tono_db']:5.1f}  {picos}  {ok}")
    print(f"\nArchivos en {salida}")


if __name__ == "__main__":
    main()
