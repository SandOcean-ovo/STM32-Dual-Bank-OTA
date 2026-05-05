#ifndef __TRANSPORT_UART_H
#define __TRANSPORT_UART_H

#include <stdint.h>
#include "stm32f1xx_hal.h"
#include "transport.h"

void Transport_UART_Init(UART_HandleTypeDef *huart);
HAL_StatusTypeDef Transport_UART_TryReceive(uint8_t *buffer, uint16_t buffer_size, uint16_t *length);
HAL_StatusTypeDef Transport_UART_Send(const uint8_t *data, uint16_t length);
const transport_ops_t *Transport_UART_GetOps(void);

#endif
