# Componente `control` (C puro, sin ESP-IDF)

Estimación de actitud, PID en cascada y mezcla de motores del dron v1 mejorado
(plan `Documents/SAMATI/planes/Plan_dron_v1_mejorado.md`, secciones 5.4–5.6b).
Solo usa `<math.h>`, `<stdbool.h>`, `<stdint.h>` y `<string.h>`, todo en `float`
(el ESP32-S3 tiene FPU de precisión simple; un `double` se haría por software, lento).
Sin `malloc`: todo el estado vive en structs que crea quien llama.

Por qué sin ESP-IDF: así se compila y se prueba **en la PC** sin la placa. Si el
mezclador mandara potencia al motor equivocado, una prueba lo detecta en segundos,
sin hélices ni riesgo.

Las convenciones (marco FRD, signos, numeración de motores, unidades) están en
`include/contratos.h`. Las interfaces (`include/*.h`) las fija el coordinador; aquí
solo se implementan.

## Archivos

| Archivo | Qué hace |
|---|---|
| `actitud.c` | `imu_a_cuerpo` (ejes del chip -> marco FRD según el montaje), ángulos del acelerómetro, **Kalman de 2 estados** (ángulo, sesgo) por eje, **complementario** (tau 0.5 s, el de `tarea_imu.c` pero en FRD), guiñada integrada y envuelta a ±180°, paso bajo de 100 Hz del giro para el PID. |
| `pid.c` | PID con derivada sobre la **medición** filtrada (1er orden), integral guardada ya multiplicada por `ki`, anti-windup (límite + integración condicional), `integral_en_cero`, validación de rangos de ganancias. |
| `mezclador.c` | Mezcla en X (contratos.h §3), saturación que **conserva la corrección** (mueve la potencia de los 4 y, si la corrección sola no cabe, la escala), ralentí, linealización con la tabla de empuje por motor+ESC (o mapeo lineal si no hay tabla) y el acelerador integrado desde la palanca del panel. |
| `controlador.c` | Cascada: lazo de ángulo (solo P, cada `LAZO_EXTERNO_DIVISOR` pasos = 500 Hz) -> lazo de velocidad (PID, 1 kHz). Guiñada en modo velocidad. Integral a 0 con acelerador < `CONTROL_ACELERADOR_MIN_INTEGRAL`. |
| `test/` | Pruebas en la PC (ver abajo). `prueba.h` es un mini framework de asserts propio. |

Uso típico en `tarea_vuelo` (1 kHz):

```c
imu_a_cuerpo(&orientacion, acel_sensor, giro_sensor, &muestra);
estimador_paso(&est, &muestra, LAZO_DT_S);
estimador_kalman(&est, &actitud);
acelerador = acelerador_actualizar(acelerador, palancas.potencia, LAZO_DT_S);
controlador_paso(&ctrl, &actitud, &palancas, acelerador, LAZO_DT_S, &entrada);
mezclador_mezclar(&entrada, &tabla_empuje, RALENTI_ARMADO, &salida);   // salida.us -> ESC
```

Decisiones de implementación que conviene saber:

- **Acelerador en 0** (`potencia <= 0`): los 4 motores van al ralentí **sin correcciones**
  (con ralentí 0, todos a 1000 us). En el suelo las correcciones no sirven y harían
  que los motores aceleren de forma desigual sin que nadie lo pida.
- **Compensación de arranque** (`mezclador_fijar_arranque`, solo sin tabla de empuje): cada ESC
  arranca su motor a un pulso distinto (medido el 30-nov de 25 en 25 us tras calibrar los ESC: M3 1100, M4 1100, M1 1200, M2 1350 us).
  El pulso lineal se remapea por tramos para que los 4 arranquen con el mismo empuje; 1000 y
  `US_LINEAL_MAX` no cambian. Los valores salen de Kconfig (`DRON_ARRANQUE_Mx_US`, 0 = no compensar).
- El ralentí es el piso normal de la potencia: `potencia < ralentí` sin corrección no
  marca `saturado`. `saturado` solo se activa si la corrección obligó a mover la potencia
  o a escalar la corrección.
- Las velocidades que usa el PID son el giro con paso bajo, **sin** restar el sesgo que
  estima el Kalman (el lazo de ángulo absorbe ese residuo; así un Kalman mal ajustado no
  contamina también el lazo de velocidad). En la Fase 2 se puede revisar.
- Se integra `p` en el alabeo y `q` en el cabeceo sin la cinemática completa de Euler:
  vale para ángulos pequeños (vuelo estabilizado, límite de ±30° de consigna).

## Cómo correr las pruebas

Desde `AIMEWS/enbedded/Dron` (gcc de MSYS2 en el PATH):

```sh
cmake -S components/control -B components/control/build_pc -G Ninja -DCMAKE_C_COMPILER=gcc
cmake --build components/control/build_pc
ctest --test-dir components/control/build_pc --output-on-failure
```

Se compila con `-Wall -Wextra -Wdouble-promotion -Werror`: un aviso también es un fallo.
Para ver los números que mide cada prueba: `components/control/build_pc/test/prueba_actitud.exe`.
Con un argumento guarda la corrida del Kalman en CSV para graficarla (ejercicio 3 del plan):
`prueba_actitud.exe giro.csv` (columnas `t, verdadero, acelerometro, kalman, complementario, sesgo_kalman`).

