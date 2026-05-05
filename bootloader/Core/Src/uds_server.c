#include "uds_server.h"
#include "transport_uart.h"
#include "uds_protocol.h"
#include "uds_service.h"

#define UDS_RESET_RESPONSE_DELAY_MS 500U

static uint8_t rx_buffer[UDS_MAX_REQUEST_LEN];
static const transport_ops_t *active_transport;

static uint8_t UDS_Server_ParseRequest(const uint8_t *data, uint16_t length, UDS_Request_t *request, UDS_Response_t *response)
{
    if(length == 0U)
    {
        return 0U;
    }

    request->sid = data[0];
    request->payload = &data[1];
    request->payload_len = length - 1U;
    response->len = 0U;

    return 1U;
}

void UDS_Server_Init(const transport_ops_t *transport)
{
    active_transport = transport;
    UDS_Service_Init();
}

void UDS_Server_InitUart(UART_HandleTypeDef *huart)
{
    Transport_UART_Init(huart);
    UDS_Server_Init(Transport_UART_GetOps());
}

UDS_ServerResult_t UDS_Server_PollTransport(const transport_ops_t *transport)
{
    UDS_Request_t request;
    UDS_Response_t response;
    uint16_t rx_len;
    HAL_StatusTypeDef status;

    if((transport == 0) ||
       (transport->try_receive == 0) ||
       (transport->send == 0))
    {
        return UDS_SERVER_ERROR;
    }

    status = transport->try_receive(transport->context, rx_buffer, sizeof(rx_buffer), &rx_len);
    if(status == HAL_TIMEOUT)
    {
        return UDS_SERVER_NO_DATA;
    }
    if(status != HAL_OK)
    {
        return UDS_SERVER_ERROR;
    }

    if(UDS_Server_ParseRequest(rx_buffer, rx_len, &request, &response) == 0U)
    {
        return UDS_SERVER_ERROR;
    }

    UDS_Service_Dispatch(&request, &response);
    if(response.len > 0U)
    {
        (void)transport->send(transport->context, response.data, response.len);
    }

    if(UDS_Service_IsResetPending() != 0U)
    {
        HAL_Delay(UDS_RESET_RESPONSE_DELAY_MS);
        HAL_NVIC_SystemReset();
    }

    return UDS_SERVER_HANDLED;
}

UDS_ServerResult_t UDS_Server_Poll(void)
{
    return UDS_Server_PollTransport(active_transport);
}

uint8_t UDS_Server_ShouldStayInBootloader(void)
{
    return UDS_Service_ShouldStayInBootloader();
}
