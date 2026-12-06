"""Credenciales del dron fuera del .bin (PROTOCOLO.md §6, partición NVS "cred").

Las contraseñas viven en una carpeta PRIVADA fuera del repo (por defecto
Documents/SAMATI/credenciales_dron/credenciales.json) y llegan al dron solo por USB.

    python credenciales_dron.py importar      toma SSID/contraseñas de sdkconfig.defaults.local y deja
                                             vacías ahí las contraseñas (el .bin ya no las lleva)
    python credenciales_dron.py rotar        contraseña nueva de la máquina: la guarda en credenciales.json
                                             (pendiente), en la base (bcrypt + token_version+1, los tokens
                                             viejos dejan de valer) y la confirma en el archivo. Base "SAMATI"
                                             salvo --base; pide escribir el nombre de la base (o --confirmar)
                                             --maquina X rota X; si credenciales.json es de otra máquina pide
                                             confirmar ese nombre (--confirmar-maquina X) y el archivo pasa a X.
                                             Con una rotación pendiente termina ESA (su máquina y su base)
    python credenciales_dron.py descartar-pendiente   olvida una rotación pendiente (pide escribir el nombre
                                             de la máquina o --confirmar MAQUINA)
    python credenciales_dron.py recuperar --maquina Y   vuelve a la máquina Y (su contraseña quedó guardada
                                             al rotar otra máquina sobre su archivo); no toca la base
    python credenciales_dron.py generar      arma cred.bin (nvs_partition_gen de ESP-IDF)
    python credenciales_dron.py grabar COMx  graba cred.bin en 0x820000 (la placa por USB); se niega si hay una
                                             rotación pendiente o si cred.bin no es de las credenciales actuales

Nunca imprime contraseñas. El dron con la clave vieja deja de conectarse al rotar hasta que se le
graba cred.bin (y, si su firmware es anterior a la partición cred, el firmware nuevo con idf.py flash).
"""
import argparse
import csv
import hashlib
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


def binario() -> Path:
    return PRIVADO / "cred.bin"


def huella_archivo() -> Path:
    """Huella de las credenciales con las que se armó cred.bin (R9A-06): grabar la compara con credenciales.json."""
    return PRIVADO / "cred.huella"


CAMPOS_BIN = ("wifi_ssid", "wifi_pass", "wifi_ssid2", "wifi_pass2", "maq_pass")


def huella(datos: dict) -> str:
    """sha256 de lo que va dentro de cred.bin. No se imprime nunca; solo se guarda junto al binario en la carpeta
    privada, que ya tiene las contraseñas en claro."""
    carga = json.dumps([datos.get(k) or "" for k in CAMPOS_BIN], ensure_ascii=False)
    return hashlib.sha256(carga.encode("utf-8")).hexdigest()


def borrar_binario():
    """cred.bin y su huella dejan de valer (rotar, R9A-06): así no se graba por error el de la contraseña vieja."""
    binario().unlink(missing_ok=True)
    huella_archivo().unlink(missing_ok=True)


def aviso_pendiente(pendiente: dict) -> str:
    return (f"Hay una rotación pendiente de la máquina {pendiente.get('maquina')!r} en la base "
            f"{pendiente.get('base')!r}. Termínala con 'rotar' (usa la máquina y la base de la marca) o descártala con "
            f"'descartar-pendiente --confirmar {pendiente.get('maquina')}'")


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
    pendiente = datos.get("rotacion_pendiente")
    salida, nuevos = [], {}
    for linea in lineas:
        m = patron.match(linea)
        if m and m.group(1) in CLAVES:
            if m.group(2):
                nuevos[CLAVES[m.group(1)]] = m.group(2)
            if m.group(1) in SECRETAS:
                linea = f'{m.group(1)}=""'
        salida.append(linea)
    #R9A-05: con una rotación pendiente no se cambia de máquina ni de contraseña de máquina: la marca dice qué
    #máquina y qué contraseña quizá ya están en la base. Nada se escribe (ni el JSON ni sdkconfig.defaults.local)
    if pendiente:
        choca = [k for k in ("maquina", "maq_pass") if k in nuevos and nuevos[k] != datos.get(k)]
        if choca:
            sys.exit(f"No se importó nada: cambiaría {choca} de credenciales.json. {aviso_pendiente(pendiente)}")
    datos.update(nuevos)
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


