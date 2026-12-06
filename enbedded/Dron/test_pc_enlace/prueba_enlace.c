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

#include <float.h>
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
    dueno_palancas_t d;
    memset(&d, 0, sizeof(d));
    char from[TAM_FROM];
    leer_from(objeto("{\"tipo\":\"control\",\"from\":\"superbaay\"}"), from, sizeof(from));
    REVISA(strcmp(from, "superbaay") == 0);
    leer_from(objeto("{\"tipo\":\"control\"}"), from, sizeof(from));
    REVISA(from[0] == '\0');                                   // sin "from" -> ""
    leer_from(objeto("{\"from\":7}"), from, sizeof(from));
    REVISA(from[0] == '\0');                                   // no es texto -> ""

    uint32_t t = 1000;
    // Desarmado: cualquiera (hacen falta para la condición de armar).
    REVISA(palancas_del_dueno(&d, false, "piloto", t) && palancas_del_dueno(&d, false, "otro", t));
    // "piloto" arma: se encola, queda PENDIENTE; el núcleo 1 lo acepta (telemetría armada).
    REVISA(dueno_pedir_armar(&d, false, "piloto", t) == ARMAR_ENCOLAR);
    dueno_armar_encolado(&d, "piloto", t);
    REVISA(palancas_del_dueno(&d, true, "piloto", t + 2));
    REVISA(!palancas_del_dueno(&d, true, "otro", t + 2));
    REVISA(!palancas_del_dueno(&d, true, "", t + 2));
    // L5-01: otro "armar" con el dron ya armado NO se encola y no roba el dueño.
    REVISA(dueno_pedir_armar(&d, true, "otro", t + 10) == ARMAR_YA_ARMADO);
    REVISA(dueno_pedir_armar(&d, true, "piloto", t + 10) == ARMAR_YA_ARMADO);
    REVISA(palancas_del_dueno(&d, true, "piloto", t + 11) && !palancas_del_dueno(&d, true, "otro", t + 11));
    // Al desarmar vuelven a pasar todas; el siguiente armar aceptado cambia el dueño.
    REVISA(palancas_del_dueno(&d, false, "otro", t + 20));
    REVISA(dueno_pedir_armar(&d, false, "otro", t + 20) == ARMAR_ENCOLAR);
    dueno_armar_encolado(&d, "otro", t + 20);
    REVISA(palancas_del_dueno(&d, true, "otro", t + 22) && !palancas_del_dueno(&d, true, "piloto", t + 22));

    // L5-04 (prueba de la auditoría): A y B piden armar casi a la vez; la telemetría
    // aún dice DESARMADO cuando llega el de B. Solo el de A entra en la cola; el núcleo
    // 1 arma con el de A -> el dueño es A.
    dueno_palancas_t c;
    memset(&c, 0, sizeof(c));
    t = 5000;
    REVISA(dueno_pedir_armar(&c, false, "A", t) == ARMAR_ENCOLAR);
    dueno_armar_encolado(&c, "A", t);
    REVISA(dueno_pedir_armar(&c, false, "B", t + 1) == ARMAR_OTRO_PENDIENTE);   // B no se encola
    REVISA(palancas_del_dueno(&c, true, "A", t + 3));
    REVISA(!palancas_del_dueno(&c, true, "B", t + 3));
    // Un armar rechazado por el núcleo 1 (sigue DESARMADO) caduca a los ARMAR_PENDIENTE_MS.
    dueno_palancas_t r;
    memset(&r, 0, sizeof(r));
    t = 9000;
    dueno_armar_encolado(&r, "A", t);
    REVISA(dueno_pedir_armar(&r, false, "B", t + ARMAR_PENDIENTE_MS) == ARMAR_OTRO_PENDIENTE);
    REVISA(dueno_pedir_armar(&r, false, "B", t + ARMAR_PENDIENTE_MS + 1) == ARMAR_ENCOLAR);
    // El mismo panel puede repetir su armar pendiente.
    dueno_armar_encolado(&r, "A", t + 2000);
    REVISA(dueno_pedir_armar(&r, false, "A", t + 2001) == ARMAR_ENCOLAR);
    // Reloj de 32 bits que da la vuelta: la resta sin signo sigue bien.
    dueno_palancas_t v;
    memset(&v, 0, sizeof(v));
    dueno_armar_encolado(&v, "A", 0xFFFFFFF0u);
    REVISA(dueno_pedir_armar(&v, false, "B", 0x10u) == ARMAR_OTRO_PENDIENTE);

    // "from" más largo que el búfer: json_texto lo rechaza -> "" (no coincide con "piloto").
    char largo[200];
    memset(largo, 'x', sizeof(largo) - 1);
    largo[sizeof(largo) - 1] = '\0';
    char msg[260];
    snprintf(msg, sizeof(msg), "{\"from\":\"%s\"}", largo);
    leer_from(objeto(msg), from, sizeof(from));
    dueno_palancas_t e;
    memset(&e, 0, sizeof(e));
    dueno_armar_encolado(&e, from, 0);
    REVISA(palancas_del_dueno(&e, true, "", 1) && !palancas_del_dueno(&e, true, "piloto", 1));
}

