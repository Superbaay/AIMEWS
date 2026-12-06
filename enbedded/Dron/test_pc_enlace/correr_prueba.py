"""
correr_prueba.py — compila y corre las pruebas en la PC de la parte pura de main/enlace_api.c.

  python correr_prueba.py

1. gcc (MSYS2) compila prueba_enlace.c, que incluye ../main/enlace_api.c con
   -DENLACE_API_PRUEBA_PC (la parte de ESP-IDF no se compila).
   Si ya existen components/control/pid.c y mezclador.c (B-CONTROL) se enlazan los
   REALES; si no, stub_control.c imita sus reglas.
2. Corre el programa: sus REVISA() deben pasar todos.
3. Cada línea "JSON <nombre> <texto>" se valida con json.loads y la telemetría se
   compara campo por campo con el ejemplo de PROTOCOLO.md §2.2.
"""
import json
import pathlib
import subprocess
import sys

AQUI = pathlib.Path(__file__).resolve().parent
DRON = AQUI.parent
CONTROL = DRON / "components" / "control"
SALIDA = AQUI / "build"


def compilar() -> pathlib.Path:
    SALIDA.mkdir(exist_ok=True)
    exe = SALIDA / "prueba_enlace.exe"
    fuentes = [str(AQUI / "prueba_enlace.c")]
    defines = []
    reales = []
    if (CONTROL / "pid.c").exists():
        fuentes.append(str(CONTROL / "pid.c"))
        defines.append("-DCON_PID_REAL")
        reales.append("pid.c")
    if (CONTROL / "mezclador.c").exists():
        fuentes.append(str(CONTROL / "mezclador.c"))
        defines.append("-DCON_MEZCLADOR_REAL")
        reales.append("mezclador.c")
    # geocerca.c (B4): parsear_mision usa sus reglas (geocerca_valida_plan).
    fuentes.append(str(CONTROL / "geocerca.c"))
    if len(reales) < 2:
        fuentes.append(str(AQUI / "stub_control.c"))
    print("control real:", reales or "ninguno (stub)")
    cmd = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-g",
           "-fsanitize=undefined", "-fno-sanitize-recover",
           f"-I{DRON / 'main'}", f"-I{CONTROL / 'include'}", *defines, *fuentes, "-lm", "-o", str(exe)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        # El gcc de MSYS2 ucrt64 no trae libubsan (el enlazador falla): se reintenta sin él.
        print("(sin -fsanitize: " + r.stderr.strip().splitlines()[-1] + ")")
        cmd = [c for c in cmd if "sanitize" not in c]
        r = subprocess.run(cmd, capture_output=True, text=True)
    print(" ".join(cmd))
    if r.returncode != 0:
        print(r.stdout, r.stderr)
        sys.exit("ERROR: no compila")
    if r.stderr.strip():
        print(r.stderr)
    return exe


# Forma EXACTA de PROTOCOLO.md §2.2 (los valores dan igual, importan claves y tipos).
TELEMETRIA_PROTOCOLO = json.loads("""
{"tipo":"telemetria","datos":{
  "acelerometer_gyroscope":{"pitch_angle":0.0,"roll_angle":0.0,"yaw_angle":0.0,
                            "pitch_velocity":0.0,"roll_velocity":0.0,"yaw_velocity":0.0},
  "vuelo":{"estado":"DESARMADO","modo":"vuelo","motores_us":[1000,1000,1000,1000],
           "potencia":0.0,"failsafe":false,"ms_sin_control":0,"lazo_hz":1000,"saturado":false,
           "tabla_empuje":false,"fuente_empuje":"lineal","bateria_baja":false,"geocerca":{"activa":false}},
  "batery":{"voltaje":12.4,"celdas":3},
  "barometer":{"pressure":781.53,"temperature":24.1,"altitude":0.0},
  "gps":{"latitude":19.4326077,"longitude":-99.133208,"altitude":2240.5,"speed":0.3,
         "fix":true,"fix_type":3,"satellites":9,"satellites_in_view":14,"hdop":0.9},
  "lidar_distance":{"distance":1.23,"strength":120}
 },
 "comparacion":{"kalman":{"alabeo":0.0,"cabeceo":0.0},"complementario":{"alabeo":0.0,"cabeceo":0.0}},
 "frecuencias":{"lazo_hz":1000,"barometro_hz":89.0,"gps_hz":5.0,"lidar_hz":100},
 "diagnostico":{"rssi":-55,"imu_errores_i2c":0,"lazo_atraso_max_us":0,
                "barometro_errores_i2c":0,"gps_frases_malas":0,"lidar_tramas_malas":0}}
""")


