# Fuentes del dron v1 mejorado. Cada archivo tiene UN dueño (plan 9.1):
#   C-HW:      main.c tarea_vuelo.c esc_pwm.c armado.c vuelo_estado.c bateria.c
#   D-ENLACE:  enlace_api.c ajustes_nvs.c ota_dron.c
#   SENSORES:  sensores.c tarea_barometro.c tarea_gps.c tarea_lidar.c (de Dron_telemetria_ws)
idf_component_register(SRCS "main.c" "tarea_vuelo.c" "esc_pwm.c" "armado.c" "vuelo_estado.c" "bateria.c"
                            "enlace_api.c" "ajustes_nvs.c" "ota_dron.c"
                            "sensores.c" "tarea_barometro.c" "tarea_gps.c" "tarea_lidar.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES control mpu6x00 ms5611 neo6m tfminiplus net_wifi esp_driver_uart esp_driver_i2c esp_driver_gpio esp_driver_ledc
                                  esp_adc esp_timer esp_wifi esp_netif esp_event nvs_flash esp_http_client
                                  mbedtls espressif__esp_websocket_client esp_https_ota app_update
                                  esp_app_format)
