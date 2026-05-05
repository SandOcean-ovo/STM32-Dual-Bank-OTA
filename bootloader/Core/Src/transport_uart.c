#include "transport_uart.h"

#define TRANSPORT_UART_FIRST_BYTE_TIMEOUT_MS 1U
#define TRANSPORT_UART_INTER_BYTE_TIMEOUT_MS 5U

static UART_HandleTypeDef *transport_huart;

static HAL_StatusTypeDef Transport_UART_OpsTryReceive(void *context,
                                                      uint8_t *buffer,
                                                      uint16_t buffer_size,
                                                      uint16_t *length)
{
    (void)context;
    return Transport_UART_TryReceive(buffer, buffer_size, length);
}

static HAL_StatusTypeDef Transport_UART_OpsSend(void *context, const uint8_t *data, uint16_t length)
{
    (void)context;
    return Transport_UART_Send(data, length);
}

static const transport_ops_t transport_uart_ops = {
    0,
    Transport_UART_OpsTryReceive,
    Transport_UART_OpsSend
};

void Transport_UART_Init(UART_HandleTypeDef *huart)
{
    transport_huart = huart;
}

HAL_StatusTypeDef Transport_UART_TryReceive(uint8_t *buffer, uint16_t buffer_size, uint16_t *length)
{
    uint16_t received = 0U;
    HAL_StatusTypeDef status;

    if((transport_huart == 0) || (buffer == 0) || (length == 0) || (buffer_size == 0U))
    {
        return HAL_ERROR;
    }

    *length = 0U;

    status = HAL_UART_Receive(transport_huart, &buffer[0], 1U, TRANSPORT_UART_FIRST_BYTE_TIMEOUT_MS);
    if(status != HAL_OK)
    {
        return status;
    }

    received = 1U;
    while(received < buffer_size)
    {
        status = HAL_UART_Receive(transport_huart, &buffer[received], 1U, TRANSPORT_UART_INTER_BYTE_TIMEOUT_MS);
        if(status != HAL_OK)
        {
            break;
        }
        received++;
    }

    *length = received;
    return HAL_OK;
}

HAL_StatusTypeDef Transport_UART_Send(const uint8_t *data, uint16_t length)
{
    if((transport_huart == 0) || (data == 0) || (length == 0U))
    {
        return HAL_ERROR;
    }

    return HAL_UART_Transmit(transport_huart, (uint8_t *)data, length, HAL_MAX_DELAY);
}

const transport_ops_t *Transport_UART_GetOps(void)
{
    return &transport_uart_ops;
}
