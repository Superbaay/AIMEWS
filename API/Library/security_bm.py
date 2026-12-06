import asyncio
import hashlib
import hmac
import logging
import os
import secrets
import threading
import time
import ipaddress
from pathlib import Path
from jose import jwt, JWTError
import bcrypt
from pymongo.errors import PyMongoError
from fastapi import status,HTTPException,Depends,Request
from datetime import datetime,timedelta,timezone
from fastapi.security import OAuth2PasswordBearer
from Library import base_model_bm

algoticmo = "HS256"
# La clave que firma los JWT vive fuera de git, en API/secret_key.txt (está en .gitignore).
# Si no existe se genera una aleatoria. Cambiarla cierra todas las sesiones abiertas.
# Para pruebas, SAMATI_SECRET_KEY_FILE apunta a otro archivo y entonces API/secret_key.txt
# ni se lee ni se crea (se crea, si falta, el archivo de la variable)
ruta_secret_key = Path(os.environ.get('SAMATI_SECRET_KEY_FILE')
                       or Path(__file__).resolve().parent.parent / 'secret_key.txt')
#Una clave HS256 de menos de 32 caracteres se adivina o se rompe por fuerza bruta. Con clave vacía
#python-jose firma y verifica sin quejarse: cualquiera podría fabricar un token O5-1 (auditoría L1-05)
largo_minimo_clave = 32
log = logging.getLogger("samati.seguridad")


