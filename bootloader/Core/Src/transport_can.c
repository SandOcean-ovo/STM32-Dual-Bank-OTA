#include "transport_can.h"
#include "boot_config.h"

#define TRANSPORT_CAN_RX_TIMEOUT_MS 1U
#define TRANSPORT_CAN_TX_TIMEOUT_MS 10U
#define TRANSPORT_CAN_CF_TIMEOUT_MS 100U
#define TRANSPORT_CAN_FC_TIMEOUT_MS 100U
#define TRANSPORT_CAN_FLOW_STATUS_CTS 0x00U
#define TRANSPORT_CAN_STMIN_MS 0U

static CAN_HandleTypeDef *transport_hcan;
static uint8_t transport_can_started;

static HAL_StatusTypeDef Transport_CAN_OpsTryReceive(void *context,
                                                     uint8_t *buffer,
                                                     uint16_t buffer_size,
                                                     uint16_t *length)
{
    (void)context;
    return Transport_CAN_TryReceive(buffer, buffer_size, length);
}

static HAL_StatusTypeDef Transport_CAN_OpsSend(void *context, const uint8_t *data, uint16_t length)
{
    (void)context;
    return Transport_CAN_Send(data, length);
}

static const transport_ops_t transport_can_ops = {
    0,
    Transport_CAN_OpsTryReceive,
    Transport_CAN_OpsSend
};

static HAL_StatusTypeDef Transport_CAN_ConfigFilter(CAN_HandleTypeDef *hcan)
{
    CAN_FilterTypeDef filter;

    filter.FilterBank = 0U;
    filter.FilterMode = CAN_FILTERMODE_IDMASK;
    filter.FilterScale = CAN_FILTERSCALE_32BIT;
    filter.FilterIdHigh = (uint16_t)(BOOT_CAN_REQUEST_STD_ID << 5);
    filter.FilterIdLow = 0U;
    filter.FilterMaskIdHigh = (uint16_t)(0x7FFU << 5);
    filter.FilterMaskIdLow = 0U;
    filter.FilterFIFOAssignment = CAN_RX_FIFO0;
    filter.FilterActivation = CAN_FILTER_ENABLE;
    filter.SlaveStartFilterBank = 14U;

    return HAL_CAN_ConfigFilter(hcan, &filter);
}

static HAL_StatusTypeDef Transport_CAN_ReadFrame(uint8_t *data, uint8_t *length, uint32_t timeout_ms)
{
    CAN_RxHeaderTypeDef rx_header;
    uint32_t start_tick;

    if((transport_hcan == 0) || (data == 0) || (length == 0))
    {
        return HAL_ERROR;
    }

    start_tick = HAL_GetTick();
    while(HAL_CAN_GetRxFifoFillLevel(transport_hcan, CAN_RX_FIFO0) == 0U)
    {
        if((HAL_GetTick() - start_tick) >= timeout_ms)
        {
            return HAL_TIMEOUT;
        }
    }

    if(HAL_CAN_GetRxMessage(transport_hcan, CAN_RX_FIFO0, &rx_header, data) != HAL_OK)
    {
        return HAL_ERROR;
    }

    if((rx_header.IDE != CAN_ID_STD) ||
       (rx_header.RTR != CAN_RTR_DATA) ||
       (rx_header.StdId != BOOT_CAN_REQUEST_STD_ID) ||
       (rx_header.DLC == 0U) ||
       (rx_header.DLC > 8U))
    {
        return HAL_ERROR;
    }

    *length = (uint8_t)rx_header.DLC;
    return HAL_OK;
}

