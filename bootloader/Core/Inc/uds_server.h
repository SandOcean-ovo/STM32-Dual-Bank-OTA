#ifndef __UDS_SERVER_H
#define __UDS_SERVER_H

#include <stdint.h>
#include "stm32f1xx_hal.h"
#include "transport.h"

typedef enum
{
    UDS_SERVER_NO_DATA = 0,
    UDS_SERVER_HANDLED,
    UDS_SERVER_ERROR
} UDS_ServerResult_t;

void UDS_Server_Init(const transport_ops_t *transport);
void UDS_Server_InitUart(UART_HandleTypeDef *huart);
UDS_ServerResult_t UDS_Server_PollTransport(const transport_ops_t *transport);
UDS_ServerResult_t UDS_Server_Poll(void);
uint8_t UDS_Server_ShouldStayInBootloader(void);

#endif
