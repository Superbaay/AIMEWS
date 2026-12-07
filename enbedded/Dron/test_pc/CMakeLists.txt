# Prueba en la PC de main/armado.c (C puro): gcc de MSYS2 + CTest. Sin placa ni ESP-IDF.
#   cmake -S test_pc -B test_pc/build -G Ninja
#   cmake --build test_pc/build
#   ctest --test-dir test_pc/build --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(dron_test_pc C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_executable(test_armado test_armado.c ../main/armado.c)
# armado.h está en main/ y contratos.h en el componente control.
target_include_directories(test_armado PRIVATE ../main ../components/control/include)
# -Wdouble-promotion: en el S3 un double se calcula por software (lento); que avise.
target_compile_options(test_armado PRIVATE -Wall -Wextra -Wdouble-promotion -Werror)
target_link_libraries(test_armado PRIVATE m)

# Sensores (auditoría R1 L7): fuentes REALES de los drivers y de tarea_barometro sobre un
# ESP-IDF simulado (stub/ + mock_idf.c: reloj, tareas y bus I2C con fallos inyectables).
add_executable(test_sensores test_sensores.c mock_idf.c
    ../components/neo6m/neo6m_nmea.c
    ../components/tfminiplus/tfminiplus_proto.c
    ../components/ms5611/ms5611.c
    ../components/mpu6x00/mpu6x00.c
    ../main/tarea_barometro.c)
target_include_directories(test_sensores PRIVATE stub . ../main ../components/control/include
    ../components/neo6m/include ../components/tfminiplus/include ../components/ms5611/include
    ../components/mpu6x00/include)
target_compile_options(test_sensores PRIVATE -Wall -Wextra -Werror -Wno-unused-parameter)
target_link_libraries(test_sensores PRIVATE m)

# Auditoría R3 (R3F-01/02/03/07/08/10): failsafe con viento, LiDAR ciego, baro trabado, sin baro.
add_executable(test_failsafe_r3 test_failsafe_r3.c ../main/armado.c)
target_include_directories(test_failsafe_r3 PRIVATE ../main ../components/control/include)
target_compile_options(test_failsafe_r3 PRIVATE -Wall -Wextra -Werror)
target_link_libraries(test_failsafe_r3 PRIVATE m)

# Auditoría R4 (R4F-01/02/03/07): vibración por eje, escala del acelerómetro, dron liviano,
# corrientes ascendentes y LiDAR sobre un arbusto.
add_executable(test_failsafe_r4 test_failsafe_r4.c ../main/armado.c)
target_include_directories(test_failsafe_r4 PRIVATE ../main ../components/control/include)
target_compile_options(test_failsafe_r4 PRIVATE -Wall -Wextra -Werror -Wdouble-promotion)
target_link_libraries(test_failsafe_r4 PRIVATE m)

# Auditoría R5 (R5F-01..05): crucero inclinado o subiendo sin baro, apoyo blando con baro, LiDAR
# bajo al entrar, piloto que bajaba, error de escala en vuelo, corriente de 14 m/s.
add_executable(test_failsafe_r5 test_failsafe_r5.c ../main/armado.c)
target_include_directories(test_failsafe_r5 PRIVATE ../main ../components/control/include)
target_compile_options(test_failsafe_r5 PRIVATE -Wall -Wextra -Werror -Wdouble-promotion)
target_link_libraries(test_failsafe_r5 PRIVATE m)

# Auditoría R6 (R6F-01..04, R6F-06): el barómetro falla en el aire (acelerador monótono), flotar
# aprendido con baro, dron más pesado que el configurado bajando con baro.
add_executable(test_failsafe_r6 test_failsafe_r6.c ../main/armado.c)
target_include_directories(test_failsafe_r6 PRIVATE ../main ../components/control/include)
target_compile_options(test_failsafe_r6 PRIVATE -Wall -Wextra -Werror -Wdouble-promotion)
target_link_libraries(test_failsafe_r6 PRIVATE m)

# Auditoría R7 (R7F-01/03/04/05): baro congelado con ruido, sin flotar aprendido, freno con LiDAR,
# falla corta del baro en el failsafe.
add_executable(test_failsafe_r7 test_failsafe_r7.c ../main/armado.c)
target_include_directories(test_failsafe_r7 PRIVATE ../main ../components/control/include)
target_compile_options(test_failsafe_r7 PRIVATE -Wall -Wextra -Werror -Wdouble-promotion)
target_link_libraries(test_failsafe_r7 PRIVATE m)

# Auditoría R8 (R8F-02/03/04/05): follaje bajo el LiDAR, baro que muere en subida continua, aterrizar
# armado, baro intermitente.
add_executable(test_failsafe_r8 test_failsafe_r8.c ../main/armado.c)
target_include_directories(test_failsafe_r8 PRIVATE ../main ../components/control/include)
target_compile_options(test_failsafe_r8 PRIVATE -Wall -Wextra -Werror -Wdouble-promotion)
target_link_libraries(test_failsafe_r8 PRIVATE m)

# tarea_vuelo.c REAL (se incluye) con stubs de IMU/ESC/cola/sensores: auditoría R2 (R2F-02/03/06/07).
add_executable(test_tarea_vuelo test_tarea_vuelo.c ../main/armado.c
    ../components/control/actitud.c ../components/control/banco.c ../components/control/controlador.c
    ../components/control/geocerca.c ../components/control/mezclador.c ../components/control/pid.c)
target_include_directories(test_tarea_vuelo PRIVATE stub ../main ../components/control/include
    ../components/mpu6x00/include)
target_compile_options(test_tarea_vuelo PRIVATE -Wall -Wno-unused-function)
target_link_libraries(test_tarea_vuelo PRIVATE m)

enable_testing()
add_test(NAME armado COMMAND test_armado)
add_test(NAME sensores COMMAND test_sensores)
add_test(NAME tarea_vuelo COMMAND test_tarea_vuelo)
add_test(NAME failsafe_r3 COMMAND test_failsafe_r3)
add_test(NAME failsafe_r4 COMMAND test_failsafe_r4)
add_test(NAME failsafe_r5 COMMAND test_failsafe_r5)
add_test(NAME failsafe_r6 COMMAND test_failsafe_r6)
add_test(NAME failsafe_r7 COMMAND test_failsafe_r7)
add_test(NAME failsafe_r8 COMMAND test_failsafe_r8)
