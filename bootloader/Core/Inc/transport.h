#ifndef __TRANSPORT_H
#define __TRANSPORT_H

#include <stdint.h>
#include "stm32f1xx_hal.h"

typedef HAL_StatusTypeDef (*transport_try_receive_fn_t)(void *context,
                                                        uint8_t *buffer,
                                                        uint16_t buffer_size,
                                                        uint16_t *length);
typedef HAL_StatusTypeDef (*transport_send_fn_t)(void *context,
                                                const uint8_t *data,
                                                uint16_t length);

typedef struct
{
    void *context;
    transport_try_receive_fn_t try_receive;
    transport_send_fn_t send;
} transport_ops_t;

#endif
