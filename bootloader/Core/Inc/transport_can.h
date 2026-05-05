#ifndef __TRANSPORT_CAN_H
#define __TRANSPORT_CAN_H

#include <stdint.h>
#include "stm32f1xx_hal.h"
#include "transport.h"

HAL_StatusTypeDef Transport_CAN_Init(CAN_HandleTypeDef *hcan);
HAL_StatusTypeDef Transport_CAN_TryReceive(uint8_t *buffer, uint16_t buffer_size, uint16_t *length);
HAL_StatusTypeDef Transport_CAN_Send(const uint8_t *data, uint16_t length);
const transport_ops_t *Transport_CAN_GetOps(void);

#endif
