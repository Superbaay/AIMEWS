"""Credenciales del dron fuera del .bin (PROTOCOLO.md §6, partición NVS "cred").

Las contraseñas viven en una carpeta PRIVADA fuera del repo (por defecto
Documents/SAMATI/credenciales_dron/credenciales.json) y llegan al dron solo por USB.

    python credenciales_dron.py importar      toma SSID/contraseñas de sdkconfig.defaults.local y deja
                                             vacías ahí las contraseñas (el .bin ya no las lleva)
    python credenciales_dron.py rotar        contraseña nueva de la máquina: la guarda en la base
                                             (bcrypt + token_version+1, los tokens viejos dejan de valer)
                                             y en credenciales.json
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
    PRIVADO.mkdir(parents=True, exist_ok=True)
    archivo().write_text(json.dumps(datos, indent=2, ensure_ascii=False), encoding="utf-8")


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


def rotar(args):
    import bcrypt
    from pymongo import MongoClient
    datos = leer()
    nombre = datos.get("maquina") or args.maquina
    if not nombre:
        sys.exit("Falta el nombre de la máquina (corre 'importar' o usa --maquina)")
    nueva = secrets.token_urlsafe(24)
    base = MongoClient(os.environ.get("SAMATI_MONGO_URL", "mongodb://127.0.0.1:27017"),
                       serverSelectionTimeoutMS=5000)[os.environ.get("SAMATI_DB_NOMBRE", "SAMATI")]
    hecho = base.machine_rt.user.update_one(
        {"name": nombre}, {"$set": {"password": bcrypt.hashpw(nueva.encode(), bcrypt.gensalt()).decode()},
                           "$inc": {"token_version": 1}})
    if hecho.matched_count != 1:
        sys.exit(f"No existe la máquina {nombre!r} en la base")
    datos["maq_pass"] = nueva
    guardar(datos)
    print(f"Contraseña nueva de {nombre} guardada en la base y en {archivo()} (tokens viejos revocados)")


def generar(_):
    datos = leer()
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
    r.set_defaults(f=rotar)
    sub.add_parser("generar").set_defaults(f=generar)
    g = sub.add_parser("grabar")
    g.add_argument("puerto")
    g.set_defaults(f=grabar)
    args = p.parse_args()
    args.f(args)


if __name__ == "__main__":
    main()
