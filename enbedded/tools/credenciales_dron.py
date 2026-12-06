"""Credenciales del dron fuera del .bin (PROTOCOLO.md §6, partición NVS "cred").

Las contraseñas viven en una carpeta PRIVADA fuera del repo (por defecto
Documents/SAMATI/credenciales_dron/credenciales.json) y llegan al dron solo por USB.

    python credenciales_dron.py importar      toma SSID/contraseñas de sdkconfig.defaults.local y deja
                                             vacías ahí las contraseñas (el .bin ya no las lleva)
    python credenciales_dron.py rotar        contraseña nueva de la máquina: la guarda en credenciales.json
                                             (pendiente), en la base (bcrypt + token_version+1, los tokens
                                             viejos dejan de valer) y la confirma en el archivo. Base "SAMATI"
                                             salvo --base; pide escribir el nombre de la base (o --confirmar)
    python credenciales_dron.py generar      arma cred.bin (nvs_partition_gen de ESP-IDF)
    python credenciales_dron.py grabar COMx  graba cred.bin en 0x820000 (la placa por USB)

Nunca imprime contraseñas. El dron con la clave vieja deja de conectarse al rotar hasta que se le
graba cred.bin (y, si su firmware es anterior a la partición cred, el firmware nuevo con idf.py flash).
"""
import argparse
import csv
import json
import os
import re
import secrets
import subprocess
import sys
import tempfile
from pathlib import Path

DRON = Path(__file__).resolve().parent.parent / "Dron"
LOCAL = DRON / "sdkconfig.defaults.local"
PRIVADO = Path(os.environ.get("SAMATI_CRED_DIR") or Path.home() / "Documents" / "SAMATI" / "credenciales_dron")
IDF = Path(os.environ.get("IDF_PATH") or r"C:\Espressif\frameworks\esp-idf-v6.0.3")
IDF_PY = Path(os.environ.get("IDF_PYTHON") or Path.home() / ".espressif" / "python_env" / "idf6.0_py3.12_env" / "Scripts" / "python.exe")
OFFSET, TAM = "0x820000", "0x6000"
CLAVES = {"CONFIG_DRON_WIFI_SSID": "wifi_ssid", "CONFIG_DRON_WIFI_PASSWORD": "wifi_pass",
          "CONFIG_DRON_WIFI_SSID_2": "wifi_ssid2", "CONFIG_DRON_WIFI_PASSWORD_2": "wifi_pass2",
          "CONFIG_DRON_MACHINE_NAME": "maquina", "CONFIG_DRON_MACHINE_PASSWORD": "maq_pass"}
SECRETAS = ("CONFIG_DRON_WIFI_PASSWORD", "CONFIG_DRON_WIFI_PASSWORD_2", "CONFIG_DRON_MACHINE_PASSWORD")
patron = re.compile(r'^(CONFIG_DRON_[A-Z0-9_]+)="(.*)"\s*$')


def archivo() -> Path:
    return PRIVADO / "credenciales.json"


def leer() -> dict:
    return json.loads(archivo().read_text(encoding="utf-8")) if archivo().is_file() else {}


def guardar(datos: dict):
    """Escritura atómica (R8A-05): un archivo temporal en la misma carpeta y os.replace. Una caída a mitad de
    escribir ya no trunca credenciales.json (que también guarda las claves WiFi)."""
    PRIVADO.mkdir(parents=True, exist_ok=True)
    fd, temporal = tempfile.mkstemp(prefix=".credenciales_", suffix=".tmp", dir=PRIVADO)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(json.dumps(datos, indent=2, ensure_ascii=False))
            f.flush()
            os.fsync(f.fileno())
        os.replace(temporal, archivo())
    except BaseException:
        Path(temporal).unlink(missing_ok=True)
        raise