/* ------------------------------------------------ L5-12 números no JSON */
static void prueba_numeros_json(void)
{
    // La prueba del auditor (scratchpad/prueba_json_hex.c): hoy debe rechazarse.
    const char *hex = "{\"potencia\":0x1p-1,\"alabeo\":0X0}";
    json_trozo_t o;
    palancas_t p;
    REVISA(!(json_objeto_completo(hex, strlen(hex), &o) && parsear_palancas(o, &p)));
    const char *malos[] = {"0x1p-1", "0X0", "+1", "007", "1.", ".5", "1e", "1e+", "-", "--1", "inf", "nan", "1.5.2",
                           "0x10"};
    for (size_t i = 0; i < sizeof(malos) / sizeof(malos[0]); i++) {
        float x;
        json_trozo_t v = {malos[i], malos[i] + strlen(malos[i])};
        REVISA(!json_numero(v, &x));
    }
    const char *buenos[] = {"0", "-0", "0.5", "-0.25", "1e3", "1E+3", "2.5e-3", "10", "-123.456"};
    for (size_t i = 0; i < sizeof(buenos) / sizeof(buenos[0]); i++) {
        float x;
        json_trozo_t v = {buenos[i], buenos[i] + strlen(buenos[i])};
        REVISA(json_numero(v, &x));
    }
    long e;
    json_trozo_t en = objeto("{\"a\":007,\"b\":0x3,\"c\":-0,\"d\":1e2,\"f\":12}");
    REVISA(!json_campo_entero(en, "a", &e));
    REVISA(!json_campo_entero(en, "b", &e));
    REVISA(json_campo_entero(en, "c", &e) && e == 0);
    REVISA(!json_campo_entero(en, "d", &e));
    REVISA(json_campo_entero(en, "f", &e) && e == 12);
}

