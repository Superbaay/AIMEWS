#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct i2c_mock_bus *i2c_master_bus_handle_t;
typedef struct i2c_mock_dev *i2c_master_dev_handle_t;
typedef enum { I2C_CLK_SRC_DEFAULT = 0 } i2c_clock_source_t;
typedef enum { I2C_ADDR_BIT_LEN_7 = 0 } i2c_addr_bit_len_t;
typedef struct {
    int i2c_port, sda_io_num, scl_io_num;
    i2c_clock_source_t clk_source;
    int glitch_ignore_cnt;
    struct { uint32_t enable_internal_pullup : 1; } flags;
} i2c_master_bus_config_t;
typedef struct {
    i2c_addr_bit_len_t dev_addr_length;
    uint16_t device_address;
    uint32_t scl_speed_hz;
} i2c_device_config_t;
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *c, i2c_master_bus_handle_t *b);
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t b);
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t b, const i2c_device_config_t *c, i2c_master_dev_handle_t *d);
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d);
esp_err_t i2c_master_bus_reset(i2c_master_bus_handle_t b);
esp_err_t i2c_master_probe(i2c_master_bus_handle_t b, uint16_t addr, int timeout_ms);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *w, size_t n, int timeout_ms);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *w, size_t nw, uint8_t *r, size_t nr,
                                      int timeout_ms);
