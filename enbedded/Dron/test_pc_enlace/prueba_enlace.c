/*
 * prueba_enlace.c — pruebas en la PC (gcc) de la PARTE 1 de main/enlace_api.c:
 * lector de JSON, parseo de pid / tabla_empuje / ejes / comandos y armado de los
 * mensajes del dron. Se incluye el .c directamente con ENLACE_API_PRUEBA_PC para
 * llegar a sus funciones "static" sin cambiar el firmware.
 *
 * Los mensajes que arma el dron se imprimen como líneas "JSON <nombre> <texto>":
 * correr_prueba.py los valida con json.loads y compara la forma con PROTOCOLO.md.
 * Uso:  python correr_prueba.py
 */
#define ENLACE_API_PRUEBA_PC 1
#include "../main/enlace_api.c"

#include <stdio.h>

static int fallos, pruebas;

#define REVISA(cond)                                                              \
    do {                                                                          \
        pruebas++;                                                                \
        if (!(cond)) {                                                            \
            fallos++;                                                             \
            printf("FALLA %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                         \
    } while (0)

#define CASI(a, b) (fabsf((a) - (b)) < 1e-6f)

static json_trozo_t objeto(const char *texto)
{
    json_trozo_t o = {0};
    if (!json_objeto_completo(texto, strlen(texto), &o)) o.ini = o.fin = NULL;
    return o;
}

static void imprimir_json(const char *nombre, const char *m, int n)
{
    if (n < 0) {
        printf("FALLA armar %s: desborde\n", nombre);
        fallos++;
        return;
    }
    printf("JSON %s %.*s\n", nombre, n, m);
}

/* ------------------------------------------------------------ lector JSON */
static void prueba_lector(void)
{
    // El fallo del lector del ejemplo: "pid" aparece primero como VALOR de "action".
    const char *t = "{\"tipo\":\"comando\",\"action\":\"pid\",\"pid\":{\"alabeo\":{\"kp\":0.004}},\"from\":\"x\"}";
    json_trozo_t o = objeto(t), v;
    REVISA(o.ini != NULL);
    REVISA(json_miembro(o, "pid", &v) && json_es_objeto(v));
    char s[32];
    REVISA(json_campo_texto(o, "action", s, sizeof(s)) && strcmp(s, "pid") == 0);
    // "kp" existe anidado, pero NO en el primer nivel.
    REVISA(!json_miembro(o, "kp", &v));
    // La misión trae otro "tipo" anidado: se lee el de primer nivel.
    json_trozo_t m = objeto("{\"mision\":{\"tipo\":\"seco\"},\"tipo\":\"comando\",\"action\":\"x\"}");
    REVISA(json_campo_texto(m, "tipo", s, sizeof(s)) && strcmp(s, "comando") == 0);
    // Espacios como los manda Python (json.dumps pone ", " y ": ").
    json_trozo_t py = objeto(" { \"tipo\" : \"auth_ok\" , \"machine\" : \"v1m_01\" } ");
    REVISA(json_campo_texto(py, "tipo", s, sizeof(s)) && strcmp(s, "auth_ok") == 0);
    // Comillas escapadas dentro de un texto no rompen el recorrido.
    json_trozo_t esc = objeto("{\"from\":\"a\\\"b}\",\"tipo\":\"comando\"}");
    REVISA(esc.ini != NULL && json_campo_texto(esc, "tipo", s, sizeof(s)) && strcmp(s, "comando") == 0);
    REVISA(!json_campo_texto(esc, "from", s, sizeof(s)));   // texto con '\' se rechaza
    // Mal formados: se rechazan enteros.
    REVISA(objeto("{\"tipo\":\"comando\"").ini == NULL);         // sin cerrar
    REVISA(objeto("{\"tipo\":\"comando\"}}").ini == NULL);       // basura al final
    REVISA(objeto("{\"tipo\" \"comando\"}").ini == NULL);        // sin ':'
    REVISA(objeto("[1,2]").ini == NULL);                         // no es objeto
    REVISA(objeto("{\"a\":[[[[[[[[[[1]]]]]]]]]]}").ini == NULL); // demasiado profundo
    REVISA(objeto("{}").ini != NULL);
    // Números.
    float x;
    json_trozo_t n = objeto("{\"a\":-1.5e-3,\"b\":true,\"c\":1e999,\"d\":\"3\",\"e\":null}");
    REVISA(json_miembro(n, "a", &v) && json_numero(v, &x) && CASI(x, -1.5e-3f));
    REVISA(json_miembro(n, "b", &v) && !json_numero(v, &x));
    REVISA(json_miembro(n, "c", &v) && !json_numero(v, &x));     // infinito
    REVISA(json_miembro(n, "d", &v) && !json_numero(v, &x));     // texto, no número
    REVISA(json_miembro(n, "e", &v) && !json_numero(v, &x));
    long e;
    json_trozo_t en = objeto("{\"m\":3,\"f\":1.5}");
    REVISA(json_campo_entero(en, "m", &e) && e == 3);
    REVISA(!json_campo_entero(en, "f", &e));
}

/* ------------------------------------------------------------------ pid */
static void prueba_pid(void)
{
    const ganancias_pid_t defecto[NUM_EJES_PID] = PID_DEFECTO;
    ganancias_pid_t salida[NUM_EJES_PID];
    char error[96];
    json_trozo_t pid;

    // Ejemplo del panel (drone_ws_rt.py) + "altitud", que este firmware no entiende.
    json_trozo_t o = objeto("{\"tipo\":\"comando\",\"action\":\"pid\",\"pid\":{\"alabeo\":{\"kp\":0.004,\"ki\":0.1,"
                            "\"kd\":0.001},\"altitud\":{\"kp\":1,\"ki\":0,\"kd\":0.1},\"nivel_cabeceo\":{\"kp\":4}},"
                            "\"from\":\"superbaay\"}");
    REVISA(json_miembro(o, "pid", &pid));
    error[0] = '\0';
    REVISA(parsear_pid(pid, defecto, salida, error, sizeof(error)));
    REVISA(CASI(salida[PID_VEL_ALABEO].kp, 0.004f) && CASI(salida[PID_VEL_ALABEO].ki, 0.1f)
           && CASI(salida[PID_VEL_ALABEO].kd, 0.001f));
    // Lo que no vino se conserva (eje entero o una sola k).
    REVISA(CASI(salida[PID_VEL_CABECEO].kp, defecto[PID_VEL_CABECEO].kp));
    REVISA(CASI(salida[PID_VEL_GUINADA].kp, defecto[PID_VEL_GUINADA].kp));
    REVISA(CASI(salida[PID_NIVEL_CABECEO].kp, 4.0f) && CASI(salida[PID_NIVEL_CABECEO].ki, 0.0f));

    // Fuera de rango: false, y el motivo nombra el eje.
    o = objeto("{\"pid\":{\"alabeo\":{\"kp\":0.004},\"cabeceo\":{\"kp\":9}}}");
    json_miembro(o, "pid", &pid);
    REVISA(!parsear_pid(pid, defecto, salida, error, sizeof(error)) && strstr(error, "cabeceo") != NULL);
    // nivel_* con ki != 0 no vale.
    o = objeto("{\"pid\":{\"nivel_alabeo\":{\"kp\":3,\"ki\":0.5}}}");
    json_miembro(o, "pid", &pid);
    REVISA(!parsear_pid(pid, defecto, salida, error, sizeof(error)) && strstr(error, "nivel_alabeo") != NULL);
    // Negativo, texto, eje que no es objeto, ningún eje conocido.
    o = objeto("{\"pid\":{\"guinada\":{\"kd\":-0.1}}}");
    json_miembro(o, "pid", &pid);
    REVISA(!parsear_pid(pid, defecto, salida, error, sizeof(error)));
    o = objeto("{\"pid\":{\"guinada\":{\"kp\":\"0.1\"}}}");
    json_miembro(o, "pid", &pid);
    REVISA(!parsear_pid(pid, defecto, salida, error, sizeof(error)) && strstr(error, "guinada.kp") != NULL);
    o = objeto("{\"pid\":{\"alabeo\":3}}");
    json_miembro(o, "pid", &pid);
    REVISA(!parsear_pid(pid, defecto, salida, error, sizeof(error)));
    o = objeto("{\"pid\":{\"altitud\":{\"kp\":1}}}");
    json_miembro(o, "pid", &pid);
    REVISA(!parsear_pid(pid, defecto, salida, error, sizeof(error)));
    o = objeto("{\"pid\":[1,2]}");
    json_miembro(o, "pid", &pid);
    REVISA(!parsear_pid(pid, defecto, salida, error, sizeof(error)));

    // Respuesta: forma de PROTOCOLO.md §2.3.
    char m[768];
    imprimir_json("pid_ok", m, armar_pid(m, sizeof(m), defecto, true, NULL, NULL));
    imprimir_json("pid_error", m, armar_pid(m, sizeof(m), defecto, false, "cabeceo fuera de rango (\"kp\")", NULL));
    imprimir_json("pid_pendiente", m, armar_pid(m, sizeof(m), defecto, false, NULL, "\"guardar_al_desarmar\":true"));
}

/* --------------------------------------------------------- tabla de empuje */
static void prueba_tabla(void)
{
    tabla_empuje_t t;
    char error[96];
    json_trozo_t v;
    json_trozo_t o = objeto("{\"tipo\":\"comando\",\"action\":\"empuje_guardar\",\"tabla_empuje\":["
                            "[40,95,160,230,300,370,440,500],[45,100,170,240,310,380,450,520],"
                            "[50,110,180,250,330,400,470,540],[42,98,165,235,305,375,445,505]],\"from\":\"x\"}");
    REVISA(json_miembro(o, "tabla_empuje", &v));
    REVISA(parsear_tabla(v, &t, error, sizeof(error)));
    REVISA(t.valida && CASI(t.gramos[MOTOR_M1][0], 40.0f) && CASI(t.gramos[MOTOR_M4][7], 505.0f));
    REVISA(CASI(tabla_empuje_comun_g(&t), 500.0f));

    char m[768];
    imprimir_json("empuje_ok", m, armar_empuje(m, sizeof(m), &t, true, NULL));
    tabla_empuje_t vacia = {0};
    imprimir_json("empuje_vacia", m, armar_empuje(m, sizeof(m), &vacia, false, NULL));

    // 3 filas, 7 puntos, negativo, demasiado, no creciente (M3), texto.
    const char *malas[] = {
        "{\"t\":[[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8]]}",
        "{\"t\":[[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8]]}",
        "{\"t\":[[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[-1,2,3,4,5,6,7,8]]}",
        "{\"t\":[[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8000],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8]]}",
        "{\"t\":[[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[1,2,3,3,5,6,7,8],[1,2,3,4,5,6,7,8]]}",
        "{\"t\":[[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,\"8\"]]}",
        "{\"t\":[[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8],[1,2,3,4,5,6,7,8]]}",
        "{\"t\":{\"M1\":[1,2,3,4,5,6,7,8]}}",
    };
    for (size_t i = 0; i < sizeof(malas) / sizeof(malas[0]); i++) {
        json_trozo_t om = objeto(malas[i]);
        REVISA(om.ini != NULL && json_miembro(om, "t", &v));
        REVISA(!parsear_tabla(v, &t, error, sizeof(error)));
    }
    // El de M3 no creciente nombra a M3.
    json_trozo_t om = objeto(malas[4]);
    json_miembro(om, "t", &v);
    REVISA(!parsear_tabla(v, &t, error, sizeof(error)) && strstr(error, "M3") != NULL);
}

/* ------------------------------------------------------------ palancas */
static void prueba_palancas(void)
{
    palancas_t p;
    json_trozo_t v;
    json_trozo_t o = objeto("{\"tipo\":\"control\",\"action\":\"movimiento\",\"ejes\":{\"potencia\":0.5,"
                            "\"guinada\":-0.25,\"cabeceo\":0.1,\"alabeo\":-1},\"from\":\"superbaay\"}");
    REVISA(json_miembro(o, "ejes", &v) && parsear_palancas(v, &p));
    REVISA(CASI(p.potencia, 0.5f) && CASI(p.guinada, -0.25f) && CASI(p.cabeceo, 0.1f) && CASI(p.alabeo, -1.0f));
    // Fuera de -1..1 se limita; faltantes = 0.
    o = objeto("{\"ejes\":{\"potencia\":3,\"alabeo\":-7}}");
    REVISA(json_miembro(o, "ejes", &v) && parsear_palancas(v, &p));
    REVISA(CASI(p.potencia, 1.0f) && CASI(p.alabeo, -1.0f) && CASI(p.cabeceo, 0.0f) && CASI(p.guinada, 0.0f));
    // Un eje que no es número invalida el paquete.
    o = objeto("{\"ejes\":{\"potencia\":\"0.5\"}}");
    REVISA(json_miembro(o, "ejes", &v) && !parsear_palancas(v, &p));
    o = objeto("{\"ejes\":[0,0,0,0]}");
    REVISA(json_miembro(o, "ejes", &v) && !parsear_palancas(v, &p));
}

/* ------------------------------------------------------------ comandos */
static void prueba_comandos(void)
{
    comando_vuelo_t c;
    char error[96];
    REVISA(parsear_comando_vuelo(objeto("{\"action\":\"armar\"}"), "armar", &c, error, sizeof(error)) == 1
           && c.tipo == CMD_ARMAR);
    REVISA(parsear_comando_vuelo(objeto("{}"), "desarmar", &c, error, sizeof(error)) == 1 && c.tipo == CMD_DESARMAR);
    REVISA(parsear_comando_vuelo(objeto("{}"), "paro_emergencia", &c, error, sizeof(error)) == 1 && c.tipo == CMD_PARO);
    REVISA(parsear_comando_vuelo(objeto("{\"modo\":\"banco\"}"), "modo", &c, error, sizeof(error)) == 1
           && c.tipo == CMD_MODO && c.dato.modo == MODO_BANCO);
    REVISA(parsear_comando_vuelo(objeto("{\"modo\":\"vuelo\"}"), "modo", &c, error, sizeof(error)) == 1
           && c.dato.modo == MODO_VUELO);
    REVISA(parsear_comando_vuelo(objeto("{\"modo\":\"altitud\"}"), "modo", &c, error, sizeof(error)) == -1);
    // probar_motor: motor 1..4 -> índice 0..3; us hasta BANCO_MOTOR_US_MAX (= ESC_US_MAXIMO desde 0.1.5).
    for (int motor = 1; motor <= 4; motor++) {
        char t[96];
        snprintf(t, sizeof(t), "{\"action\":\"probar_motor\",\"motor\":%d,\"us\":1200}", motor);
        REVISA(parsear_comando_vuelo(objeto(t), "probar_motor", &c, error, sizeof(error)) == 1
               && c.tipo == CMD_PROBAR_MOTOR && c.dato.motor.indice == motor - 1 && c.dato.motor.us == 1200);
    }
    REVISA(parsear_comando_vuelo(objeto("{\"motor\":2,\"us\":2000}"), "probar_motor", &c, error, sizeof(error)) == 1
           && c.dato.motor.us == BANCO_MOTOR_US_MAX);
    REVISA(parsear_comando_vuelo(objeto("{\"motor\":3,\"us\":1800}"), "probar_motor", &c, error, sizeof(error)) == 1
           && c.dato.motor.us == 1800);   /* ya no se recorta a 1500 */
    REVISA(parsear_comando_vuelo(objeto("{\"motor\":0,\"us\":1200}"), "probar_motor", &c, error, sizeof(error)) == -1);
    REVISA(parsear_comando_vuelo(objeto("{\"motor\":5,\"us\":1200}"), "probar_motor", &c, error, sizeof(error)) == -1);
    REVISA(parsear_comando_vuelo(objeto("{\"motor\":1,\"us\":999}"), "probar_motor", &c, error, sizeof(error)) == -1);
    REVISA(parsear_comando_vuelo(objeto("{\"motor\":1,\"us\":2001}"), "probar_motor", &c, error, sizeof(error)) == -1);
    REVISA(parsear_comando_vuelo(objeto("{\"motor\":1.5,\"us\":1200}"), "probar_motor", &c, error, sizeof(error)) == -1);
    REVISA(parsear_comando_vuelo(objeto("{\"motor\":1}"), "probar_motor", &c, error, sizeof(error)) == -1);
    // calibrar_esc.
    REVISA(parsear_comando_vuelo(objeto("{\"paso\":\"max\"}"), "calibrar_esc", &c, error, sizeof(error)) == 1
           && c.tipo == CMD_CALIBRAR_ESC && c.dato.calibrar == CAL_MAX);
    REVISA(parsear_comando_vuelo(objeto("{\"paso\":\"min\"}"), "calibrar_esc", &c, error, sizeof(error)) == 1
           && c.dato.calibrar == CAL_MIN);
    REVISA(parsear_comando_vuelo(objeto("{\"paso\":\"fin\"}"), "calibrar_esc", &c, error, sizeof(error)) == 1
           && c.dato.calibrar == CAL_FIN);
    REVISA(parsear_comando_vuelo(objeto("{\"paso\":\"auto\"}"), "calibrar_esc", &c, error, sizeof(error)) == -1);
    // Las que tienen respuesta propia no son "comandos simples".
    REVISA(parsear_comando_vuelo(objeto("{}"), "pid", &c, error, sizeof(error)) == 0);
    REVISA(parsear_comando_vuelo(objeto("{}"), "ota", &c, error, sizeof(error)) == 0);
}

/* ------------------------------------------- dueño de las palancas (1R) */
static void prueba_dueno(void)
{
    dueno_palancas_t d = {{0}};
    char from[TAM_FROM];
    leer_from(objeto("{\"tipo\":\"control\",\"from\":\"superbaay\"}"), from, sizeof(from));
    REVISA(strcmp(from, "superbaay") == 0);
    leer_from(objeto("{\"tipo\":\"control\"}"), from, sizeof(from));
    REVISA(from[0] == '\0');                                   // sin "from" -> ""
    leer_from(objeto("{\"from\":7}"), from, sizeof(from));
    REVISA(from[0] == '\0');                                   // no es texto -> ""

    // Desarmado: cualquiera (hacen falta para la condición de armar).
    REVISA(palancas_del_dueno(&d, false, "piloto") && palancas_del_dueno(&d, false, "otro"));
    // "piloto" arma: solo sus palancas pasan mientras está armado.
    dueno_al_armar(&d, false, "piloto");
    REVISA(palancas_del_dueno(&d, true, "piloto"));
    REVISA(!palancas_del_dueno(&d, true, "otro"));
    REVISA(!palancas_del_dueno(&d, true, ""));
    // Otro panel manda "armar" ya armado: no roba el dueño.
    dueno_al_armar(&d, true, "otro");
    REVISA(palancas_del_dueno(&d, true, "piloto") && !palancas_del_dueno(&d, true, "otro"));
    // Al desarmar vuelven a pasar todas; el siguiente armar cambia el dueño.
    REVISA(palancas_del_dueno(&d, false, "otro"));
    dueno_al_armar(&d, false, "otro");
    REVISA(palancas_del_dueno(&d, true, "otro") && !palancas_del_dueno(&d, true, "piloto"));
    // "from" más largo que el búfer: se corta igual al armar y al leer -> coincide;
    // json_texto rechaza el que no cabe, así que el largo se lee como "" y NO coincide.
    char largo[200];
    memset(largo, 'x', sizeof(largo) - 1);
    largo[sizeof(largo) - 1] = '\0';
    char msg[260];
    snprintf(msg, sizeof(msg), "{\"from\":\"%s\"}", largo);
    leer_from(objeto(msg), from, sizeof(from));
    dueno_al_armar(&d, false, from);
    REVISA(palancas_del_dueno(&d, true, "") && !palancas_del_dueno(&d, true, "piloto"));
}

/* ----------------------------------------------------- mensajes del dron */
static telemetria_vuelo_t telemetria_ejemplo(void)
{
    telemetria_vuelo_t t;
    memset(&t, 0, sizeof(t));
    t.estado = VUELO_ARMADO;
    t.modo = MODO_BANCO;
    t.imu_lista = true;
    t.kalman = (actitud_t){1.25f, -2.5f, 170.0f, 3.0f, -4.0f, 5.5f};
    t.complementario = (actitud_t){1.3f, -2.4f, 170.0f, 0, 0, 0};
    t.acelerador = 0.42f;
    t.motores_us[0] = 1100; t.motores_us[1] = 1200; t.motores_us[2] = 1300; t.motores_us[3] = 2000;
    t.saturado = true;
    t.failsafe = false;
    t.ms_sin_control = 4294967295u;   // peor caso de longitud
    t.lazo_hz = 999.7f;
    t.lazo_atraso_max_us = 4294967295u;
    t.imu_errores_i2c = 4294967295u;
    t.v_bateria = 12.43f;
    t.tabla_empuje_valida = true;
    t.cambios = 7;
    snprintf(t.motivo, sizeof(t.motivo), "no \"nivelado\" \\ x");
    return t;
}

/* Los tres sensores con datos; el GPS con fix (peor caso de longitud). */
static estado_sensores_t sensores_ejemplo(void)
{
    estado_sensores_t e = {.con_baro = true, .con_gps = true, .con_lidar = true};
    e.baro = (estado_barometro_t){.listo = true, .presion_hpa = 781.53f, .temp_c = 24.1f, .altura_m = -0.12f,
                                  .hz = 89.3f, .errores_i2c = 4294967295u};
    e.gps = (estado_gps_t){.listo = true, .fix = true, .tipo_fix = 3, .latitud = 19.4326077, .longitud = -99.1332080,
                           .altitud_m = 2240.5f, .velocidad_ms = 0.31f, .hdop = 0.9f, .satelites_usados = 9,
                           .satelites_vista = 14, .hz = 5.0f, .frases_malas = 4294967295u};
    e.lidar = (estado_lidar_t){.listo = true, .valido = true, .distancia_m = 1.23f, .fuerza = 65535, .hz = 100.0f,
                               .tramas_malas = 4294967295u};
    return e;
}

static void prueba_mensajes(void)
{
    char m[TAM_TELEMETRIA];
    telemetria_vuelo_t t = telemetria_ejemplo();
    const estado_sensores_t sens = sensores_ejemplo();
    int n = armar_telemetria(m, sizeof(m), &t, &sens, -55, true);
    imprimir_json("telemetria", m, n);
    REVISA(n > 0 && n < TAM_TELEMETRIA);
    // Peor caso de longitud: números enormes y negativos en todo.
    telemetria_vuelo_t g = t;
    g.kalman = (actitud_t){-1e30f, -1e30f, -1e30f, -1e30f, -1e30f, -1e30f};
    g.complementario = g.kalman;
    g.acelerador = -1e30f;
    g.lazo_hz = -1e30f;
    g.v_bateria = 1e30f;
    estado_sensores_t gs = sens;
    gs.baro.presion_hpa = gs.baro.temp_c = gs.baro.altura_m = gs.baro.hz = -1e30f;
    gs.gps.latitud = gs.gps.longitud = -179.9999999;
    gs.gps.altitud_m = gs.gps.velocidad_ms = gs.gps.hdop = gs.gps.hz = -1e30f;
    gs.gps.tipo_fix = gs.gps.satelites_usados = gs.gps.satelites_vista = 255;
    gs.lidar.distancia_m = gs.lidar.hz = -1e30f;
    n = armar_telemetria(m, sizeof(m), &g, &gs, -32768, true);
    printf("INFO telemetria peor caso: %d B (tope %d)\n", n, TAM_TELEMETRIA);
    imprimir_json("telemetria_grande", m, n);
    REVISA(n > 0);
    // Sin IMU lista y sin batería: no van esos bloques. NaN -> null.
    telemetria_vuelo_t s = t;
    s.imu_lista = false;
    s.v_bateria = -1.0f;
    s.complementario.alabeo = NAN;
    imprimir_json("telemetria_sin_imu", m, armar_telemetria(m, sizeof(m), &s, NULL, -70, true));
    // GPS sin fix: posición en null (nunca 0,0); LiDAR sin medida válida: no va.
    estado_sensores_t sf = sens;
    sf.gps.fix = false;
    sf.lidar.valido = false;
    sf.baro.listo = false;
    imprimir_json("telemetria_gps_sin_fix", m, armar_telemetria(m, sizeof(m), &t, &sf, -60, true));
    // Estado fuera de rango: no se sale del arreglo de nombres.
    s.estado = (estado_vuelo_t)42;
    imprimir_json("telemetria_estado_raro", m, armar_telemetria(m, sizeof(m), &s, NULL, 0, false));
    // Búfer chico: -1, nunca escribe fuera.
    char chico[64];
    memset(chico, 'Z', sizeof(chico));
    REVISA(armar_telemetria(chico, 40, &t, &sens, -55, true) == -1);
    REVISA(chico[40] == 'Z' && chico[63] == 'Z');

    imprimir_json("estado_dron", m, armar_estado_dron(m, sizeof(m), &t, &sens, "0.1.0", "v1m_01", true));
    imprimir_json("estado_dron_sin_sensores", m, armar_estado_dron(m, sizeof(m), &t, NULL, "0.1.0", "v1m_01", true));
    // motivo sin '\0' (48 caracteres llenos): se corta, no se lee de más.
    telemetria_vuelo_t lleno = t;
    memset(lleno.motivo, 'a', sizeof(lleno.motivo));
    imprimir_json("estado_dron_motivo_lleno", m, armar_estado_dron(m, 640, &lleno, &sens, "0.1.0", "v1m_01", false));
    n = armar_estado_dron(m, 640, &lleno, &sens, "0.1.0", "v1m_01", true);
    printf("INFO estado_dron: %d B (búfer 640)\n", n);
    REVISA(n > 0);

    imprimir_json("autoprueba", m, armar_autoprueba(m, 768, &t, true, &sens));
    n = armar_autoprueba(m, 768, &g, true, &gs);
    printf("INFO autoprueba peor caso: %d B (búfer 768)\n", n);
    REVISA(n > 0);
    telemetria_vuelo_t lento = t;
    lento.lazo_hz = 850.0f;
    imprimir_json("autoprueba_lenta", m, armar_autoprueba(m, 768, &lento, false, NULL));
}

int main(void)
{
    prueba_lector();
    prueba_pid();
    prueba_tabla();
    prueba_palancas();
    prueba_comandos();
    prueba_dueno();
    prueba_mensajes();
    printf("RESUMEN %d pruebas, %d fallos\n", pruebas, fallos);
    return fallos ? 1 : 0;
}