/* --------------------------------------- L5-02 PID con el dron armado */
static void prueba_pid_armado(void)
{
    const ganancias_pid_t act[NUM_EJES_PID] = PID_DEFECTO;
    ganancias_pid_t n[NUM_EJES_PID];
    char error[96];
    dueno_palancas_t d;
    memset(&d, 0, sizeof(d));
    dueno_armar_encolado(&d, "piloto", 0);
    dueno_resolver(&d, true, 1);                       // el núcleo 1 armó con "piloto"

    // Desarmado: cualquiera, todo el rango de contratos.h.
    memcpy(n, act, sizeof(n));
    n[PID_VEL_ALABEO].kp = 0.5f;
    dueno_palancas_t libre;
    memset(&libre, 0, sizeof(libre));
    REVISA(pid_permitido(&libre, VUELO_DESARMADO, MODO_VUELO, "otro", act, n, error, sizeof(error)));

    // La prueba de la auditoría: armado en modo VUELO, otro "from", kp 5 -> NO.
    memcpy(n, act, sizeof(n));
    n[PID_VEL_ALABEO].kp = 5.0f;
    REVISA(!pid_permitido(&d, VUELO_ARMADO, MODO_VUELO, "otro", act, n, error, sizeof(error)));
    // Ni siquiera el dueño en modo vuelo.
    memcpy(n, act, sizeof(n));
    n[PID_VEL_ALABEO].kp = 0.003f;
    REVISA(!pid_permitido(&d, VUELO_ARMADO, MODO_VUELO, "piloto", act, n, error, sizeof(error))
           && strstr(error, "banco") != NULL);
    // Banco, pero otro panel.
    REVISA(!pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "otro", act, n, error, sizeof(error))
           && strstr(error, "dueno") != NULL);
    // En FAILSAFE nunca.
    REVISA(!pid_permitido(&d, VUELO_FAILSAFE, MODO_BANCO, "piloto", act, n, error, sizeof(error)));
    // Banco + dueño + x1.5: sí.
    REVISA(pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", act, n, error, sizeof(error)));
    // Salto > x2: no (y nombra el eje).
    n[PID_VEL_ALABEO].kp = 0.0041f;
    REVISA(!pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", act, n, error, sizeof(error))
           && strstr(error, "alabeo.kp") != NULL);
    // Bajar a menos de la mitad: no. Exactamente la mitad: sí.
    n[PID_VEL_ALABEO].kp = 0.0009f;
    REVISA(!pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", act, n, error, sizeof(error)));
    n[PID_VEL_ALABEO].kp = 0.001f;
    REVISA(pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", act, n, error, sizeof(error)));
    // ki de 0: hasta PID_PASO_DESDE_CERO; quitar ki/kd siempre se puede.
    memcpy(n, act, sizeof(n));
    n[PID_VEL_CABECEO].ki = 0.01f;
    REVISA(pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", act, n, error, sizeof(error)));
    n[PID_VEL_CABECEO].ki = 0.02f;
    REVISA(!pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", act, n, error, sizeof(error)));
    ganancias_pid_t con_i[NUM_EJES_PID];
    memcpy(con_i, act, sizeof(con_i));
    con_i[PID_VEL_CABECEO].ki = 0.1f;
    memcpy(n, con_i, sizeof(n));
    n[PID_VEL_CABECEO].ki = 0.0f;
    REVISA(pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", con_i, n, error, sizeof(error)));
    // Tope armado: nivel kp 8 -> 10 sí... pero 12 > tope no (aunque sea < x2).
    ganancias_pid_t alto[NUM_EJES_PID];
    memcpy(alto, act, sizeof(alto));
    alto[PID_NIVEL_ALABEO].kp = 8.0f;
    memcpy(n, alto, sizeof(n));
    n[PID_NIVEL_ALABEO].kp = 10.0f;
    REVISA(pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", alto, n, error, sizeof(error)));
    n[PID_NIVEL_ALABEO].kp = 12.0f;
    REVISA(!pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", alto, n, error, sizeof(error)));
    // Un eje que ya estaba sobre el tope (puesto desarmado) y no cambia no bloquea a otro.
    alto[PID_VEL_GUINADA].kp = 0.5f;
    memcpy(n, alto, sizeof(n));
    n[PID_VEL_ALABEO].kp = 0.003f;
    REVISA(pid_permitido(&d, VUELO_ARMADO, MODO_BANCO, "piloto", alto, n, error, sizeof(error)));
    // Con un armar aún pendiente (telemetría DESARMADO) se trata como armado.
    dueno_palancas_t pend;
    memset(&pend, 0, sizeof(pend));
    dueno_armar_encolado(&pend, "piloto", 0);
    memcpy(n, act, sizeof(n));
    n[PID_VEL_ALABEO].kp = 1.0f;
    REVISA(!pid_permitido(&pend, VUELO_DESARMADO, MODO_VUELO, "piloto", act, n, error, sizeof(error)));
}

/* ------------------------- L5-01/05/09 rechazos antes de encolar + motores */
static void prueba_rechazos(void)
{
    comando_vuelo_t armar = {.tipo = CMD_ARMAR}, probar = {.tipo = CMD_PROBAR_MOTOR};
    comando_vuelo_t cal_max = {.tipo = CMD_CALIBRAR_ESC, .dato.calibrar = CAL_MAX};
    comando_vuelo_t cal_fin = {.tipo = CMD_CALIBRAR_ESC, .dato.calibrar = CAL_FIN};
    comando_vuelo_t paro = {.tipo = CMD_PARO}, desarmar = {.tipo = CMD_DESARMAR};
    REVISA(rechazo_previo(&armar, false, 0, false) == NULL);
    REVISA(rechazo_previo(&armar, false, 0, true) != NULL);       // L5-01: ya armado -> no se encola
    REVISA(rechazo_previo(&armar, true, 0, false) != NULL);
    REVISA(rechazo_previo(&probar, true, 0, false) != NULL);      // L5-05: banco con OTA
    REVISA(rechazo_previo(&cal_max, true, 0, false) != NULL);
    REVISA(rechazo_previo(&cal_max, false, 1, false) != NULL);    // banco con NVS escribiendo
    REVISA(rechazo_previo(&cal_fin, true, 3, true) == NULL);      // terminar siempre
    REVISA(rechazo_previo(&paro, true, 3, true) == NULL && rechazo_previo(&desarmar, true, 3, true) == NULL);
    REVISA(strlen(rechazo_previo(&armar, false, 1, false)) < 48);  // cabe en motivo[48]
    // L5-09: dos reservas y una liberación -> sigue reservada (con un bool quedaba libre).
    int reservas = 0;
    reservas++;          // tarea_enlace: PID pendiente
    reservas++;          // tarea WS: empuje_guardar
    reservas--;          // la del WS termina antes
    REVISA(rechazo_previo(&armar, false, reservas, false) != NULL);
    reservas--;
    REVISA(rechazo_previo(&armar, false, reservas, false) == NULL);
    // L5-05: banco con un motor girando desarmado = motores activos.
    telemetria_vuelo_t t;
    memset(&t, 0, sizeof(t));
    t.estado = VUELO_DESARMADO;
    for (int i = 0; i < NUM_MOTORES; i++) t.motores_us[i] = ESC_US_PARADO;
    REVISA(!motores_activos_segun(&t));
    t.motores_us[1] = 1800;
    REVISA(motores_activos_segun(&t));
    t.motores_us[1] = ESC_US_PARADO;
    t.estado = VUELO_FAILSAFE;
    REVISA(motores_activos_segun(&t));
    t.estado = VUELO_ERROR;
    REVISA(!motores_activos_segun(&t));
}

/* ----------------------------------------- L5-06 uso del cliente WebSocket */
static void prueba_uso_cliente(void)
{
    int falso;
    uso_cliente_t u = {.cliente = &falso, .usos = 0};
    void *a = uso_tomar(&u);                      // la tarea "ota" está enviando
    REVISA(a == &falso && u.usos == 1);
    void *c = uso_retirar(&u);                    // tarea_enlace quiere destruirlo
    REVISA(c == &falso);
    REVISA(uso_tomar(&u) == NULL);                // nadie nuevo lo puede tomar
    REVISA(!uso_libre(&u));                       // y NO se destruye mientras la OTA lo usa
    uso_soltar(&u);
    REVISA(uso_libre(&u));                        // ahora sí
    uso_soltar(&u);                               // soltar de más no baja de 0
    REVISA(u.usos == 0);
}

/* ------------------------------------------------ L5-08 vigilante del enlace */
static void prueba_vigilante(void)
{
    // Tras un cierre 1008 llegan los dos bits: antes salían 2 POST de token.
    bool cerrado = true, token_malo = true;
    int posts = 0;
    for (int ciclo = 0; ciclo < 50; ciclo++) {
        if (decidir_vigilante(false, cerrado, token_malo, (uint32_t)ciclo * 100u) == VIGILANTE_RECREAR) {
            posts++;
            cerrado = token_malo = false;         // tarea_enlace limpia los bits UNA vez
        }
    }
    REVISA(posts == 1);
    REVISA(decidir_vigilante(true, false, false, 0) == VIGILANTE_SEGUIR);
    REVISA(decidir_vigilante(false, true, false, REINTENTO_CIERRE_MS) == VIGILANTE_SEGUIR);
    REVISA(decidir_vigilante(false, true, false, REINTENTO_CIERRE_MS + 1) == VIGILANTE_RECREAR);
    REVISA(decidir_vigilante(false, false, false, SIN_CONEXION_MAX_MS) == VIGILANTE_SEGUIR);
    REVISA(decidir_vigilante(false, false, false, SIN_CONEXION_MAX_MS + 1) == VIGILANTE_RECREAR);
}

/* ------------------------------------------ L5-03/11/15 partes puras de la OTA */
static void prueba_ota(void)
{
    int cmp = 99;
    REVISA(enlace_comparar_versiones("0.1.6", "0.1.7", &cmp) && cmp == -1);   // downgrade
    REVISA(enlace_comparar_versiones("0.1.7", "0.1.7", &cmp) && cmp == 0);    // reinstalar
    REVISA(enlace_comparar_versiones("0.1.8", "0.1.7", &cmp) && cmp == 1);
    REVISA(enlace_comparar_versiones("0.1.10", "0.1.9", &cmp) && cmp == 1);   // numérico, no texto
    REVISA(enlace_comparar_versiones("1.0", "0.9.9", &cmp) && cmp == 1);
    REVISA(enlace_comparar_versiones("0.2.0-dev", "0.1.9", &cmp) && cmp == 1);
    REVISA(enlace_comparar_versiones("0.1", "0.1.0", &cmp) && cmp == 0);
    REVISA(!enlace_comparar_versiones("v0.1.7", "0.1.7", &cmp));              // ilegible
    REVISA(!enlace_comparar_versiones("", "0.1.7", &cmp));
    REVISA(!enlace_comparar_versiones("99999999999.0", "0.1.7", &cmp));

    // L5-11: detalle de 300 B en un búfer de 256: -1 y NO escribe fuera.
    char grande[300];
    memset(grande, 'd', sizeof(grande) - 1);
    grande[sizeof(grande) - 1] = '\0';
    char m[256 + 16];
    memset(m, 'Z', sizeof(m));
    REVISA(enlace_armar_aviso_ota(m, 256, "error", "0.1.8", "0.1.7", -1, grande) == -1);
    int intacto = 1;
    for (size_t i = 256; i < sizeof(m); i++) intacto &= m[i] == 'Z';
    REVISA(intacto);
    char ok[384];
    imprimir_json("aviso_ota", ok, enlace_armar_aviso_ota(ok, sizeof(ok), "descargando", "0.1.8", "0.1.7", 40, NULL));
    imprimir_json("aviso_ota_detalle", ok,
                  enlace_armar_aviso_ota(ok, sizeof(ok), "error", "0.\"1", "0.1.7", -1, "downgrade: \"x\" \\ y"));

    // L5-15: salud para confirmar.
    telemetria_vuelo_t t;
    memset(&t, 0, sizeof(t));
    t.estado = VUELO_DESARMADO;
    t.imu_lista = true;
    t.lazo_hz = 999.0f;
    t.esc_ok = true;
    REVISA(enlace_salud_para_confirmar_ota(&t));
    t.imu_lista = false;                      // mpu_init falló: NO se confirma -> rollback
    REVISA(!enlace_salud_para_confirmar_ota(&t));
    t.imu_lista = true;
    t.lazo_hz = 850.0f;
    REVISA(!enlace_salud_para_confirmar_ota(&t));
    t.lazo_hz = 999.0f;
    t.esc_ok = false;
    REVISA(!enlace_salud_para_confirmar_ota(&t));
    t.esc_ok = true;
    t.estado = VUELO_ERROR;
    REVISA(!enlace_salud_para_confirmar_ota(&t));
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
    t.fuente_empuje = FUENTE_EMPUJE_CURVAS;
    t.bateria_baja = true;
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
    g.geocerca_activa = g.geocerca_vigilando = g.geocerca_fin_pendiente = true;   // R2F-02: peor caso con geocerca
    g.geocerca_mision = 4294967295u;
    g.geocerca_dist_m = g.geocerca_alt_m = 1e30f;
    estado_sensores_t gs = sens;
    gs.baro.presion_hpa = gs.baro.temp_c = gs.baro.altura_m = gs.baro.hz = -1e30f;
    gs.gps.latitud = -89.9999999;   // la más larga válida (R3F-09: fuera de rango va en null)
    gs.gps.longitud = -179.9999999;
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
    s.fuente_empuje = (fuente_empuje_t)9;
    imprimir_json("telemetria_estado_raro", m, armar_telemetria(m, sizeof(m), &s, NULL, 0, false));
    // Búfer chico: -1, nunca escribe fuera.
    char chico[64];
    memset(chico, 'Z', sizeof(chico));
    REVISA(armar_telemetria(chico, 40, &t, &sens, -55, true) == -1);
    REVISA(chico[40] == 'Z' && chico[63] == 'Z');

    imprimir_json("estado_dron", m, armar_estado_dron(m, sizeof(m), &t, &sens, "0.1.0", "v1m_01", true, true));
    // L5-13: sin TLS no se anuncia "ota".
    imprimir_json("estado_dron_sin_ota", m, armar_estado_dron(m, sizeof(m), &t, &sens, "0.1.0", "v1m_01", true, false));
    imprimir_json("estado_dron_sin_sensores", m, armar_estado_dron(m, sizeof(m), &t, NULL, "0.1.0", "v1m_01", true, true));
    // motivo sin '\0' (48 caracteres llenos): se corta, no se lee de más.
    telemetria_vuelo_t lleno = t;
    memset(lleno.motivo, 'a', sizeof(lleno.motivo));
    imprimir_json("estado_dron_motivo_lleno", m, armar_estado_dron(m, 640, &lleno, &sens, "0.1.0", "v1m_01", false, true));
    n = armar_estado_dron(m, TAM_ESTADO_DRON, &lleno, &sens, "0.1.0", "v1m_01", true, true);
    printf("INFO estado_dron: %d B (búfer %d)\n", n, TAM_ESTADO_DRON);
    REVISA(n > 0);

    imprimir_json("autoprueba", m, armar_autoprueba(m, 768, &t, true, &sens));
    n = armar_autoprueba(m, 768, &g, true, &gs);
    printf("INFO autoprueba peor caso: %d B (búfer 768)\n", n);
    REVISA(n > 0);
    telemetria_vuelo_t lento = t;
    lento.lazo_hz = 850.0f;
    imprimir_json("autoprueba_lenta", m, armar_autoprueba(m, 768, &lento, false, NULL));
}


/* ----------------------------- iniciar_mision (contrato mapa §7) y sha256 de la OTA */
static void prueba_mision(void)
{
    static mision_t m;
    long numero;
    char error[96];
    char texto[4200];
    // Plan válido de 50 waypoints cerca del home (el peor caso de tamaño, ~3.9 KB).
    int n = snprintf(texto, sizeof(texto), "{\"tipo\":\"comando\",\"action\":\"iniciar_mision\",\"from\":\"usuario_de_32_caracteres_xxxxxxx\","
                     "\"mision\":{\"mission_number\":41,\"plan_number\":12,\"tipo\":\"inundado\","
                     "\"home\":{\"latitude\":21.1600000,\"longitude\":-86.8500000},\"geocerca_m\":8000,\"altura_max_m\":122,"
                     "\"coordinates_list\":[");
    for (int i = 0; i < 50; i++) {
        n += snprintf(texto + n, sizeof(texto) - (size_t)n, "%s{\"latitude\":%.7f,\"longitude\":%.7f,\"altitude\":%.1f}",
                      i ? "," : "", 21.1600000 + i * 0.0001, -86.8500000 - i * 0.0001, 12.5);
    }
    n += snprintf(texto + n, sizeof(texto) - (size_t)n, "]}}");
    printf("INFO iniciar_mision 50 waypoints: %d B (TAM_MENSAJE_MAX %d)\n", n, TAM_MENSAJE_MAX);
    REVISA(n < TAM_MENSAJE_MAX);
    json_trozo_t o = objeto(texto), v;
    REVISA(o.ini != NULL && json_miembro(o, "mision", &v));
    REVISA(parsear_mision(v, &m, &numero, error, sizeof(error)));
    REVISA(numero == 41 && m.n_waypoints == 50 && strcmp(m.tipo, "inundado") == 0 && m.con_home);
    REVISA(fabs(m.home.lat - 21.16) < 1e-9 && fabs(m.wp[49].lon - (-86.8549)) < 1e-7);   // double: sin perder metros
    REVISA(CASI(m.geocerca_m, 8000.0f) && CASI(m.altura_max_m, 122.0f));

    // Rechazos (cada uno con mission_number cuando se pudo leer).
    struct { const char *mision; const char *pista; long numero; } malos[] = {
        {"{\"plan_number\":1,\"geocerca_m\":8000,\"altura_max_m\":122,\"demostracion\":true}", "mission_number", -1},
        {"{\"mission_number\":0,\"geocerca_m\":8000,\"altura_max_m\":122,\"demostracion\":true}", "mission_number", -1},
        {"{\"mission_number\":5,\"geocerca_m\":9000,\"altura_max_m\":122,\"demostracion\":true}", "geocerca", 5},
        {"{\"mission_number\":5,\"geocerca_m\":8000,\"altura_max_m\":150,\"demostracion\":true}", "altura", 5},
        {"{\"mission_number\":5,\"geocerca_m\":8000,\"altura_max_m\":122,\"tipo\":\"otro\",\"demostracion\":true}", "tipo", 5},
        {"{\"mission_number\":6,\"geocerca_m\":8000,\"altura_max_m\":122,\"coordinates_list\":[{\"latitude\":1,\"longitude\":1,\"altitude\":1},"
         "{\"latitude\":1,\"longitude\":1,\"altitude\":1},{\"latitude\":1,\"longitude\":1,\"altitude\":1}]}", "home", 6},
        {"{\"mission_number\":7,\"home\":{\"latitude\":21.16,\"longitude\":-86.85},\"geocerca_m\":8000,\"altura_max_m\":122,"
         "\"coordinates_list\":[{\"latitude\":21.161,\"longitude\":-86.851,\"altitude\":12},{\"latitude\":21.162,\"longitude\":-86.852,\"altitude\":12}]}",
         "waypoints", 7},
        // Waypoint a ~11 km del home (fuera de 8000 m).
        {"{\"mission_number\":8,\"home\":{\"latitude\":21.16,\"longitude\":-86.85},\"geocerca_m\":8000,\"altura_max_m\":122,"
         "\"coordinates_list\":[{\"latitude\":21.161,\"longitude\":-86.851,\"altitude\":12},{\"latitude\":21.26,\"longitude\":-86.85,\"altitude\":12},"
         "{\"latitude\":21.162,\"longitude\":-86.852,\"altitude\":12}]}", "waypoint 1", 8},
        // Altura sobre altura_max_m.
        {"{\"mission_number\":9,\"home\":{\"latitude\":21.16,\"longitude\":-86.85},\"geocerca_m\":8000,\"altura_max_m\":100,"
         "\"coordinates_list\":[{\"latitude\":21.161,\"longitude\":-86.851,\"altitude\":12},{\"latitude\":21.162,\"longitude\":-86.85,\"altitude\":101},"
         "{\"latitude\":21.162,\"longitude\":-86.852,\"altitude\":12}]}", "waypoint 1", 9},
        // Sin altitude.
        {"{\"mission_number\":10,\"home\":{\"latitude\":21.16,\"longitude\":-86.85},\"geocerca_m\":8000,\"altura_max_m\":122,"
         "\"coordinates_list\":[{\"latitude\":21.161,\"longitude\":-86.851},{\"latitude\":21.162,\"longitude\":-86.85,\"altitude\":1},"
         "{\"latitude\":21.162,\"longitude\":-86.852,\"altitude\":12}]}", "altitude", 10},
        // Demostración con coordinates_list.
        {"{\"mission_number\":11,\"geocerca_m\":8000,\"altura_max_m\":122,\"demostracion\":true,\"coordinates_list\":[]}", "demostracion", 11},
        // Coordenada en hex (L5-12 también aquí).
        {"{\"mission_number\":12,\"home\":{\"latitude\":0x15,\"longitude\":-86.85},\"geocerca_m\":8000,\"altura_max_m\":122}", "home", 12},
    };
    for (size_t i = 0; i < sizeof(malos) / sizeof(malos[0]); i++) {
        char envoltura[700];
        snprintf(envoltura, sizeof(envoltura), "{\"mision\":%s}", malos[i].mision);
        json_trozo_t om = objeto(envoltura);
        REVISA(om.ini != NULL && json_miembro(om, "mision", &v));
        error[0] = '\0';
        const bool ok = parsear_mision(v, &m, &numero, error, sizeof(error));
        REVISA(!ok);
        REVISA(numero == malos[i].numero);
        if (strstr(error, malos[i].pista) == NULL) printf("INFO rechazo %zu: '%s' (se esperaba '%s')\n", i, error, malos[i].pista);
        REVISA(strstr(error, malos[i].pista) != NULL);
    }
    // 51 waypoints: más de los que acepta la API.
    n = snprintf(texto, sizeof(texto), "{\"mision\":{\"mission_number\":13,\"home\":{\"latitude\":21.16,\"longitude\":-86.85},"
                 "\"geocerca_m\":8000,\"altura_max_m\":122,\"coordinates_list\":[");
    for (int i = 0; i < 51; i++) n += snprintf(texto + n, sizeof(texto) - (size_t)n, "%s{\"latitude\":21.161,\"longitude\":-86.851,\"altitude\":1}", i ? "," : "");
    snprintf(texto + n, sizeof(texto) - (size_t)n, "]}}");
    o = objeto(texto);
    REVISA(json_miembro(o, "mision", &v) && !parsear_mision(v, &m, &numero, error, sizeof(error)));
    // Demostración (modo banco): válida sin home ni waypoints.
    o = objeto("{\"mision\":{\"mission_number\":42,\"tipo\":\"seco\",\"demostracion\":true,\"geocerca_m\":8000,\"altura_max_m\":122}}");
    REVISA(json_miembro(o, "mision", &v) && parsear_mision(v, &m, &numero, error, sizeof(error)) && m.demostracion
           && m.n_waypoints == 0 && numero == 42);

    // Eventos: siempre con mission_number (§7.3).
    char e[768];
    imprimir_json("mision_iniciada", e, armar_evento_mision(e, sizeof(e), "iniciada", 41, "inundado", 50, "geocerca activa, pilotaje manual"));
    imprimir_json("mision_rechazada", e, armar_evento_mision(e, sizeof(e), "rechazada", 8, NULL, -1, "waypoint 1: \"lejos\""));
    imprimir_json("mision_rechazada_sin_numero", e, armar_evento_mision(e, sizeof(e), "rechazada", -1, "", -1, "falta mission_number"));

    // sha256 de la orden OTA.
    uint8_t sha[32];
    REVISA(enlace_hex_a_sha256("00112233445566778899aabbccddeeffFFEEDDCCBBAA99887766554433221100", sha)
           && sha[0] == 0x00 && sha[1] == 0x11 && sha[15] == 0xff && sha[16] == 0xff && sha[31] == 0x00);
    REVISA(!enlace_hex_a_sha256("0011", sha));
    REVISA(!enlace_hex_a_sha256("g0112233445566778899aabbccddeeffFFEEDDCCBBAA99887766554433221100", sha));
    REVISA(!enlace_hex_a_sha256("00112233445566778899aabbccddeeffFFEEDDCCBBAA998877665544332211000", sha));
    REVISA(!enlace_hex_a_sha256(NULL, sha));
}

/* R2F-05 / R2F-07: armar con OTA sin confirmar; misiones con el dron armado. */
static void prueba_mision_armado(void)
{
    comando_vuelo_t armar = {.tipo = CMD_ARMAR}, probar = {.tipo = CMD_PROBAR_MOTOR};
    REVISA(rechazo_previo_ota(&armar, false, 0, false, true) != NULL);
    REVISA(strstr(rechazo_previo_ota(&armar, false, 0, false, true), "OTA sin confirmar") != NULL);
    REVISA(rechazo_previo_ota(&armar, false, 0, false, false) == NULL);
    REVISA(rechazo_previo_ota(&probar, false, 0, false, true) == NULL);   // el banco sí (el rollback se pospone)
    // iniciar_mision: solo desarmado; demostración solo en banco.
    REVISA(rechazo_mision(true, false, true, MODO_VUELO, true, false) != NULL);
    REVISA(rechazo_mision(true, true, true, MODO_BANCO, true, false) != NULL);
    REVISA(rechazo_mision(true, true, false, MODO_VUELO, false, false) != NULL);
    REVISA(rechazo_mision(true, true, false, MODO_BANCO, false, false) == NULL);
    REVISA(rechazo_mision(true, false, false, MODO_VUELO, false, false) == NULL);
    // abortar_mision armado: solo el dueño de las palancas; desarmado, cualquiera.
    REVISA(rechazo_mision(false, false, true, MODO_VUELO, false, false) != NULL);
    REVISA(rechazo_mision(false, false, true, MODO_VUELO, true, false) == NULL);
    REVISA(rechazo_mision(false, false, false, MODO_VUELO, false, false) == NULL);
    // R3F-11: desarmado, una misión activa de otro panel no se reemplaza...
    // R4F-08: ...pero ABORTARLA puede cualquier panel autorizado (si el dueño no vuelve).
    REVISA(rechazo_mision(false, false, false, MODO_VUELO, false, true) == NULL);
    // R5F-06: tras un abortar ajeno en tierra, el primer armar en VUELO se rechaza (avisa que
    // ya no hay geocerca); en banco no; sin abortar ajeno, nunca. El motivo cabe en estado_dron.
    {
        const char *m = rechazo_armar_tras_abortar(true, MODO_VUELO);
        REVISA(m != NULL && strlen(m) < 48 && strstr(m, "armar") == m);
        REVISA(rechazo_armar_tras_abortar(true, MODO_BANCO) == NULL);
        REVISA(rechazo_armar_tras_abortar(false, MODO_VUELO) == NULL);
        REVISA(rechazo_armar_tras_abortar(false, MODO_BANCO) == NULL);
    }
    // R6F-07: el aviso solo lo consume el segundo armar del MISMO panel; otro panel no se lo quita.
    {
        aviso_abortar_t av;
        aviso_abortar_borrar(&av);
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "A") == NULL);        // sin aviso: pasa
        aviso_abortar_activar(&av);                                        // B abortó la misión de A
        REVISA(aviso_abortar_armar(&av, MODO_BANCO, "A") == NULL && av.activo);   // banco: no se consume
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "B") != NULL);        // B arma: rechazado
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "A") != NULL);        // A todavía recibe el aviso
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "A") == NULL && !av.activo);  // A confirma
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "A") == NULL);        // ya no hay aviso
        aviso_abortar_activar(&av);
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "A") != NULL);
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "C") != NULL);        // otro panel en medio
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "A") != NULL);        // A debe confirmar de nuevo
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "A") == NULL);
    }
    // R7F-09: un panel sin "from" ("") también confirma con su segundo armar; y el modo encolado
    // ("modo vuelo" que la telemetría aún no muestra) cuenta como vuelo.
    {
        aviso_abortar_t av;
        aviso_abortar_activar(&av);
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "") != NULL);
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "") == NULL && !av.activo);
        aviso_abortar_activar(&av);
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "") != NULL);
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "A") != NULL);   // otro panel en medio
        REVISA(aviso_abortar_armar(&av, MODO_VUELO, "") != NULL);    // "" debe confirmar de nuevo
        REVISA(modo_para_aviso(MODO_BANCO, true, MODO_VUELO) == MODO_VUELO);
        REVISA(modo_para_aviso(MODO_BANCO, false, MODO_VUELO) == MODO_BANCO);
        REVISA(modo_para_aviso(MODO_VUELO, true, MODO_BANCO) == MODO_VUELO);
        REVISA(modo_para_aviso(MODO_BANCO, true, MODO_BANCO) == MODO_BANCO);
    }
    REVISA(rechazo_mision(false, false, true, MODO_VUELO, false, true) != NULL);   // armado: no (solo el piloto)
    REVISA(rechazo_mision(true, false, false, MODO_VUELO, false, true) != NULL);
    REVISA(rechazo_mision(true, true, false, MODO_BANCO, false, true) != NULL);
    REVISA(rechazo_mision(false, false, true, MODO_VUELO, true, true) == NULL);   // armado: manda el piloto
    // R3F-04: "max" solo es CAL_MAX_CONFIRMADO con "bateria_desconectada": true (booleano).
    {
        comando_vuelo_t c;
        char err[96];
        REVISA(parsear_comando_vuelo(objeto("{\"tipo\":\"comando\",\"action\":\"calibrar_esc\",\"paso\":\"max\"}"),
                                     "calibrar_esc", &c, err, sizeof(err)) == 1 && c.dato.calibrar == CAL_MAX);
        REVISA(parsear_comando_vuelo(objeto("{\"action\":\"calibrar_esc\",\"paso\":\"max\",\"bateria_desconectada\":true}"),
                                     "calibrar_esc", &c, err, sizeof(err)) == 1 && c.dato.calibrar == CAL_MAX_CONFIRMADO);
        REVISA(parsear_comando_vuelo(objeto("{\"action\":\"calibrar_esc\",\"paso\":\"max\",\"bateria_desconectada\":\"true\"}"),
                                     "calibrar_esc", &c, err, sizeof(err)) == 1 && c.dato.calibrar == CAL_MAX);
        REVISA(parsear_comando_vuelo(objeto("{\"action\":\"calibrar_esc\",\"paso\":\"min\",\"bateria_desconectada\":true}"),
                                     "calibrar_esc", &c, err, sizeof(err)) == 1 && c.dato.calibrar == CAL_MIN);
    }
    // La geocerca sale en la telemetría y en estado_dron (R2F-02).
    telemetria_vuelo_t t;
    memset(&t, 0, sizeof(t));
    t.estado = VUELO_ARMADO;
    t.geocerca_activa = t.geocerca_vigilando = true;
    t.geocerca_mision = 41;
    t.geocerca_dist_m = 87.4f;
    t.geocerca_alt_m = 12.3f;
    char m[TAM_TELEMETRIA];
    int n = armar_telemetria(m, sizeof(m), &t, NULL, -50, false);
    imprimir_json("telemetria_geocerca", m, n);
    REVISA(n > 0 && strstr(m, "\"geocerca\":{\"activa\":true,\"mision\":41,\"vigilando\":true,\"fin_pendiente\":false,\"distancia_m\":87,\"altura_m\":12.3}") != NULL);
    t.geocerca_activa = false;
    n = armar_estado_dron(m, TAM_ESTADO_DRON, &t, NULL, "0.1.8", "kanan", false, false);
    imprimir_json("estado_dron_geocerca", m, n);
    REVISA(n > 0 && strstr(m, "\"geocerca\":{\"activa\":false}") != NULL);
}