static HAL_StatusTypeDef Transport_CAN_WriteFrame(const uint8_t *data, uint8_t length)
{
    CAN_TxHeaderTypeDef tx_header;
    uint8_t tx_data[8] = {0};
    uint32_t tx_mailbox;
    uint32_t start_tick;
    HAL_StatusTypeDef status;
    uint8_t i;

    if((transport_hcan == 0) || (data == 0) || (length == 0U) || (length > 8U))
    {
        return HAL_ERROR;
    }

    tx_header.StdId = BOOT_CAN_RESPONSE_STD_ID;
    tx_header.ExtId = 0U;
    tx_header.IDE = CAN_ID_STD;
    tx_header.RTR = CAN_RTR_DATA;
    tx_header.DLC = length;
    tx_header.TransmitGlobalTime = DISABLE;

    for(i = 0U; i < length; i += 1U)
    {
        tx_data[i] = data[i];
    }

    start_tick = HAL_GetTick();
    while(HAL_CAN_GetTxMailboxesFreeLevel(transport_hcan) == 0U)
    {
        if((HAL_GetTick() - start_tick) >= TRANSPORT_CAN_TX_TIMEOUT_MS)
        {
            return HAL_TIMEOUT;
        }
    }

    status = HAL_CAN_AddTxMessage(transport_hcan, &tx_header, tx_data, &tx_mailbox);
    if(status != HAL_OK)
    {
        return status;
    }

    start_tick = HAL_GetTick();
    while(HAL_CAN_IsTxMessagePending(transport_hcan, tx_mailbox) != 0U)
    {
        if((HAL_GetTick() - start_tick) >= TRANSPORT_CAN_TX_TIMEOUT_MS)
        {
            return HAL_TIMEOUT;
        }
    }

    return HAL_OK;
}

static HAL_StatusTypeDef Transport_CAN_SendFlowControl(void)
{
    uint8_t frame[3];

    frame[0] = 0x30U | TRANSPORT_CAN_FLOW_STATUS_CTS;
    frame[1] = 0x00U;
    frame[2] = TRANSPORT_CAN_STMIN_MS;

    return Transport_CAN_WriteFrame(frame, sizeof(frame));
}

static HAL_StatusTypeDef Transport_CAN_WaitFlowControl(uint8_t *stmin_ms)
{
    uint8_t frame[8];
    uint8_t frame_len;

    if(stmin_ms == 0)
    {
        return HAL_ERROR;
    }

    if(Transport_CAN_ReadFrame(frame, &frame_len, TRANSPORT_CAN_FC_TIMEOUT_MS) != HAL_OK)
    {
        return HAL_TIMEOUT;
    }

    if((frame_len < 3U) ||
       ((frame[0] >> 4) != 0x3U) ||
       ((frame[0] & 0x0FU) != TRANSPORT_CAN_FLOW_STATUS_CTS))
    {
        return HAL_ERROR;
    }

    *stmin_ms = frame[2];
    return HAL_OK;
}

HAL_StatusTypeDef Transport_CAN_Init(CAN_HandleTypeDef *hcan)
{
    if(hcan == 0)
    {
        return HAL_ERROR;
    }

    transport_hcan = hcan;

    if(Transport_CAN_ConfigFilter(hcan) != HAL_OK)
    {
        return HAL_ERROR;
    }

    if(HAL_CAN_Start(hcan) != HAL_OK)
    {
        return HAL_ERROR;
    }

    transport_can_started = 1U;
    return HAL_OK;
}