| Prueba | Qué comprueba |
|---|---|
| `prueba_mezclador` | Signos (alabeo + sube M3,M4; cabeceo + sube M2,M4; guiñada + sube M2,M3), saturación arriba/abajo conservando diferencias, corrección escalada, parado, mapeo lineal, tabla de empuje (el motor más fuerte recibe menos us para los mismos gramos), tablas inválidas, acelerador integrado. |
| `prueba_pid` | P, integral ya por `ki` (cambiar `ki` no da salto), límite, anti-windup, `integral_en_cero`, reset, derivada sin pico al cambiar consigna, filtro de la derivada, rangos válidos. |
| `prueba_actitud` | `imu_a_cuerpo` con el GY-521 (plano -> f_z = -1; `ay_s = +sin 10°` -> alabeo +10°; `ax_s = +sin 10°` -> cabeceo +10°), envolvimiento en ±180°, Kalman con datos sintéticos, quieto con sesgo. |
| `prueba_controlador` | **Prueba de sistema 7.1-c**: ala derecha abajo 10° -> suben M1 y M2; nariz arriba -> suben M1 y M3 (también desde los números crudos del sensor). Palancas, divisor del lazo externo, límite de velocidad deseada, integral con acelerador bajo. |

Los **datos sintéticos** se generan dentro de `prueba_actitud.c` con un generador propio
(LCG, semilla fija), así el resultado es idéntico en cualquier PC:
giro = velocidad verdadera + sesgo 0.5 °/s + ruido ±0.3 °/s; acelerómetro = gravedad con
el ángulo verdadero + ruido uniforme ±3°.

Resultados medidos (gcc 15, esta PC):

| Caso | Kalman | Complementario |
|---|---|---|
| Balanceo 20°·sin(2π·0.2 t), 60 s, Q/R ajustados al ruido | sesgo 0.502 °/s (real 0.5), RMS 0.043° | RMS 0.249° |
| Mismo, con `KALMAN_AJUSTE_DEFECTO` | sesgo 0.496 °/s, RMS 0.533° | RMS 0.249° |
| Quieto 40 s con sesgo 0.5 °/s: error medio | 0.000° | 0.252° (= sesgo · tau) |
| Luego 10 s sin acelerómetro (|f| = 1.3 g, rechazado) | -0.02° | 5.26° (deriva) |

El acelerómetro solo tiene RMS 1.73°. Con el dron quieto el complementario **no** se va
a infinito (el acelerómetro lo jala), pero se queda desviado `sesgo · tau`; el Kalman
estima el sesgo y lo resta, por eso queda en 0 y casi no deriva cuando se pierde el
acelerómetro. La guiñada (sin magnetómetro) sí deriva: 0.2 °/s · 50 s ≈ 10°.

## Q y R: las perillas del Kalman

- **R** (`r_medida`, °²): cuánto ruido tiene el ángulo del acelerómetro. Con el dron
  quieto es la **varianza** de `atan2(...)` alrededor de su media; con motores, la
  vibración la sube mucho. **R grande -> el filtro confía más en el giroscopio** (más
  suave, pero tarda más en corregir).
- **Q** (`q_angulo` °², `q_sesgo` (°/s)², **por paso** de 1 ms, contratos.h): cuánto
  puede equivocarse el modelo "ángulo += (giro − sesgo)·dt" en un paso. `q_angulo` cubre el
  ruido del giro; `q_sesgo` dice qué tan rápido puede cambiar el sesgo (temperatura).
  Q grande -> sigue más al acelerómetro y el sesgo estimado se mueve más (más ruidoso).
- Lo que importa es la **proporción** Q/R, no los números sueltos.

Con los valores de partida (`r_medida = 0.03`, o sea ruido de ~0.17°) el filtro cree que
el acelerómetro es mucho mejor de lo que es en la prueba sintética (±3°, varianza 3 °²) y
por eso su RMS (0.53°) sale peor que el del complementario. Es lo esperado: **no se
ajustan a ojo**.

### Cómo se ajustan en la Fase 2 (prueba 7.1-a2)

1. Grabar 60 s del IMU **quieto** y 60 s con los **motores girando sin hélices** (telemetría
   de banco: acelerómetro y giro crudos, ya en FRD).
2. **R** = varianza del ángulo del acelerómetro en cada grabación (la de motores es la que
   cuenta en vuelo).
3. **q_angulo** ≈ varianza del giro quieto · dt² (ruido del giro integrado en un paso).
4. **q_sesgo**: empezar muy chico (p. ej. 1e-9) y subirlo hasta que el sesgo estimado siga
   el cambio con la temperatura sin volverse ruidoso.
5. Pasar esas grabaciones por el estimador en la PC (como `prueba_actitud`) y comparar
   Kalman vs complementario; el ajuste final se manda al firmware.

Ejercicio 3 del plan, con estas pruebas: cambiar `r_medida` de `AJUSTE_SINTETICO` en
`test/prueba_actitud.c` a 30 (×10), recompilar y graficar el CSV: el Kalman se vuelve más
suave pero tarda más en seguir el ángulo (le cree menos al acelerómetro).

## Curvas de empuje por motor (0.1.6)
`mezclador_fijar_curvas()`: una ecuación por motor (LINEAL `g = a·(us−u0)` o EXPONENCIAL `g = a·(e^(b·(us−u0))−1)`)
con su último pulso medido (`us_max`). Si están fijadas tienen prioridad sobre la tabla y el mapeo lineal: el empuje
pedido (0..1) se pasa a gramos con el empuje común (la menor de las `curva_gramos(us_max)`) y cada motor recibe la
inversa exacta de SU curva, acotada a `[u0, us_max]` (nunca se extrapola). Las curvas medidas están en
`main/curvas_empuje.h` (Kconfig `DRON_CURVAS_EMPUJE`). Pruebas: `prueba_curvas`.