def importar(_):
    datos, lineas = leer(), LOCAL.read_text(encoding="utf-8").splitlines()
    salida = []
    for linea in lineas:
        m = patron.match(linea)
        if m and m.group(1) in CLAVES:
            if m.group(2):
                datos[CLAVES[m.group(1)]] = m.group(2)
            if m.group(1) in SECRETAS:
                linea = f'{m.group(1)}=""'
        salida.append(linea)
    guardar(datos)
    LOCAL.write_text("\n".join(salida) + "\n", encoding="utf-8")
    print(f"Guardadas en {archivo()}: {sorted(k for k, v in datos.items() if v)}")
    print(f"{LOCAL.name}: contraseñas vacías. Borra Dron/sdkconfig y recompila para que el .bin no las lleve.")


BASE_REAL = "SAMATI"


def url_sin_credenciales(url: str) -> str:
    """mongodb://usuario:clave@host -> mongodb://***@host: la URL se muestra, sus credenciales no."""
    return re.sub(r"//[^/@]*@", "//***@", url)


def base_destino(args) -> str:
    """La base donde se rota (R8A-05). Por defecto la real ("SAMATI"). Una base distinta solo con --base
    explícito: SAMATI_DB_NOMBRE de una terminal de pruebas (SAMATI_sim_e2e, por ejemplo) ya no basta, porque
    el cred.bin que sale de ahí deja al dron real sin poder entrar a la API real."""
    explicita = getattr(args, "base", None)
    if explicita:
        return explicita
    entorno = os.environ.get("SAMATI_DB_NOMBRE")
    if entorno and entorno != BASE_REAL:
        sys.exit(f"SAMATI_DB_NOMBRE={entorno!r} no es la base real ({BASE_REAL!r}). Para rotar en esa base "
                 f"pásala con --base {entorno}; para la real, quita SAMATI_DB_NOMBRE de esta terminal.")
    return BASE_REAL


def confirmar_base(base: str, url: str, nombre: str, args):
    print(f"Se rotará la contraseña de la máquina {nombre!r} en la base {base!r} de {url_sin_credenciales(url)}")
    respuesta = getattr(args, "confirmar", None)
    if respuesta is None:
        try:
            respuesta = input(f"Escribe el nombre de la base ({base}) para confirmar: ")
        except EOFError:
            respuesta = ""
    if respuesta.strip() != base:
        sys.exit("No se confirmó la base: no se cambió nada")


def rotar(args):
    """Orden seguro (R8A-05): 1) credenciales.json con la contraseña nueva marcada como PENDIENTE (escritura
    atómica); 2) la base; 3) credenciales.json con la nueva como maq_pass. Si la base falla, el archivo queda
    con la pendiente y el siguiente 'rotar' la reintenta (la misma contraseña), así nunca se pierde."""
    import bcrypt
    from pymongo import MongoClient
    datos = leer()
    nombre = datos.get("maquina") or getattr(args, "maquina", None)
    if not nombre:
        sys.exit("Falta el nombre de la máquina (corre 'importar' o usa --maquina)")
    base_nombre = base_destino(args)
    url = os.environ.get("SAMATI_MONGO_URL", "mongodb://127.0.0.1:27017")
    pendiente = datos.get("rotacion_pendiente")
    if pendiente and (pendiente.get("maquina") != nombre or pendiente.get("base") != base_nombre):
        sys.exit(f"Hay una rotación pendiente de {pendiente.get('maquina')!r} en la base {pendiente.get('base')!r}: "
                 "termínala primero (rotar con esa máquina y --base)")
    confirmar_base(base_nombre, url, nombre, args)
    if pendiente and datos.get("maq_pass_pendiente"):
        nueva = datos["maq_pass_pendiente"]
        print("Se reintenta la rotación pendiente con la contraseña ya guardada en el archivo")
    else:
        nueva = secrets.token_urlsafe(24)
        datos["maq_pass_pendiente"] = nueva
        datos["rotacion_pendiente"] = {"maquina": nombre, "base": base_nombre}
        guardar(datos)          # 1) si esto falla, la base no se toca
    try:
        base = MongoClient(url, serverSelectionTimeoutMS=5000)[base_nombre]
        hecho = base.machine_rt.user.update_one(
            {"name": nombre}, {"$set": {"password": bcrypt.hashpw(nueva.encode(), bcrypt.gensalt()).decode()},
                               "$inc": {"token_version": 1}})
    except Exception as error:      # noqa: BLE001 - cualquier fallo de la base deja el archivo en pendiente
        sys.exit(f"La base falló ({type(error).__name__}): no se sabe si cambió. La contraseña nueva quedó en "
                 f"{archivo()} como PENDIENTE; vuelve a correr 'rotar' para terminar (no grabes cred.bin antes).")
    if hecho.matched_count != 1:
        datos.pop("maq_pass_pendiente", None)
        datos.pop("rotacion_pendiente", None)
        guardar(datos)
        sys.exit(f"No existe la máquina {nombre!r} en la base {base_nombre!r}: no se cambió nada")
    datos["maq_pass"] = nueva
    datos.pop("maq_pass_pendiente", None)
    datos.pop("rotacion_pendiente", None)
    guardar(datos)              # 3)
    print(f"Contraseña nueva de {nombre} guardada en la base {base_nombre!r} y en {archivo()} (tokens viejos "
          "revocados). Si la API está corriendo y Mongo cae antes de que vuelva a leer esa máquina, su caché aún "
          "acepta el token anterior hasta que la base responda.")


