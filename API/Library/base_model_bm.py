import re
from pydantic import AfterValidator, AliasChoices, BaseModel, BeforeValidator, Field
from datetime import datetime
from typing import Annotated, Literal
#db se re-exporta: varios routers hacen "from Library.base_model_bm import db"
from Library.db_bm import db  # noqa: F401 - re-exportado (ver comentario)

#-------------------------------------------------
#Reglas para datos NUEVOS (altas y cambios). No se aplican al leer de la base ni al iniciar sesión,
#así los usuarios y máquinas que ya existen siguen funcionando aunque no las cumplan (auditoría L1-03)
#-------------------------------------------------
#Nombre: 3 a 40 letras ASCII, dígitos, "_", "." o "-". Sin espacios ni homóglifos Unicode que hagan
#dos cuentas que se ven iguales
patron_nombre = re.compile(r"[A-Za-z0-9_.-]{3,40}")
min_password = 8
max_password_bytes = 72         # bcrypt no usa más (ver security_bm.max_password_bytes)
#Teléfono: se guardan solo dígitos con "+" opcional al inicio (7 a 15 dígitos, E.164)
patron_telefono = re.compile(r"\+?[0-9]{7,15}")


def validar_nombre_nuevo(valor: str) -> str:
    valor = valor.strip()
    if not patron_nombre.fullmatch(valor):
        raise ValueError("El nombre debe tener de 3 a 40 caracteres: letras sin acentos, números, '_', '.' o '-'")
    return valor


def validar_password_nueva(valor: str) -> str:
    if len(valor) < min_password:
        raise ValueError(f"La contraseña debe tener al menos {min_password} caracteres")
    if len(valor.encode("utf-8")) > max_password_bytes:
        raise ValueError(f"La contraseña no puede pasar de {max_password_bytes} bytes "
                         "(las letras con acento o la ñ ocupan 2)")
    return valor


def telefono_a_texto(valor):
    """Compatibilidad: antes phone_number era int y así quedó en documentos viejos (y el panel lo
    manda como número). Un int se convierte a texto; un bool no es un teléfono."""
    if isinstance(valor, bool):
        raise ValueError("phone_number no puede ser booleano")
    if isinstance(valor, int):
        return str(valor)
    return valor


def validar_telefono_nuevo(valor):
    valor = telefono_a_texto(valor)
    if valor is None:
        return None
    if not isinstance(valor, str):
        raise ValueError("phone_number debe ser texto")
    limpio = re.sub(r"[\s().-]", "", valor)
    if not limpio:
        return None
    if not patron_telefono.fullmatch(limpio):
        raise ValueError("El teléfono debe tener de 7 a 15 dígitos (con '+' opcional al inicio)")
    return limpio


#Tipos con la validación incluida (Annotated), reutilizables en varios modelos
nombre_nuevo = Annotated[str, AfterValidator(validar_nombre_nuevo)]
password_nueva = Annotated[str, AfterValidator(validar_password_nueva)]
telefono_guardado = Annotated[str | None, BeforeValidator(telefono_a_texto)]
telefono_nuevo = Annotated[str | None, BeforeValidator(validar_telefono_nuevo)]


#-------------------------------------------------
#user model for the database
class user(BaseModel):
    name : str
    company: str | None = None
    password : str
    email  : str | None = None
    date : datetime
    phone_number : telefono_guardado = None
    role : str | None = None
    exp : str | None = None
    #Literal: un usuario solo puede ser "user"; el cliente no puede mandar "machine"
    type : Literal["user"] = "user"
    #Versión de credenciales: sube al cambiar contraseña o rol (ver security_bm.create_token)
    token_version : int = 0

#Alta de usuario (POST /user): solo lo que decide quien da de alta. Fecha, tipo y versión los pone
#la API; si el panel manda "date" o "exp" se ignoran
class user_new(BaseModel):
    name : nombre_nuevo
    company: str | None = Field(None, max_length=100)
    password : password_nueva
    email  : str | None = Field(None, max_length=254)
    phone_number : telefono_nuevo = None
    role : str | None = None
    #Contraseña de quien da el alta (auditoría R2A-01): un token O5-1 robado no basta para crear cuentas.
    #Nunca se guarda (main.new_user la excluye del documento)
    password_actual : str | None = Field(None, exclude=True)

class user_not_password(BaseModel):
    name : str
    company: str | None = None
    email  : str | None = None
    date : datetime
    phone_number : telefono_guardado = None
    role : str | None = None

#PATCH /user/update_user: solo datos de perfil. "date" y "role" se aceptan y se ignoran (el panel
#manda el usuario completo)
class user_update(BaseModel):
    name : str
    company: str | None = Field(None, max_length=100)
    email  : str | None = Field(None, max_length=254)
    phone_number : telefono_nuevo = None
    #Solo al editar el perfil de OTRO O5-1 (R3A-04)
    password_actual : str | None = None

class name(BaseModel):
    name : str
    #Solo para tocar a otro O5-1: la contraseña de quien hace el cambio (ver user_rt)
    password_actual : str | None = None
class name_password(BaseModel):
    name : str
    password : password_nueva
    #Contraseña ACTUAL de quien hace el cambio. Obligatoria al cambiar la propia; también al cambiar
    #la de otro, salvo un O5-1 cambiando la de alguien de menor rango (ver user_rt)
    password_actual : str | None = None
class name_role(BaseModel):
    name : str
    role : str
    password_actual : str | None = None

