#pragma once
#include "esp_err.h"
#include "esp_log.h"
#define ESP_RETURN_ON_ERROR(x, tag, ...) do { esp_err_t err_rc_ = (x); if (err_rc_ != ESP_OK) { (void)(tag); return err_rc_; } } while (0)
#define ESP_RETURN_ON_FALSE(a, err_code, tag, ...) do { if (!(a)) { (void)(tag); return (err_code); } } while (0)
#define ESP_GOTO_ON_ERROR(x, goto_tag, log_tag, ...) do { esp_err_t err_rc_ = (x); if (err_rc_ != ESP_OK) { ret = err_rc_; (void)(log_tag); goto goto_tag; } } while (0)
#define ESP_GOTO_ON_FALSE(a, err_code, goto_tag, log_tag, ...) do { if (!(a)) { ret = (err_code); (void)(log_tag); goto goto_tag; } } while (0)