def confirmar_maquina(pedida: str, del_archivo: str, args):
    """--maquina distinta de la de credenciales.json (R9A-01): solo con el nombre escrito otra vez. Antes se
    ignoraba --maquina y se rotaba en silencio la máquina del archivo (quizá en vuelo)."""
    print(f"credenciales.json es de la máquina {del_archivo!r} y pediste rotar {pedida!r}: al terminar, "
          f"credenciales.json (y el próximo cred.bin) serán de {pedida!r}. El cred.bin actual (de {del_archivo!r}) "
          f"se borra; la contraseña de {del_archivo!r} no se pierde: queda en credenciales.json, en "
          f"'maq_pass_anteriores', y 'recuperar --maquina {del_archivo}' la vuelve a usar")
    respuesta = getattr(args, "confirmar_maquina", None)
    if respuesta is None:
        try:
            respuesta = input(f"Escribe el nombre de la máquina a rotar ({pedida}) para confirmar: ")
        except EOFError:
            respuesta = ""
    if respuesta.strip() != pedida:
        sys.exit("No se confirmó la máquina: no se cambió nada")


def elegir_maquina_y_base(datos: dict, args) -> tuple[str, str]:
    """(máquina, base) a rotar. Con una rotación pendiente mandan las de la marca (R9A-05): --maquina o --base
    distintos se rechazan en vez de dejarla imposible de terminar."""
    pedida = getattr(args, "maquina", None)
    pendiente = datos.get("rotacion_pendiente")
    if pendiente:
        nombre, base_nombre = pendiente.get("maquina"), pendiente.get("base")
        if not isinstance(nombre, str) or not nombre or not isinstance(base_nombre, str) or not base_nombre:
            sys.exit("La marca de rotación pendiente está dañada: descártala con 'descartar-pendiente'")
        if pedida and pedida != nombre or getattr(args, "base", None) and args.base != base_nombre:
            sys.exit(f"No se cambió nada. {aviso_pendiente(pendiente)}")
        print(f"Se termina la rotación pendiente de {nombre!r} en la base {base_nombre!r}")
        return nombre, base_nombre
    del_archivo = datos.get("maquina")
    nombre = pedida or del_archivo
    if not nombre:
        sys.exit("Falta el nombre de la máquina (corre 'importar' o usa --maquina)")
    base_nombre = base_destino(args)
    if pedida and del_archivo and pedida != del_archivo:
        confirmar_maquina(pedida, del_archivo, args)
    return nombre, base_nombre


def rotar(args):
    """Orden seguro (R8A-05): 1) credenciales.json con la contraseña nueva marcada como PENDIENTE (escritura
    atómica) y cred.bin borrado (R9A-06: lleva la contraseña vieja); 2) la base; 3) credenciales.json con la
    nueva como maq_pass. Si la base falla, el archivo queda con la pendiente y el siguiente 'rotar' la reintenta
    (la misma contraseña, la misma máquina y la misma base), así nunca se pierde."""
    import bcrypt
    from pymongo import MongoClient
    datos = leer()
    nombre, base_nombre = elegir_maquina_y_base(datos, args)
    url = os.environ.get("SAMATI_MONGO_URL", "mongodb://127.0.0.1:27017")
    pendiente = datos.get("rotacion_pendiente")
    confirmar_base(base_nombre, url, nombre, args)
    if pendiente and datos.get("maq_pass_pendiente"):
        nueva = datos["maq_pass_pendiente"]
        print("Se reintenta la rotación pendiente con la contraseña ya guardada en el archivo")
    else:
        nueva = secrets.token_urlsafe(24)
        datos["maq_pass_pendiente"] = nueva
        datos["rotacion_pendiente"] = {"maquina": nombre, "base": base_nombre}
        guardar(datos)          # 1) si esto falla, la base no se toca
    borrar_binario()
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
    anterior = datos.get("maquina")
    if anterior and anterior != nombre and datos.get("maq_pass"):
        #Nota R10: rotar otra máquina sobre el archivo de "anterior" ya no pierde la contraseña de "anterior" (ese
        #dron sigue entrando con ella; sin guardarla, regrabarlo exigía rotarla)
        anteriores = datos.get("maq_pass_anteriores") if isinstance(datos.get("maq_pass_anteriores"), dict) else {}
        anteriores[anterior] = datos["maq_pass"]
        datos["maq_pass_anteriores"] = anteriores
    if isinstance(datos.get("maq_pass_anteriores"), dict):
        datos["maq_pass_anteriores"].pop(nombre, None)      # la de esta máquina acaba de cambiar
        if not datos["maq_pass_anteriores"]:
            datos.pop("maq_pass_anteriores")
    datos["maquina"] = nombre
    datos["maq_pass"] = nueva
    datos.pop("maq_pass_pendiente", None)
    datos.pop("rotacion_pendiente", None)
    guardar(datos)              # 3)
    print(f"Contraseña nueva de {nombre} guardada en la base {base_nombre!r} y en {archivo()} (tokens viejos "
          "revocados). Si la API está corriendo y Mongo cae antes de que vuelva a leer esa máquina, su caché aún "
          "acepta el token anterior hasta que la base responda.")
    if anterior and anterior != nombre:
        print(f"credenciales.json ahora es de {nombre!r} (antes {anterior!r}): el firmware de ese dron debe tener "
              f"CONFIG_DRON_MACHINE_NAME={nombre}.")
        if anterior in datos.get("maq_pass_anteriores", {}):
            print(f"La contraseña de {anterior!r} quedó guardada en 'maq_pass_anteriores' de {archivo()}; para volver "
                  f"a generar su cred.bin: 'recuperar --maquina {anterior}'.")
    print("Siguiente paso: 'generar' y luego 'grabar COMx' (el cred.bin anterior se borró: llevaba la contraseña vieja).")