/* R3F-09: peores casos de tamaño (arnés r3fw/prueba_json_r3). */
static void prueba_tamanos_r3(void)
{
    static char m[4096];
    telemetria_vuelo_t t;
    memset(&t, 0, sizeof(t));
    t.estado = VUELO_FAILSAFE;
    t.modo = MODO_VUELO;
    t.imu_lista = true;
    t.geocerca_activa = t.geocerca_vigilando = t.geocerca_fin_pendiente = true;
    t.geocerca_mision = 4294967295u;
    t.geocerca_dist_m = 20015087.0f;
    t.geocerca_alt_m = 99999.9f;
    memset(t.motivo, '"', sizeof(t.motivo));   // 47 comillas: antes 94 B escapadas
    estado_sensores_t s = {.con_baro = true, .con_gps = true, .con_lidar = true};
    char version[32], maquina[64];
    memset(version, '9', 31);
    version[31] = 0;
    memset(maquina, 'm', 63);
    maquina[63] = 0;   // el nombre más largo que admite Kconfig
    int n = armar_estado_dron(m, TAM_ESTADO_DRON, &t, &s, version, maquina, true, true);
    printf("INFO estado_dron peor caso: %d B (búfer %d)\n", n, TAM_ESTADO_DRON);
    REVISA(n > 0 && n < TAM_ESTADO_DRON - 200);   // con margen
    REVISA(strstr(m, "\"motivo\":\"'''") != NULL);
    // Telemetría con FLT_MAX y lat/lon basura: cabe (las coordenadas fuera de rango van en null).
    telemetria_vuelo_t g = t;
    const float F = -FLT_MAX;
    g.kalman = (actitud_t){F, F, F, F, F, F};
    g.complementario = g.kalman;
    g.acelerador = g.lazo_hz = F;
    g.v_bateria = g.geocerca_dist_m = g.geocerca_alt_m = FLT_MAX;
    g.ms_sin_control = g.lazo_atraso_max_us = g.imu_errores_i2c = 4294967295u;
    for (int i = 0; i < 4; i++) g.motores_us[i] = 65535;
    estado_sensores_t gs = s;
    gs.baro = (estado_barometro_t){.listo = true, .presion_hpa = F, .temp_c = F, .altura_m = F, .hz = F, .errores_i2c = 4294967295u};
    gs.gps = (estado_gps_t){.listo = true, .fix = true, .tipo_fix = 255, .latitud = -1e300, .longitud = -1e300, .altitud_m = F,
                            .velocidad_ms = F, .hdop = F, .satelites_usados = 255, .satelites_vista = 255, .hz = F,
                            .frases_malas = 4294967295u};
    gs.lidar = (estado_lidar_t){.listo = true, .valido = true, .distancia_m = F, .fuerza = 65535, .hz = F, .tramas_malas = 4294967295u};
    n = armar_telemetria(m, TAM_TELEMETRIA, &g, &gs, -2147483647 - 1, true);
    printf("INFO telemetria FLT_MAX y lat/lon -1e300: %d B (tope %d)\n", n, TAM_TELEMETRIA);
    REVISA(n > 0 && strstr(m, "\"latitude\":null") != NULL);
    gs.gps.latitud = -89.9999999;
    gs.gps.longitud = -179.9999999;
    n = armar_telemetria(m, TAM_TELEMETRIA, &g, &gs, -2147483647 - 1, true);
    printf("INFO telemetria FLT_MAX y lat/lon validas: %d B (tope %d)\n", n, TAM_TELEMETRIA);
    REVISA(n > 0);
}

int main(void)
{
    prueba_lector();
    prueba_pid();
    prueba_tabla();
    prueba_palancas();
    prueba_comandos();
    prueba_dueno();
    prueba_numeros_json();
    prueba_pid_armado();
    prueba_rechazos();
    prueba_uso_cliente();
    prueba_vigilante();
    prueba_ota();
    prueba_mision();
    prueba_mision_armado();
    prueba_tamanos_r3();
    prueba_mensajes();
    printf("RESUMEN %d pruebas, %d fallos\n", pruebas, fallos);
    return fallos ? 1 : 0;
}
