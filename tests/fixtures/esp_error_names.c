#include "esp_err.h"

const char *esp_err_to_name(esp_err_t error)
{
    (void)error;
    return "injected host error";
}