def escribir_clave_nueva(ruta: Path, largo_bytes: int, reemplazar: bool) -> None:
    """Escribe una clave aleatoria de forma atómica: primero a un temporal (0600) y luego se enlaza
    o reemplaza. Si el proceso muere a mitad, el archivo final nunca queda vacío ni a medias.
    reemplazar=False: si otro proceso la creó primero, se respeta la suya."""
    if not ruta.parent.is_dir():
        raise RuntimeError(f"No existe la carpeta de la clave: {ruta.parent} (revisa la variable de entorno)")
    temporal = ruta.with_name(f"{ruta.name}.{secrets.token_hex(4)}.tmp")
    #0600: solo el dueño puede leer la clave (en Windows os.open ignora casi todo el modo)
    descriptor = os.open(temporal, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(descriptor, 'w', encoding='utf-8') as archivo:
            archivo.write(secrets.token_urlsafe(largo_bytes))
            archivo.flush()
            os.fsync(archivo.fileno())
        if reemplazar:
            os.replace(temporal, ruta)
        else:
            try:
                os.link(temporal, ruta)     # falla si ya existe: no pisa la clave de otro proceso
            except FileExistsError:
                pass
    finally:
        temporal.unlink(missing_ok=True)


def cargar_clave_jwt(ruta: Path) -> str:
    """Lee la clave JWT. Si falta o quedó vacía (proceso muerto entre crear y escribir, archivo
    truncado) se genera una nueva. Si tiene texto pero es corta, la API se niega a arrancar:
    alguien la puso a mano y es mejor avisar que firmar con una clave débil."""
    if not ruta.exists():
        escribir_clave_nueva(ruta, 48, reemplazar=False)
    clave = ruta.read_text(encoding='utf-8').strip()
    if not clave:
        log.warning("%s estaba vacía: se generó una clave nueva (las sesiones abiertas se cierran)", ruta)
        escribir_clave_nueva(ruta, 48, reemplazar=True)
        clave = ruta.read_text(encoding='utf-8').strip()
    if len(clave) < largo_minimo_clave:
        raise RuntimeError(f"La clave JWT de {ruta} es demasiado corta ({len(clave)} caracteres, mínimo "
                           f"{largo_minimo_clave}). Bórrala para que la API genere una nueva.")
    return clave


secret_key = cargar_clave_jwt(ruta_secret_key)
expire_time_hours = 24
security = OAuth2PasswordBearer("token")

#bcrypt solo mira los primeros 72 bytes y, desde bcrypt 5.0, una contraseña más larga lanza
#ValueError (antes era un 500). Las altas y los cambios la rechazan con 422 (base_model_bm) y el login
#la trata como incorrecta (401)
max_password_bytes = 72


def encode_password(password:str):
    if len(password.encode("utf-8")) > max_password_bytes:
        raise HTTPException(status.HTTP_422_UNPROCESSABLE_CONTENT,
                            detail=f"La contraseña no puede pasar de {max_password_bytes} bytes")
    salt = bcrypt.gensalt()
    password_encode = bcrypt.hashpw(password.encode("utf-8"),salt)
    return password_encode.decode("utf-8")

#Hash señuelo: cuando el usuario no existe se corre bcrypt igual, así la respuesta tarda lo mismo
#y no revela por tiempos qué nombres existen (auditoría L1-02)
hash_senuelo = bcrypt.hashpw(b"senuelo-sin-usuario", bcrypt.gensalt()).decode("utf-8")


def password_correcta(password: str, password_hashed: str | None) -> bool:
    """True si la contraseña coincide. Nunca lanza: más de 72 bytes, hash que no es bcrypt o
    usuario inexistente (password_hashed=None) cuentan como contraseña incorrecta."""
    try:
        datos = password.encode("utf-8")
        if len(datos) > max_password_bytes:
            bcrypt.checkpw(b"x", hash_senuelo.encode("utf-8"))      # mismo tiempo que un intento normal
            return False
        if not isinstance(password_hashed, str):
            bcrypt.checkpw(datos, hash_senuelo.encode("utf-8"))
            return False
        return bcrypt.checkpw(datos, password_hashed.encode("utf-8"))
    except (ValueError, TypeError):
        return False


def verify_password(password:str,password_hashed):
    if not password_correcta(password, password_hashed):
        raise HTTPException(status.HTTP_401_UNAUTHORIZED,detail=login_fallido_detalle,
                            headers={"WWW-Authenticate": "Bearer"})
    return True


#-------------------------------------------------
#Límite de intentos de login (auditoría L1-01)
#-------------------------------------------------
#La API está publicada por el túnel: sin límite, un script prueba ~150 contraseñas por segundo y,
#de paso, ocupa todos los hilos con bcrypt. Se cuenta en memoria por IP + nombre (5 fallos libres,
#luego espera creciente 30 s, 60 s, 120 s... hasta 15 min) y por IP sola (30 fallos con nombres
#distintos). Un login correcto borra el contador de ese par. Reiniciar la API lo borra todo: es un
#freno, no un registro.
login_fallido_detalle = "Usuario o contraseña incorrectos"


class limitador_login:
    fallos_libres = 5
    fallos_libres_ip = 30
    espera_base_s = 30.0
    espera_max_s = 15 * 60.0
    olvido_s = 60 * 60.0         # un par sin fallos en 1 h se olvida
    max_entradas = 20000
    max_nombre = 64              # largo del nombre en la clave (los nombres válidos tienen ≤ 40 + "machine:")
    limpieza_cada_s = 10.0

    def __init__(self):
        self.lock = threading.Lock()
        self.clave_huella = secrets.token_bytes(32)
        self.proxima_limpieza = 0.0
        #clave -> [fallos, bloqueado_hasta, ultimo_fallo, en_curso, huella_ultima_password_fallida]
        self.registro: dict[tuple, list] = {}

    def reiniciar(self):
        with self.lock:
            self.registro.clear()

    def _espera(self, fallos: int, libres: int) -> float:
        if fallos < libres:
            return 0.0
        return min(self.espera_max_s, self.espera_base_s * 2 ** (fallos - libres))

    def _clave_nombre(self, ip: str, nombre: str) -> tuple:
        #Recortado: un nombre de 1 MB no se guarda entero en memoria (R6A-02)
        return (ip, nombre[: self.max_nombre].lower())

    def _claves(self, ip: str, nombre: str):
        return ((self._clave_nombre(ip, nombre), self.fallos_libres), ((ip, None), self.fallos_libres_ip))

    def _entrada(self, clave, ahora: float) -> list:
        entrada = self.registro.get(clave)
        if entrada is None or (entrada[3] == 0 and ahora - entrada[2] > self.olvido_s):
            entrada = self.registro[clave] = [0, 0.0, ahora, 0, None]
        return entrada

    def _limpiar(self, ahora: float):
        """Con más de max_entradas: borra las olvidadas y, si aún sobran, las de fallo más viejo (sin intento
        en curso) hasta el 90 %. A lo más una vez cada limpieza_cada_s: antes, pasado el tope, CADA login
        recorría todo el registro con el candado tomado y una inundación de nombres frenaba a todos (R6A-02)."""
        if len(self.registro) <= self.max_entradas or ahora < self.proxima_limpieza:
            return
        self.proxima_limpieza = ahora + self.limpieza_cada_s
        for clave in [c for c, e in self.registro.items() if e[3] == 0 and ahora - e[2] > self.olvido_s]:
            del self.registro[clave]
        sobran = len(self.registro) - int(self.max_entradas * 0.9)
        if sobran > 0:
            #R7A-07: primero las que no tienen bloqueo activo (de nombre y de IP, por antigüedad). Antes se
            #ordenaba sin mirar bloqueado_hasta y sin las de IP: quien llenaba el registro con fallos desde
            #muchas IP borraba el bloqueo activo (ip_atacante, víctima), y con más de max_entradas IP
            #distintas cada limpieza borraba todas las de nombre. Una entrada bloqueada solo sale si aun
            #quitando todas las demás el registro sigue sobre el tope (las que vencen antes, primero)
            libres, bloqueadas = [], []
            for clave, e in self.registro.items():
                if e[3] != 0:
                    continue        # intento en curso: lo cierra fallo()/exito()
                if e[1] > ahora:
                    bloqueadas.append((e[1], clave))
                else:
                    libres.append((e[2], clave))
            libres.sort(key=lambda par: par[0])
            for _, clave in libres[:sobran]:
                del self.registro[clave]
            sobran -= min(sobran, len(libres))
            if sobran > 0:
                bloqueadas.sort(key=lambda par: par[0])
                for _, clave in bloqueadas[:sobran]:
                    del self.registro[clave]

    def segundos_bloqueado(self, ip: str, nombre: str) -> float:
        ahora = time.monotonic()
        with self.lock:
            restante = 0.0
            for clave, _ in self._claves(ip, nombre):
                entrada = self.registro.get(clave)
                if entrada:
                    restante = max(restante, entrada[1] - ahora)
            return restante

    def reservar(self, ip: str, nombre: str) -> float:
        """Revisa el bloqueo y anota el intento "en curso" en la MISMA sección crítica, antes de bcrypt
        (auditoría R2A-02: antes una ráfaga en paralelo pasaba toda la revisión antes del primer fallo).
        Con intentos en curso, uno más solo pasa si, aun fallando todos, no habría bloqueo: una ráfaga
        prueba como mucho los fallos libres (y tras un bloqueo, uno por ventana, igual que en serie).
        "En curso" no es un fallo (R3A-03): no fija bloqueo ni renueva el olvido; fallo() o exito()
        lo resuelven. Devuelve los segundos de espera (> 0: no se intenta)."""
        ahora = time.monotonic()
        with self.lock:
            self._limpiar(ahora)
            #Una IP ya bloqueada recibe 429 sin crear la entrada del nombre (R6A-02: cada nombre nuevo de un
            #atacante bloqueado dejaba una entrada por 1 h)
            entrada_ip = self.registro.get((ip, None))
            if entrada_ip is not None and entrada_ip[1] > ahora:
                return entrada_ip[1] - ahora
            restante, lleno = 0.0, False
            for clave, libres in self._claves(ip, nombre):
                entrada = self._entrada(clave, ahora)
                restante = max(restante, entrada[1] - ahora)
                if entrada[3] > 0 and self._espera(entrada[0] + entrada[3], libres):
                    lleno = True
            if restante > 0:
                return restante
            if lleno:
                return 1.0      # hay intentos en curso que, si fallan, bloquean: se espera su resultado
            for clave, _ in self._claves(ip, nombre):
                self.registro[clave][3] += 1
            return 0.0

    def _resolver(self, ip: str, nombre: str, fallo: bool, huella: bytes | None = None):
        """Cierra un intento de reservar() (llamar con self.lock tomado). Todo fallo suma al nombre; a la
        IP suma salvo que repita la última contraseña equivocada de ese nombre (huella HMAC en memoria, no
        la contraseña). Así un dron con la clave vieja, reintentando cada minuto, suma una vez a la IP de
        los operadores (R4A-05), y quien reparte contraseñas entre muchas cuentas topa con
        fallos_libres_ip como antes de R4A-05 (R5A-03)."""
        ahora = time.monotonic()
        suma_ip = True
        for clave, libres in self._claves(ip, nombre):      # primero (ip, nombre), luego (ip, None)
            entrada = self.registro.get(clave)
            if entrada is None:
                if not fallo:
                    continue
                entrada = self._entrada(clave, ahora)
            entrada[3] = max(0, entrada[3] - 1)
            if fallo and clave[1] is not None:
                #La MISMA contraseña equivocada otra vez (un dron con la clave vieja reintentando) no es
                #adivinar: no suma a la IP. Una distinta sí, siempre (R5A-03)
                suma_ip = huella is None or entrada[4] != huella
                entrada[4] = huella
            elif fallo and not suma_ip:
                continue
            if fallo:
                entrada[0] += 1
                entrada[2] = ahora
                espera = self._espera(entrada[0], libres)
                if espera:
                    entrada[1] = ahora + espera

    def huella(self, password: str) -> bytes:
        """HMAC de la contraseña con una clave al azar de este proceso: compara sin guardarla."""
        return hmac.new(self.clave_huella, password.encode("utf-8", "surrogatepass"), hashlib.sha256).digest()

    def fallo(self, ip: str, nombre: str, password: str | None = None):
        """Contraseña incorrecta: el intento en curso pasa a fallo (por nombre y, si no repite la última
        contraseña fallida de ese nombre, por IP)."""
        huella = self.huella(password) if password is not None else None
        with self.lock:
            self._resolver(ip, nombre, True, huella)

    def exito(self, ip: str, nombre: str):
        """Login correcto: cierra el intento en curso sin contarlo y olvida los fallos de ese nombre.
        El contador por IP no cambia (antes de R2 tampoco lo tocaba)."""
        with self.lock:
            self._resolver(ip, nombre, False)
            clave = self._clave_nombre(ip, nombre)
            entrada = self.registro.get(clave)
            if entrada is not None:
                if entrada[3] == 0:
                    del self.registro[clave]
                else:
                    entrada[0], entrada[1] = 0, 0.0


limitador = limitador_login()


def ip_cliente(request: Request) -> str:
    """IP real del cliente. Detrás del túnel todo llega desde 127.0.0.1: entonces manda
    CF-Connecting-IP, que pone cloudflared. Esa cabecera solo se cree si la conexión viene de esta
    misma PC (cloudflared); desde la red, cualquiera podría inventarla."""
    directo = request.client.host if request.client else "desconocido"
    try:
        local = ipaddress.ip_address(directo).is_loopback
    except ValueError:
        local = False
    if local:
        return request.headers.get("cf-connecting-ip") or directo
    return directo


def autenticar_login(request: Request, nombre: str, password: str, password_hashed: str | None):
    """Comprueba usuario y contraseña con límite de intentos. password_hashed=None: no existe.
    Lanza 429 (bloqueado) o 401 genérico; el mismo 401 para usuario inexistente o contraseña mala."""
    ip = ip_cliente(request)
    #Revisar el bloqueo y contar el intento son UNA operación (R2A-02): las ráfagas en paralelo no se cuelan
    espera = limitador.reservar(ip, nombre)
    if espera > 0:
        raise HTTPException(status.HTTP_429_TOO_MANY_REQUESTS,
                            detail="Demasiados intentos fallidos. Espera antes de volver a intentar.",
                            headers={"Retry-After": str(int(espera) + 1)})
    correcta = False
    try:
        correcta = password_correcta(password, password_hashed)
    finally:
        #Siempre se cierra el intento en curso (aunque bcrypt fallara de forma inesperada)
        if correcta:
            limitador.exito(ip, nombre)
        else:
            limitador.fallo(ip, nombre, password)
    if not correcta:
        raise HTTPException(status.HTTP_401_UNAUTHORIZED, detail=login_fallido_detalle,
                            headers={"WWW-Authenticate": "Bearer"})


#Token
#El type sale del modelo: base_model_bm.user da "user" y base_model_bm.machine da "machine".
#"tv" (token_version) es la versión de credenciales del usuario: al cambiar su contraseña o su rol,
#o al borrarlo, sube en la base y los tokens con la versión vieja dejan de servir (auditoría L1-06).
#Los usuarios de antes de este cambio no tienen el campo: cuentan como 0, igual que sus tokens.
def create_token(user:base_model_bm.user | base_model_bm.machine):
    ahora = datetime.now(timezone.utc)
    expire_time = ahora + timedelta(hours=expire_time_hours)
    playload ={
        "name" : user.name,
        "exp" : expire_time,
        "iat" : ahora,
        "role" : user.role,
        "type" : user.type,
        "tv" : getattr(user, "token_version", 0) or 0,
    }
    return jwt.encode(playload,secret_key,algoticmo)

#require_exp: python-jose acepta por defecto un token sin "exp", que no caducaría nunca (L1-12)
opciones_jwt = {"require_exp": True}
tipos_token = ("user", "machine")


def decodificar(token: str) -> dict:
    """Decodifica y valida un JWT. Lanza JWTError si la firma, la fecha o el tipo no sirven."""
    decode_user = jwt.decode(token, secret_key, algorithms=[algoticmo], options=opciones_jwt)
    if decode_user.get("type") not in tipos_token:
        raise JWTError("token type not allowed")
    return decode_user


async def verify_token(token : str) :
    try:
        return decodificar(token)
    except JWTError:
        raise HTTPException(status.HTTP_401_UNAUTHORIZED,detail="Token inválido o vencido",
                            headers={"WWW-Authenticate": "Bearer"}) from None

#La usa drone_ws_rt.panel_auth: lanza JWTError (no HTTPException) si el token no sirve
async def decode_token(token: str):
    return decodificar(token)


async def verify_token_Depends(token:str = Depends(security)):
    return await verify_token(token)

#Solo personas (verify_token ya exige que "type" sea "user" o "machine")
async def verify_user_Depends(token:dict = Depends(verify_token_Depends)):
    if token.get("type") != "user":
        raise HTTPException(status.HTTP_403_FORBIDDEN,detail="Machine tokens cannot access user routes")
    return token

#Jerarquia de roles: O5-1 > 4 > 3 > 2 > 1. Un rol desconocido (por ejemplo "admin") vale 0
role_rank = {"1": 1, "2": 2, "3": 3, "4": 4, "O5-1": 5}
top_rank = role_rank["O5-1"]

def rank_of(role):
    return role_rank.get(role, 0)

#El rol viaja dentro del token, que dura 24 h. Si bajas de rol a alguien (o lo borras), con solo
#el token seguiría teniendo el rol viejo hasta que expire. Por eso cada ruta con rol vuelve a leer
#el rol en la base y usa el MENOR de los dos: bajar de rol tiene efecto inmediato, y subir de rol
#pide volver a iniciar sesión (el token nuevo trae el rol nuevo). Es una consulta pequeña por petición.
def rol_efectivo(token: dict) -> str | None:
    """Rol con el que se atiende esta petición, o None si el usuario ya no existe. Bloquea (pymongo):
    desde código async se llama con asyncio.to_thread."""
    from Library.db_bm import db    # import local: db_bm no depende de este archivo, pero así se ve de dónde sale
    #Token vencido: los WebSocket (panel y visor de cámara) solo validan la firma al conectar y luego
    #revisan con esto; sin mirar "exp", una pestaña abierta seguía mandando comandos días después (R3A-05)
    exp = token.get("exp")
    if isinstance(exp, (int, float)) and exp <= time.time():
        return None
    desde = generacion_roles()
    guardado = db.user.find_one({"name": token.get("name")}, {"role": 1, "token_version": 1})
    recordar_rol(token.get("name"), guardado, desde)
    if guardado is None:
        return None
    #Contraseña o rol cambiados después de emitir el token: ya no vale (como si no existiera)
    if (token.get("tv") or 0) != (guardado.get("token_version") or 0):
        return None
    rol_token, rol_base = token.get("role"), guardado.get("role")
    return rol_token if rank_of(rol_token) <= rank_of(rol_base) else rol_base

async def rol_efectivo_async(token: dict) -> str | None:
    return await asyncio.to_thread(rol_efectivo, token)


#Mongo caído (R7A-01): el PARO del panel no puede depender de la base. Cada lectura buena de rol_efectivo
#deja aquí lo que dijo la base (token_version y rol) de ese nombre; si luego la base falla, rol_sin_base
#decide con eso (o, si nunca se leyó, con el rol del JWT, cuya firma y fecha ya se validaron). Solo lo usan
#las acciones de seguridad y las palancas del panel/visor: el resto responde "Base de datos no disponible".
#R8A-01: también lo escriben las rutas que revocan (cambiar rol o contraseña, borrar el usuario) con lo que
#acaban de guardar: con la base caída justo después, el token viejo ya no entra. Cada entrada lleva una
#generación: una lectura que empezó ANTES de una revocación no la pisa con el dato viejo al terminar.
roles_confirmados: dict[str, tuple[int | None, str | None, float, int]] = {}
candado_roles = threading.Lock()
max_roles_confirmados = 5000
rol_confirmado_vigencia_s = expire_time_hours * 3600.0
_generacion_roles = 0


def generacion_roles() -> int:
    """Generación actual de roles_confirmados: tómala ANTES de leer la base y pásala a recordar_rol."""
    with candado_roles:
        return _generacion_roles


def recordar_rol(nombre, guardado: dict | None, desde: int | None = None):
    """Guarda lo que dijo la base de ese nombre (None = no existe). desde: generación tomada antes de leer;
    si otra escritura llegó después (una revocación por HTTP), esta lectura ya es vieja y no se guarda."""
    global _generacion_roles
    if not isinstance(nombre, str):
        return
    datos = (None, None) if guardado is None else (guardado.get("token_version") or 0, guardado.get("role"))
    with candado_roles:
        previo = roles_confirmados.get(nombre)
        if desde is not None and previo is not None and previo[3] > desde:
            return
        _generacion_roles += 1
        roles_confirmados.pop(nombre, None)       # al final del orden: los más viejos salen primero
        roles_confirmados[nombre] = (*datos, time.monotonic(), _generacion_roles)
        while len(roles_confirmados) > max_roles_confirmados:
            roles_confirmados.pop(next(iter(roles_confirmados)))


def rol_sin_base(token: dict, solo_confirmado: bool = False) -> str | None:
    """Rol para una acción de seguridad cuando Mongo no responde. No toca la base.
    None si el token venció o si lo último que dijo la base es que ese usuario ya no existe o que su
    token_version cambió. Si la base nunca se leyó para ese nombre (API recién arrancada), vale el rol del
    JWT ya validado: con la base caída no hay cómo saber más, y negar un PARO es peor. Con solo_confirmado
    (las palancas, R8A-01) ese caso da None: mover el dron pide un rol que la base confirmó antes."""
    exp = token.get("exp")
    if isinstance(exp, (int, float)) and exp <= time.time():
        return None
    rol_token = token.get("role")
    with candado_roles:
        guardado = roles_confirmados.get(token.get("name"))
    if guardado is None or time.monotonic() - guardado[2] > rol_confirmado_vigencia_s:
        return None if solo_confirmado else rol_token
    version, rol_base = guardado[0], guardado[1]
    if version is None or (token.get("tv") or 0) != version:
        return None
    return rol_token if rank_of(rol_token) <= rank_of(rol_base) else rol_base


async def rol_tolerante_async(token: dict, permitir_sin_base: bool) -> tuple[str | None, bool]:
    """(rol, confirmado_en_base). Con la base caída: si permitir_sin_base, (rol_sin_base, False); si no,
    vuelve a lanzar el PyMongoError."""
    try:
        return await rol_efectivo_async(token), True
    except PyMongoError:
        if not permitir_sin_base:
            raise
        return rol_sin_base(token), False

#Fabrica de dependencias por rol minimo: deja pasar al rol pedido y a todos los superiores.
#Va encima de verify_user_Depends, asi los tokens de maquina siguen bloqueados.
#Un rol desconocido vale 0 y nunca llega al minimo, igual que antes con las cadenas de "or"
def requiere_rol(rol_minimo: str):
    rango_minimo = role_rank[rol_minimo]
    async def verificar_rol(token:dict = Depends(verify_user_Depends)):
        rol = await rol_efectivo_async(token)
        if rol is None:
            #401: el panel lo toma como sesión terminada y vuelve al login, que es lo correcto
            raise HTTPException(status.HTTP_401_UNAUTHORIZED,detail="User not found")
        if rank_of(rol) < rango_minimo:
            raise HTTPException(status.HTTP_403_FORBIDDEN,detail="Role insuficiente")
        #Las rutas deciden con token["role"] (can_see_user, can_manage_user...): va el rol vigente
        return {**token, "role": rol}
    return verificar_rol

#Alias con los nombres de siempre: los routers los importan por nombre
verify_role_Depends_O5 = requiere_rol("O5-1")
verify_role_Depends_4 = requiere_rol("4")
verify_role_Depends_3 = requiere_rol("3")
verify_role_Depends_2 = requiere_rol("2")
verify_role_Depends_1 = requiere_rol("1")

#Rutas que usan tanto el dron como los ingenieros desde el panel (telemetria, misiones)
async def verify_machine_or_role_4(token:dict = Depends(verify_token_Depends)):
    if token.get("type") == "machine":
        if token.get("role") != "4":
            raise HTTPException(status.HTTP_403_FORBIDDEN, detail="Role insuficiente")
        #Igual que en el WebSocket: una máquina borrada no sigue usando su token de 24 h
        from Library import ws_bm
        #...ni uno emitido antes de rotar su clave (token_version, auditoría R2A-03)
        if not await asyncio.to_thread(ws_bm.machine_token_current, token):
            raise HTTPException(status.HTTP_401_UNAUTHORIZED, detail="Machine token revoked or machine not found")
        return token
    if token.get("type") != "user":
        raise HTTPException(status.HTTP_403_FORBIDDEN, detail="Role insuficiente")
    rol = await rol_efectivo_async(token)
    if rol is None:
        raise HTTPException(status.HTTP_401_UNAUTHORIZED, detail="User not found")
    if rol not in ("4", "O5-1"):
        raise HTTPException(status.HTTP_403_FORBIDDEN, detail="Role insuficiente")
    return {**token, "role": rol}

#Un usuario solo ve a los de su nivel o inferior. Un rol desconocido o vacío en la base (documento
#importado a mano, por ejemplo "admin") solo lo ve y gestiona un O5-1 (auditoría L1-11)
def can_see_user(token:dict, target_role):
    if target_role not in role_rank:
        return rank_of(token.get("role")) == top_rank
    return rank_of(target_role) <= rank_of(token.get("role"))

#Solo gestiona a los de nivel inferior; O5-1 gestiona a todos (a otro O5-1 solo confirmando su
#propia contraseña: lo revisa user_rt.pedir_confirmacion)
def can_manage_user(token:dict, target_role):
    own_rank = rank_of(token.get("role"))
    if target_role not in role_rank:
        return own_rank == top_rank
    return own_rank == top_rank or rank_of(target_role) < own_rank

#Solo asigna roles inferiores al suyo; O5-1 asigna cualquiera
def can_assign_role(token:dict, role):
    if role not in role_rank:
        return False
    own_rank = rank_of(token.get("role"))
    return own_rank == top_rank or role_rank[role] < own_rank