#-------------------------------------------------
#Engineer log
#Nombres corregidos (owner, hypothesis). Compatibilidad: se LEEN también los nombres viejos mal escritos
#(documentos sin migrar y clientes viejos); se ESCRIBEN solo los nuevos (model_dump usa el nombre del
#campo). Los documentos viejos se migran con python -m Library.migrar_campos --aplicar
campo_owner = Field(validation_alias=AliasChoices("owner", "onwer"))
campo_hypothesis = Field(validation_alias=AliasChoices("hypothesis", "hipothesis"))


class media(BaseModel):
    filename : str
    content_type : str
    url_path : str
    owner : str = campo_owner
class engineer_log(BaseModel):
    name : str
    owner : str = campo_owner
    number : int #auto increment
    problem : str
    hypothesis : str = campo_hypothesis
    solution : str
    result : str
    evidence : list[media] | None = None
    next_steps : str | None = None
    date_creation : datetime
    date_update : datetime | None = None
    log : str

#Lo que manda el panel al crear un registro. owner, number, fechas y evidence los pone la API:
#la evidencia solo entra por POST /engineer_log/evidence, que valida el archivo (auditoría L3-04).
#Si el panel manda esos campos se ignoran
class engineer_log_in(BaseModel):
    name : str
    problem : str
    hypothesis : str = campo_hypothesis
    solution : str
    result : str
    next_steps : str | None = None
    log : str
#-------------------------------------------------
#Machine model for the database

class machine(BaseModel):
    name : str
    number : int #auto increment
    password : str
    role : str | None = None
    model : str #esp32 s3, esp32 s2,etc
    description : str | None = None
    date_creation : datetime
    date_updated : datetime | None = None
    last_use : datetime | None = None
    last_user : str | None = None
    type : Literal["machine"] = "machine"
    token_version : int = 0

class machine_not_password(BaseModel):
    name : str
    number : int #auto increment
    model : str #esp32 s3, esp32 s2,etc
    description : str | None = None
    date_creation : datetime
    date_updated : datetime | None = None
    last_use : datetime | None = None
    last_user : str | None = None

#Datos que manda el panel: number, fechas y rol los pone la API
class machine_new(BaseModel):
    name : nombre_nuevo
    password : password_nueva
    model : str
    description : str | None = None
    #Contraseña del O5-1 que da el alta (R3A-02): un token robado no crea credenciales de máquina.
    #exclude=True: nunca llega al documento guardado
    password_actual : str | None = Field(None, exclude=True)

class machine_update(BaseModel):
    number : int
    name : str
    model : str
    description : str | None = None
    #Solo al cambiar el nombre (identidad del dron): contraseña del O5-1 (R4A-02)
    password_actual : str | None = Field(None, exclude=True)

class machine_number(BaseModel):
    number : int
    password_actual : str | None = Field(None, exclude=True)     # R3A-02

class machine_password(BaseModel):
    number : int
    password : password_nueva
    password_actual : str | None = Field(None, exclude=True)     # R3A-02
#information about the machine and its sensors
class auto_test_machine(BaseModel):
    microcontroller : bool
    acelerometer_gyroscope : bool
    magnetometer : bool
    barometer : bool
    gps : bool
    lidar_distance : bool
    servo_motor : bool
    camera : bool
    esc_motor : bool
    name : str | None = None #name of the machine
    date : datetime | None = None

class acelerometer_gyroscope_data(BaseModel):
    pitch_angle : float #grados
    roll_angle : float #grados
    yaw_angle : float #grados
    pitch_velocity : float #grados/s
    roll_velocity : float #grados/s
    yaw_velocity : float #grados/s
    date : datetime | None = None

class magnetometer_data(BaseModel):
    x : float
    y : float
    z : float
    date : datetime | None = None

class barometer_data(BaseModel):
    pressure : float #hPa
    temperature : float #C
    altitude : float #m
    date : datetime | None = None

class gps_data(BaseModel):
    #Sin fix el GPS no tiene posición: estos cuatro llegan en null (nunca 0,0 falso)
    latitude : float | None = None
    longitude : float | None = None
    altitude : float | None = None #m sobre el nivel del mar
    speed : float | None = None #m/s
    #Calidad de la señal: llegan siempre que el GPS responda, aunque no haya fix
    fix : bool = False
    fix_type : int | None = None #1 sin fix, 2 = 2D, 3 = 3D
    satellites : int | None = None #satélites usados en la solución
    satellites_in_view : int | None = None #satélites que el GPS ve en el cielo
    hdop : float | None = None #dilución horizontal: < 2 buena, > 5 mala
    date : datetime | None = None
class lidar_distance_data(BaseModel):
    distance : float #m, mediana de las últimas 5 medidas válidas
    strength : int | None = None #fuerza de la señal del TF Mini Plus: < 100 poco fiable
    date : datetime | None = None

class batery_6s(BaseModel):
    voltage : float
    current : float
    temperature : float
    date : datetime | None = None
    c1 : float
    c2 : float
    c3 : float
    c4 : float
    c5 : float
    c6 : float

class sensor_data(BaseModel):
    acelerometer_gyroscope : acelerometer_gyroscope_data
    magnetometer : magnetometer_data
    barometer : barometer_data
    gps : gps_data
    lidar_distance : lidar_distance_data
    batery : batery_6s
    date : datetime | None = None
    machine_name : str | None = None

#machine mision data
class coordinates(BaseModel):
    latitude : float
    longitude : float
    altitude : float | None = None

class machine_mision_data(BaseModel):
    number : int | None = None
    start_date : datetime | None = None
    end_date : datetime | None = None
    description : str | None = None
    status : str | None = None
    sensors : list[str] | None = None
    name : str
    last_update : datetime | None = None
    coordinates_list : list[coordinates] = []