def generar(_):
    datos = leer()
    if datos.get("rotacion_pendiente"):
        sys.exit("Hay una rotación de la contraseña de la máquina sin terminar: corre 'rotar' otra vez antes de generar")
    faltan = [k for k in ("wifi_ssid", "wifi_pass", "maq_pass") if not datos.get(k)]
    if faltan:
        sys.exit(f"Faltan en {archivo()}: {faltan}")
    with tempfile.TemporaryDirectory() as tmp:
        ruta = Path(tmp) / "cred.csv"
        with ruta.open("w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["key", "type", "encoding", "value"])
            w.writerow(["cred", "namespace", "", ""])
            for k in ("wifi_ssid", "wifi_pass", "wifi_ssid2", "wifi_pass2", "maq_pass"):
                if datos.get(k):
                    w.writerow([k, "data", "string", datos[k]])
        gen = IDF / "components" / "nvs_flash" / "nvs_partition_generator" / "nvs_partition_gen.py"
        subprocess.run([str(IDF_PY), str(gen), "generate", str(ruta), str(PRIVADO / "cred.bin"), TAM],
                       check=True, stdout=subprocess.DEVNULL)
    print(f"Listo {PRIVADO / 'cred.bin'}")


def grabar(args):
    binario = PRIVADO / "cred.bin"
    if not binario.is_file():
        sys.exit("Primero: generar")
    subprocess.run([str(IDF_PY), "-m", "esptool", "--chip", "esp32s3", "-p", args.puerto,
                    "write-flash", OFFSET, str(binario)], check=True)
    print("cred grabada. Reinicia el dron: el log de arranque dice de dónde salieron las credenciales.")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="orden", required=True)
    sub.add_parser("importar").set_defaults(f=importar)
    r = sub.add_parser("rotar")
    r.add_argument("--maquina")
    r.add_argument("--base", help=f"base de Mongo (por defecto {BASE_REAL!r}; otra solo si se pasa aquí)")
    r.add_argument("--confirmar", metavar="BASE", help="confirma sin preguntar: tiene que ser el nombre de la base")
    r.set_defaults(f=rotar)
    sub.add_parser("generar").set_defaults(f=generar)
    g = sub.add_parser("grabar")
    g.add_argument("puerto")
    g.set_defaults(f=grabar)
    args = p.parse_args()
    args.f(args)


if __name__ == "__main__":
    main()
