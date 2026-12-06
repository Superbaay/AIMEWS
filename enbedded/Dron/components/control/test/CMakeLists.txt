# Pruebas del componente control en la PC (plan 7.1-a). Las usa
# add_subdirectory(test) del CMakeLists.txt del componente (solo fuera de ESP-IDF).
#
#   cd enbedded/Dron
#   cmake -S components/control -B components/control/build_pc -G Ninja -DCMAKE_C_COMPILER=gcc
#   cmake --build components/control/build_pc
#   ctest --test-dir components/control/build_pc --output-on-failure
#
# Un ejecutable por módulo: si falla uno, CTest dice cuál.
set(pruebas_control
    prueba_mezclador
    prueba_pid
    prueba_actitud
    prueba_controlador
    prueba_banco
    prueba_geocerca
)

foreach(prueba IN LISTS pruebas_control)
    add_executable(${prueba} ${prueba}.c)
    target_link_libraries(${prueba} PRIVATE control)
    # Las mismas banderas que la librería: una prueba con avisos tampoco pasa.
    target_compile_options(${prueba} PRIVATE -Wall -Wextra -Wdouble-promotion -Werror)
    add_test(NAME ${prueba} COMMAND ${prueba})
endforeach()