def descartar_pendiente(args):
    """Olvida una rotación pendiente (R9A-05) con el nombre de la máquina escrito otra vez. La contraseña pendiente
    quizá ya está en la base: si fue así, esa máquina no entra con maq_pass hasta volver a rotar."""
    datos = leer()
    pendiente = datos.get("rotacion_pendiente")
    if not pendiente and "maq_pass_pendiente" not in datos:
        sys.exit("No hay ninguna rotación pendiente")
    nombre = (pendiente or {}).get("maquina") or "DESCARTAR"     # marca dañada: se confirma con esa palabra
    print(f"Se descartará la rotación pendiente de {(pendiente or {}).get('maquina')!r} en la base {(pendiente or {}).get('base')!r}. Si la "
          "base ya la había aplicado, esa máquina no podrá entrar con la contraseña de credenciales.json hasta que "
          "vuelvas a correr 'rotar'.")
    respuesta = getattr(args, "confirmar", None)
    if respuesta is None:
        try:
            respuesta = input(f"Escribe {nombre} para descartar: ")
        except EOFError:
            respuesta = ""
    if respuesta.strip() != nombre:
        sys.exit("No se confirmó: la rotación pendiente sigue ahí")
    datos.pop("maq_pass_pendiente", None)
    datos.pop("rotacion_pendiente", None)
    guardar(datos)
    print(f"Rotación pendiente de {nombre!r} descartada. credenciales.json conserva su maq_pass anterior.")


def recuperar(args):
    """Vuelve a poner en credenciales.json una máquina guardada en 'maq_pass_anteriores' (nota R10: rotar --maquina X
    sobre el archivo de Y ya no pierde la contraseña de Y). La máquina actual pasa a 'maq_pass_anteriores' y cred.bin
    se borra (era de la otra máquina). No toca la base."""
    datos = leer()
    if datos.get("rotacion_pendiente"):
        sys.exit(f"No se cambió nada. {aviso_pendiente(datos['rotacion_pendiente'])}")
    anteriores = datos.get("maq_pass_anteriores") if isinstance(datos.get("maq_pass_anteriores"), dict) else {}
    nombre = args.maquina
    if nombre not in anteriores or not isinstance(anteriores[nombre], str):
        sys.exit(f"No hay contraseña guardada de {nombre!r}; guardadas: {sorted(anteriores)}")
    actual = datos.get("maquina")
    if actual and datos.get("maq_pass") and actual != nombre:
        anteriores[actual] = datos["maq_pass"]
    datos["maquina"], datos["maq_pass"] = nombre, anteriores.pop(nombre)
    if anteriores:
        datos["maq_pass_anteriores"] = anteriores
    else:
        datos.pop("maq_pass_anteriores", None)
    guardar(datos)
    borrar_binario()
    print(f"credenciales.json vuelve a ser de {nombre!r}" + (f" ({actual!r} quedó en 'maq_pass_anteriores')"
                                                             if actual and actual != nombre else "")
          + ". Siguiente paso: 'generar' y luego 'grabar COMx'.")


