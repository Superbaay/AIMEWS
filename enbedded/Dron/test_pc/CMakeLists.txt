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

enable_testing()
add_test(NAME armado COMMAND test_armado)