def misma_forma(a, b, ruta="") -> list[str]:
    """Diferencias de claves y tipos entre a (generado) y b (protocolo)."""
    errores = []
    if isinstance(b, dict):
        if not isinstance(a, dict):
            return [f"{ruta}: se esperaba objeto"]
        if set(a) != set(b):
            errores.append(f"{ruta}: claves {sorted(a)} != {sorted(b)}")
        for k in b:
            if k in a:
                errores += misma_forma(a[k], b[k], f"{ruta}.{k}")
    elif isinstance(b, list):
        if not isinstance(a, list) or len(a) != len(b):
            return [f"{ruta}: se esperaba lista de {len(b)}"]
        for i, (x, y) in enumerate(zip(a, b)):
            errores += misma_forma(x, y, f"{ruta}[{i}]")
    elif isinstance(b, bool):
        if not isinstance(a, bool):
            errores.append(f"{ruta}: se esperaba bool")
    elif isinstance(b, (int, float)):
        if isinstance(a, bool) or not isinstance(a, (int, float)):
            errores.append(f"{ruta}: se esperaba número, llegó {a!r}")
    elif isinstance(b, str) and not isinstance(a, str):
        errores.append(f"{ruta}: se esperaba texto")
    return errores


def main() -> int:
    sys.stdout.reconfigure(encoding="utf-8")   # la consola de Windows no es UTF-8 por defecto
    exe = compilar()
    r = subprocess.run([str(exe)], capture_output=True, text=True, encoding="utf-8", errors="replace")
    fallos = 0
    mensajes = {}
    for linea in r.stdout.splitlines():
        if linea.startswith("JSON "):
            _, nombre, texto = linea.split(" ", 2)
            try:
                mensajes[nombre] = json.loads(texto)
                print(f"json ok  {nombre:26s} {len(texto.encode()):5d} B")
            except json.JSONDecodeError as e:
                fallos += 1
                print(f"JSON INVÁLIDO {nombre}: {e}\n  {texto}")
        else:
            print(linea)
    if r.returncode != 0:
        fallos += 1
        print(f"el programa salió con {r.returncode}")

    def revisa(cond, texto):
        nonlocal fallos
        print(("ok    " if cond else "FALLA ") + texto)
        fallos += 0 if cond else 1

    t = mensajes.get("telemetria", {})
    dif = misma_forma(t, TELEMETRIA_PROTOCOLO)
    revisa(not dif, "telemetria con la forma exacta de PROTOCOLO.md §2.2 " + "; ".join(dif))
    revisa(t.get("datos", {}).get("acelerometer_gyroscope", {}).get("roll_angle") == 1.25, "roll_angle = alabeo Kalman")
    revisa(t.get("datos", {}).get("acelerometer_gyroscope", {}).get("pitch_angle") == -2.5, "pitch_angle = cabeceo Kalman")
    revisa(t.get("datos", {}).get("vuelo", {}).get("modo") == "banco", "vuelo.modo")
    revisa(t.get("datos", {}).get("vuelo", {}).get("fuente_empuje") == "curvas"
           and t["datos"]["vuelo"].get("bateria_baja") is True, "vuelo.fuente_empuje y vuelo.bateria_baja (B4)")
    revisa(mensajes.get("telemetria_estado_raro", {}).get("datos", {}).get("vuelo", {}).get("fuente_empuje") == "lineal",
           "fuente_empuje fuera de rango -> lineal")
    grande = mensajes.get("telemetria_grande", {})
    # "geocerca" cambia de claves según el estado (R2F-02): se compara aparte.
    proto_sin_geo = json.loads(json.dumps(TELEMETRIA_PROTOCOLO))
    proto_sin_geo["datos"]["vuelo"].pop("geocerca")
    geo_grande = grande.get("datos", {}).get("vuelo", {}).pop("geocerca", {})
    revisa(not misma_forma(grande, proto_sin_geo)
           and set(geo_grande) == {"activa", "mision", "vigilando", "fin_pendiente", "distancia_m", "altura_m"},
           "telemetría peor caso cabe y conserva la forma")
    tg = mensajes.get("telemetria_geocerca", {}).get("datos", {}).get("vuelo", {}).get("geocerca", {})
    revisa(tg == {"activa": True, "mision": 41, "vigilando": True, "fin_pendiente": False, "distancia_m": 87,
                  "altura_m": 12.3}, "R2F-02: geocerca real en la telemetría")
    revisa(mensajes.get("estado_dron_geocerca", {}).get("geocerca") == {"activa": False},
           "R2F-02: geocerca en estado_dron")
    s = mensajes.get("telemetria_sin_imu", {})
    revisa("acelerometer_gyroscope" not in s.get("datos", {}) and "batery" not in s.get("datos", {}),
           "sin IMU ni batería: esos bloques no van")
    revisa(s.get("comparacion", {}).get("complementario", {}).get("alabeo", 0) is None, "NaN -> null")
    revisa(t.get("datos", {}).get("gps", {}).get("latitude") == 19.4326077, "GPS con 7 decimales (double)")
    sf = mensajes.get("telemetria_gps_sin_fix", {}).get("datos", {})
    revisa(sf.get("gps", {}).get("latitude", 0) is None and sf.get("gps", {}).get("fix") is False
           and "lidar_distance" not in sf and "barometer" not in sf,
           "GPS sin fix -> posición null; LiDAR sin medida y barómetro sin init no van")
    revisa("frecuencias" not in s and "gps" not in s.get("datos", {}), "sin sensores (NULL): sin sus bloques")
    revisa(mensajes.get("telemetria_estado_raro", {}).get("datos", {}).get("vuelo", {}).get("estado") == "ERROR",
           "estado fuera de rango -> ERROR")
    e = mensajes.get("estado_dron", {})
    revisa(e.get("armado") is True and e.get("estado") == "ARMADO" and e.get("modo") == "banco",
           "estado_dron armado/estado/modo")
    revisa(e.get("motivo") == "no 'nivelado' ' x", "estado_dron motivo saneado: comillas y barras -> ' (R3F-09)")
    revisa(e.get("arranque") == "00000000", "estado_dron.arranque (R3F-06; en la PC 0)")
    revisa(len(e.get("acciones", [])) == 15 and "probar_motor" in e["acciones"] and "cero_altura" in e["acciones"]
           and "iniciar_mision" in e["acciones"] and "abortar_mision" in e["acciones"],
           "estado_dron 15 acciones (con cero_altura, iniciar_mision y abortar_mision)")
    revisa(e.get("max_mensaje") == 4096, "estado_dron declara max_mensaje 4096 (contrato mapa §7.4)")
    revisa(e.get("sensores") == ["acelerometer_gyroscope", "batery", "barometer", "gps", "lidar_distance"],
           "estado_dron anuncia los 3 sensores")
    e0 = mensajes.get("estado_dron_sin_sensores", {})
    revisa(len(e0.get("acciones", [])) == 14 and e0.get("sensores") == ["acelerometer_gyroscope", "batery"],
           "estado_dron sin sensores: 14 acciones")
    revisa(mensajes.get("estado_dron_motivo_lleno", {}).get("motivo") == "a" * 47, "motivo sin '\\0' se corta a 47")
    so = mensajes.get("estado_dron_sin_ota", {})
    revisa("ota" not in so.get("acciones", ["ota"]) and len(so.get("acciones", [])) == 14,
           "L5-13: sin TLS no se anuncia ota (14 acciones)")
    mi = mensajes.get("mision_iniciada", {})
    revisa(mi.get("tipo") == "mision" and mi.get("evento") == "iniciada" and mi.get("mission_number") == 41
           and mi.get("mision") == "inundado" and mi.get("total") == 50, "evento iniciada con mission_number (§7.3)")
    mr = mensajes.get("mision_rechazada", {})
    revisa(mr.get("evento") == "rechazada" and mr.get("mission_number") == 8 and "mision" not in mr
           and mr.get("motivo") == 'waypoint 1: "lejos"', "evento rechazada con mission_number y motivo escapado")
    revisa("mission_number" not in mensajes.get("mision_rechazada_sin_numero", {"mission_number": 1}),
           "rechazo sin mission_number legible: no se inventa uno")
    ao = mensajes.get("aviso_ota", {})
    revisa(ao == {"tipo": "ota", "estado": "descargando", "version": "0.1.8", "version_actual": "0.1.7",
                  "porcentaje": 40}, "L5-11: aviso ota con la forma de siempre")
    ad = mensajes.get("aviso_ota_detalle", {})
    revisa(ad.get("detalle") == 'downgrade: "x" \\ y' and ad.get("version") == '0."1' and "porcentaje" not in ad,
           "L5-11: aviso ota escapa comillas y barras")
    p = mensajes.get("pid_ok", {})
    revisa(set(p.get("pid", {})) == {"alabeo", "cabeceo", "guinada", "nivel_alabeo", "nivel_cabeceo"}
           and p.get("guardado") is True and p.get("error") is None, "pid forma §2.3")
    revisa(p.get("pid", {}).get("alabeo") == {"kp": 0.002, "ki": 0, "kd": 0}, "pid valores (%g)")
    revisa(mensajes.get("pid_error", {}).get("guardado") is False and "cabeceo" in mensajes["pid_error"]["error"],
           "pid con error")
    revisa(mensajes.get("pid_pendiente", {}).get("guardar_al_desarmar") is True, "pid pendiente de guardar")
    em = mensajes.get("empuje_ok", {})
    revisa(em.get("us") == [1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800] and len(em.get("gramos", [])) == 4
           and all(len(f) == 8 for f in em["gramos"]) and em.get("valida") is True and em.get("comun_g") == 500.0
           and em.get("guardado") is True and em.get("error") is None, "empuje forma §2.4")
    revisa(mensajes.get("empuje_vacia", {}).get("valida") is False, "empuje sin tabla")
    a = mensajes.get("autoprueba", {})
    revisa(a.get("resultado", {}).get("acelerometer_gyroscope") is True and a["resultado"].get("esc_motor") is True,
           "autoprueba IMU >= 900 Hz y ESC")
    revisa(all(a.get("resultado", {}).get(k) is True for k in ("barometer", "gps", "lidar_distance"))
           and a.get("detalle", {}).get("gps_fix") is True, "autoprueba barómetro/GPS/LiDAR")
    revisa(mensajes.get("autoprueba_lenta", {}).get("resultado", {}).get("acelerometer_gyroscope") is False,
           "autoprueba IMU a 850 Hz falla")
    revisa(mensajes.get("autoprueba_lenta", {}).get("resultado", {}).get("gps") is False,
           "autoprueba sin sensores: false")
    print(f"\n{'TODO OK' if fallos == 0 else f'{fallos} FALLOS'}")
    return 1 if fallos else 0


if __name__ == "__main__":
    sys.exit(main())