def generar(_):
    datos = leer()
    if datos.get("rotacion_pendiente"):
        sys.exit("Hay una rotación de la contraseña de la máquina sin terminar: corre 'rotar' otra vez antes de generar")
    faltan = [k for k in ("wifi_ssid", "wifi_pass", "maq_pass") if not datos.get(k)]
    if faltan:
        sys.exit(f"Faltan en {archivo()}: {faltan}")
    borrar_binario()            # si la generación falla a medias no queda un cred.bin con otra huella
    #R10A-04: la carpeta temporal va DENTRO de la carpeta privada: os.replace no cruza volúmenes y SAMATI_CRED_DIR
    #puede estar en una USB o en un recurso de red (antes: WinError 17 y nunca se podía generar). Además el CSV con
    #las contraseñas ya no pasa por %TEMP%
    PRIVADO.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".generar_", dir=PRIVADO) as tmp:
        ruta = Path(tmp) / "cred.csv"
        salida = Path(tmp) / "cred.bin"
        with ruta.open("w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["key", "type", "encoding", "value"])
            w.writerow(["cred", "namespace", "", ""])
            for k in CAMPOS_BIN:
                if datos.get(k):
                    w.writerow([k, "data", "string", datos[k]])
        gen = IDF / "components" / "nvs_flash" / "nvs_partition_generator" / "nvs_partition_gen.py"
        subprocess.run([str(IDF_PY), str(gen), "generate", str(ruta), str(salida), TAM],
                       check=True, stdout=subprocess.DEVNULL)
        os.replace(salida, binario())
    huella_archivo().write_text(huella(datos), encoding="utf-8")
    print(f"Listo {binario()}")


def revisar_binario(datos: dict):
    """grabar solo graba el cred.bin de las credenciales actuales (R9A-06)."""
    if datos.get("rotacion_pendiente") or datos.get("maq_pass_pendiente"):
        sys.exit("Hay una rotación de la contraseña de la máquina sin terminar: no se graba nada. "
                 + aviso_pendiente(datos.get("rotacion_pendiente") or {}))
    if not binario().is_file():
        sys.exit("Primero: generar")
    if archivo().is_file() and binario().stat().st_mtime_ns < archivo().stat().st_mtime_ns:
        sys.exit("cred.bin es más viejo que credenciales.json (se rotó o se importó después): corre 'generar' otra vez")
    guardada = huella_archivo().read_text(encoding="utf-8").strip() if huella_archivo().is_file() else None
    if guardada != huella(datos):
        sys.exit("cred.bin no corresponde a las credenciales actuales de credenciales.json: corre 'generar' otra vez")


def grabar(args):
    revisar_binario(leer())
    subprocess.run([str(IDF_PY), "-m", "esptool", "--chip", "esp32s3", "-p", args.puerto,
                    "write-flash", OFFSET, str(binario())], check=True)
    print("cred grabada. Reinicia el dron: el log de arranque dice de dónde salieron las credenciales.")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="orden", required=True)
    sub.add_parser("importar").set_defaults(f=importar)
    r = sub.add_parser("rotar")
    r.add_argument("--maquina")
    r.add_argument("--base", help=f"base de Mongo (por defecto {BASE_REAL!r}; otra solo si se pasa aquí)")
    r.add_argument("--confirmar", metavar="BASE", help="confirma sin preguntar: tiene que ser el nombre de la base")
    r.add_argument("--confirmar-maquina", metavar="MAQUINA",
                   help="si --maquina no es la de credenciales.json: confirma sin preguntar (el mismo nombre)")
    r.set_defaults(f=rotar)
    d = sub.add_parser("descartar-pendiente")
    d.add_argument("--confirmar", metavar="MAQUINA", help="confirma sin preguntar: el nombre de la máquina pendiente")
    d.set_defaults(f=descartar_pendiente)
    rec = sub.add_parser("recuperar")
    rec.add_argument("--maquina", required=True, help="máquina guardada en 'maq_pass_anteriores'")
    rec.set_defaults(f=recuperar)
    sub.add_parser("generar").set_defaults(f=generar)
    g = sub.add_parser("grabar")
    g.add_argument("puerto")
    g.set_defaults(f=grabar)
    args = p.parse_args()
    args.f(args)


if __name__ == "__main__":
    main()