HAL_StatusTypeDef Transport_CAN_TryReceive(uint8_t *buffer, uint16_t buffer_size, uint16_t *length)
{
    uint8_t rx_data[8];
    uint8_t rx_len;
    uint8_t frame_type;
    uint16_t payload_len;
    uint16_t copied;
    uint16_t chunk_len;
    uint8_t expected_sn;
    uint8_t i;

    if((transport_hcan == 0) ||
       (transport_can_started == 0U) ||
       (buffer == 0) ||
       (length == 0) ||
       (buffer_size == 0U))
    {
        return HAL_ERROR;
    }

    *length = 0U;
    if(Transport_CAN_ReadFrame(rx_data, &rx_len, TRANSPORT_CAN_RX_TIMEOUT_MS) != HAL_OK)
    {
        return HAL_TIMEOUT;
    }

    frame_type = rx_data[0] >> 4;
    if(frame_type == 0x0U)
    {
        payload_len = rx_data[0] & 0x0FU;
        if((payload_len == 0U) || (payload_len > 7U) || ((payload_len + 1U) > rx_len) || (payload_len > buffer_size))
        {
            return HAL_ERROR;
        }

        for(i = 0U; i < payload_len; i += 1U)
        {
            buffer[i] = rx_data[i + 1U];
        }
        *length = payload_len;
        return HAL_OK;
    }

    if(frame_type != 0x1U)
    {
        return HAL_ERROR;
    }

    if(rx_len < 2U)
    {
        return HAL_ERROR;
    }

    payload_len = (uint16_t)(((uint16_t)(rx_data[0] & 0x0FU) << 8) | rx_data[1]);
    if((payload_len == 0U) || (payload_len > buffer_size))
    {
        return HAL_ERROR;
    }

    copied = 0U;
    chunk_len = rx_len - 2U;
    if(chunk_len > payload_len)
    {
        chunk_len = payload_len;
    }
    for(i = 0U; i < chunk_len; i += 1U)
    {
        buffer[copied] = rx_data[i + 2U];
        copied += 1U;
    }

    if(Transport_CAN_SendFlowControl() != HAL_OK)
    {
        return HAL_ERROR;
    }

    expected_sn = 1U;
    while(copied < payload_len)
    {
        if(Transport_CAN_ReadFrame(rx_data, &rx_len, TRANSPORT_CAN_CF_TIMEOUT_MS) != HAL_OK)
        {
            return HAL_TIMEOUT;
        }

        if((rx_data[0] >> 4) != 0x2U)
        {
            return HAL_ERROR;
        }

        if((rx_data[0] & 0x0FU) != expected_sn)
        {
            return HAL_ERROR;
        }

        chunk_len = payload_len - copied;
        if(chunk_len > (rx_len - 1U))
        {
            chunk_len = rx_len - 1U;
        }

        for(i = 0U; i < chunk_len; i += 1U)
        {
            buffer[copied] = rx_data[i + 1U];
            copied += 1U;
        }

        expected_sn = (expected_sn + 1U) & 0x0FU;
    }

    *length = copied;
    return HAL_OK;
}

HAL_StatusTypeDef Transport_CAN_Send(const uint8_t *data, uint16_t length)
{
    uint8_t frame[8] = {0};
    uint16_t offset;
    uint16_t chunk_len;
    uint8_t sn;
    uint8_t stmin_ms;
    uint8_t i;

    if((transport_hcan == 0) ||
       (transport_can_started == 0U) ||
       (data == 0) ||
       (length == 0U))
    {
        return HAL_ERROR;
    }

    if(length <= 7U)
    {
        frame[0] = (uint8_t)length;
        for(i = 0U; i < length; i += 1U)
        {
            frame[i + 1U] = data[i];
        }
        return Transport_CAN_WriteFrame(frame, (uint8_t)(length + 1U));
    }

    if(length > 0x0FFFU)
    {
        return HAL_ERROR;
    }

    frame[0] = 0x10U | (uint8_t)(length >> 8);
    frame[1] = (uint8_t)length;
    chunk_len = 6U;
    for(i = 0U; i < chunk_len; i += 1U)
    {
        frame[i + 2U] = data[i];
    }
    if(Transport_CAN_WriteFrame(frame, 8U) != HAL_OK)
    {
        return HAL_ERROR;
    }

    if(Transport_CAN_WaitFlowControl(&stmin_ms) != HAL_OK)
    {
        return HAL_ERROR;
    }

    offset = chunk_len;
    sn = 1U;
    while(offset < length)
    {
        frame[0] = 0x20U | sn;
        chunk_len = length - offset;
        if(chunk_len > 7U)
        {
            chunk_len = 7U;
        }
        for(i = 0U; i < chunk_len; i += 1U)
        {
            frame[i + 1U] = data[offset + i];
        }

        if(Transport_CAN_WriteFrame(frame, (uint8_t)(chunk_len + 1U)) != HAL_OK)
        {
            return HAL_ERROR;
        }

        offset += chunk_len;
        sn = (sn + 1U) & 0x0FU;
        if(stmin_ms != 0U)
        {
            HAL_Delay(stmin_ms);
        }
    }

    return HAL_OK;
}

const transport_ops_t *Transport_CAN_GetOps(void)
{
    return &transport_can_ops;
}
