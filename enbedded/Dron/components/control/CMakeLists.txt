# Componente "control": C puro, SIN ESP-IDF (plan 5.3).
#  - Dentro de ESP-IDF (idf.py build): se registra como componente normal.
#  - En la PC: cmake -S components/control -B components/control/build_pc -G Ninja && cmake --build build_pc && ctest --test-dir build_pc
#    (gcc de MSYS2 en esta PC). Las pruebas viven en test/ (dueño: B-CONTROL).
set(fuentes_control actitud.c pid.c mezclador.c controlador.c banco.c geocerca.c)

if(ESP_PLATFORM)
    idf_component_register(SRCS ${fuentes_control}
                           INCLUDE_DIRS "include")
    # El S3 tiene FPU de precisión simple: avisa si algo se promueve a double sin querer.
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wdouble-promotion)
else()
    cmake_minimum_required(VERSION 3.16)
    project(control_pc C)
    set(CMAKE_C_STANDARD 11)
    add_library(control STATIC ${fuentes_control})
    target_include_directories(control PUBLIC include)
    target_compile_options(control PRIVATE -Wall -Wextra -Wdouble-promotion -Werror)
    target_link_libraries(control PUBLIC m)
    enable_testing()
    add_subdirectory(test)
endif()
