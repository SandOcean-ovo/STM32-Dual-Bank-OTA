#include "uds_service.h"
#include "boot_config.h"
#include "crc.h"
#include "iwdg.h"
#include "main.h"
#include "metadata.h"

static UDS_Session_t current_session;
static uint8_t reset_pending;
static uint8_t security_unlocked;
static uint8_t seed_issued;
static uint32_t current_seed;
static uint8_t download_active;
static uint32_t download_base_addr;
static uint32_t download_next_addr;
static uint32_t download_expected_size;
static uint32_t download_received_size;
static uint8_t download_expected_block;

#define UDS_SECURITY_SEED_VALUE 0x12345678U
#define UDS_SECURITY_KEY_MASK   0xA5A5A5A5U
#define UDS_DOWNLOAD_FORMAT_RAW 0x00U
#define UDS_DOWNLOAD_ALFI_44    0x44U
#define UDS_TRANSFER_BLOCK_MAX  (UDS_MAX_REQUEST_LEN - 2U)

static void UDS_Response_Positive(UDS_Response_t *response, uint8_t sid)
{
    response->data[0] = sid + UDS_POSITIVE_RESPONSE_ADD;
    response->len = 1U;
}

static void UDS_Response_Negative(UDS_Response_t *response, uint8_t sid, UDS_NegativeResponseCode_t nrc)
{
    response->data[0] = UDS_SID_NEGATIVE_RESPONSE;
    response->data[1] = sid;
    response->data[2] = (uint8_t)nrc;
    response->len = 3U;
}

static uint16_t UDS_ReadU16BE(const uint8_t *data)
{
    return (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
}

static uint32_t UDS_ReadU32BE(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) |
           ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) |
           ((uint32_t)data[3]);
}

static void UDS_WriteU32BE(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)(value >> 24);
    data[1] = (uint8_t)(value >> 16);
    data[2] = (uint8_t)(value >> 8);
    data[3] = (uint8_t)value;
}

static uint32_t UDS_Security_CalculateKey(uint32_t seed)
{
    return ((seed << 3) | (seed >> 29)) ^ UDS_SECURITY_KEY_MASK;
}

static uint32_t UDS_GetInactiveSlotAddr(void)
{
    Metadata_t metadata;

    if((Metadata_Read(&metadata) != 0U) && (metadata.active_slot == 1U))
    {
        return APP_SLOT_A_ADDR;
    }

    return APP_SLOT_B_ADDR;
}

static uint8_t UDS_IsValidSlotStart(uint32_t address)
{
    return ((address == APP_SLOT_A_ADDR) || (address == APP_SLOT_B_ADDR)) ? 1U : 0U;
}

static uint8_t UDS_IsRangeInsideSlot(uint32_t address, uint32_t size, uint32_t slot_addr)
{
    uint32_t end_addr;

    if((UDS_IsValidSlotStart(slot_addr) == 0U) || (size == 0U) || (size > APP_SLOT_SIZE))
    {
        return 0U;
    }

    end_addr = address + size;
    if((end_addr < address) || (address < slot_addr) || (end_addr > (slot_addr + APP_SLOT_SIZE)))
    {
        return 0U;
    }

    return 1U;
}

static uint8_t UDS_IsImageLinkedForSlot(uint32_t slot_addr)
{
    uint32_t msp;
    uint32_t reset_vector;

    if(UDS_IsValidSlotStart(slot_addr) == 0U)
    {
        return 0U;
    }

    msp = *(uint32_t *)slot_addr;
    reset_vector = (*(uint32_t *)(slot_addr + 4U)) & 0xFFFFFFFEU;

    if((msp & 0x2FFE0000U) != 0x20000000U)
    {
        return 0U;
    }

    if((reset_vector < slot_addr) || (reset_vector >= (slot_addr + APP_SLOT_SIZE)))
    {
        return 0U;
    }

    return 1U;
}

static HAL_StatusTypeDef UDS_EraseSlot(uint32_t slot_addr)
{
    FLASH_EraseInitTypeDef erase_init;
    uint32_t page_error = 0U;
    HAL_StatusTypeDef status;
    uint32_t page_addr;

    if(UDS_IsValidSlotStart(slot_addr) == 0U)
    {
        return HAL_ERROR;
    }

    if(HAL_FLASH_Unlock() != HAL_OK)
    {
        return HAL_ERROR;
    }

    erase_init.TypeErase = FLASH_TYPEERASE_PAGES;
    erase_init.Banks = FLASH_BANK_1;
    erase_init.NbPages = 1U;

    status = HAL_OK;
    for(page_addr = slot_addr; page_addr < (slot_addr + APP_SLOT_SIZE); page_addr += BOOT_FLASH_PAGE_SIZE)
    {
        HAL_IWDG_Refresh(&hiwdg);
        erase_init.PageAddress = page_addr;
        status = HAL_FLASHEx_Erase(&erase_init, &page_error);
        if(status != HAL_OK)
        {
            break;
        }
    }

    HAL_FLASH_Lock();

    return status;
}

static HAL_StatusTypeDef UDS_WriteFlash(uint32_t address, const uint8_t *data, uint16_t length)
{
    HAL_StatusTypeDef status = HAL_OK;
    uint16_t offset;

    if(((address & 1U) != 0U) || ((length & 1U) != 0U) || (data == 0) || (length == 0U))
    {
        return HAL_ERROR;
    }

    if(HAL_FLASH_Unlock() != HAL_OK)
    {
        return HAL_ERROR;
    }

    for(offset = 0U; offset < length; offset += 2U)
    {
        uint16_t halfword = (uint16_t)data[offset] | ((uint16_t)data[offset + 1U] << 8);

        HAL_IWDG_Refresh(&hiwdg);
        status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, address + offset, halfword);
        if(status != HAL_OK)
        {
            break;
        }
    }

    HAL_FLASH_Lock();

    return status;
}

static uint32_t UDS_CalculateSlotCrc(uint32_t address, uint32_t size)
{
    return HAL_CRC_Calculate(&hcrc, (uint32_t *)address, size / 4U);
}

static uint16_t UDS_GetSlotIndex(uint32_t slot_addr)
{
    return (slot_addr == APP_SLOT_A_ADDR) ? 0U : 1U;
}

static uint8_t UDS_UpdatePendingMetadata(uint32_t slot_addr, uint32_t firmware_size, uint32_t crc_value)
{
    Metadata_t metadata;
    uint16_t candidate_slot = UDS_GetSlotIndex(slot_addr);

    if(Metadata_Read(&metadata) == 0U)
    {
        metadata.magic_word = METADATA_MAGIC_WORD;
        metadata.active_slot = (candidate_slot == 0U) ? 1U : 0U;
        metadata.firmware_size = 0U;
        metadata.update_state = STATE_IDLE;
        metadata.crc_value = 0U;
        metadata.sequence = 0U;
        metadata.record_crc = 0U;
    }

    metadata.firmware_size = firmware_size;
    metadata.update_state = STATE_PENDING;
    metadata.crc_value = crc_value;
    metadata.candidate_slot = candidate_slot;
    metadata.boot_attempts = 0U;
    metadata.max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
    metadata.reserved = 0U;

    return Update_Metadata(&metadata);
}

static uint8_t UDS_ResetInactiveUpdateState(uint32_t slot_addr)
{
    Metadata_t metadata;
    uint16_t inactive_slot = UDS_GetSlotIndex(slot_addr);

    if(Metadata_Read(&metadata) == 0U)
    {
        metadata.magic_word = METADATA_MAGIC_WORD;
        metadata.active_slot = (inactive_slot == 0U) ? 1U : 0U;
        metadata.firmware_size = 0U;
        metadata.update_state = STATE_IDLE;
        metadata.crc_value = 0U;
        metadata.candidate_slot = metadata.active_slot;
        metadata.boot_attempts = 0U;
        metadata.max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
        metadata.reserved = 0U;
        metadata.sequence = 0U;
        metadata.record_crc = 0U;
        return Update_Metadata(&metadata);
    }

    if((metadata.update_state == STATE_PENDING) || (metadata.update_state == STATE_TESTRUN))
    {
        if(metadata.candidate_slot == inactive_slot)
        {
            metadata.update_state = STATE_IDLE;
            metadata.candidate_slot = metadata.active_slot;
            metadata.firmware_size = 0U;
            metadata.crc_value = 0U;
            metadata.boot_attempts = 0U;
            metadata.max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
            metadata.reserved = 0U;
            return Update_Metadata(&metadata);
        }
    }

    return 1U;
}

static void UDS_ResetDownloadState(void)
{
    download_active = 0U;
    download_base_addr = 0U;
    download_next_addr = 0U;
    download_expected_size = 0U;
    download_received_size = 0U;
    download_expected_block = 1U;
}

static void UDS_Service_DiagnosticSessionControl(const UDS_Request_t *request, UDS_Response_t *response)
{
    uint8_t session;

    if(request->payload_len != 1U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
        return;
    }

    session = request->payload[0] & 0x7FU;
    switch(session)
    {
    case UDS_SESSION_DEFAULT:
    case UDS_SESSION_PROGRAMMING:
    case UDS_SESSION_EXTENDED:
        current_session = (UDS_Session_t)session;
        if(current_session != UDS_SESSION_PROGRAMMING)
        {
            security_unlocked = 0U;
            seed_issued = 0U;
            UDS_ResetDownloadState();
        }
        UDS_Response_Positive(response, request->sid);
        response->data[1] = session;
        response->len = 2U;
        break;

    default:
        UDS_Response_Negative(response, request->sid, UDS_NRC_SUBFUNCTION_NOT_SUPPORTED);
        break;
    }
}

static void UDS_Service_EcuReset(const UDS_Request_t *request, UDS_Response_t *response)
{
    uint8_t reset_type;

    if(request->payload_len != 1U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
        return;
    }

    reset_type = request->payload[0] & 0x7FU;
    switch(reset_type)
    {
    case UDS_RESET_HARD:
    case UDS_RESET_SOFT:
        UDS_Response_Positive(response, request->sid);
        response->data[1] = reset_type;
        response->len = 2U;
        reset_pending = 1U;
        break;

    default:
        UDS_Response_Negative(response, request->sid, UDS_NRC_SUBFUNCTION_NOT_SUPPORTED);
        break;
    }
}

static void UDS_Service_SecurityAccess(const UDS_Request_t *request, UDS_Response_t *response)
{
    uint8_t access_type;
    uint32_t key;

    if(request->payload_len < 1U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
        return;
    }

    if(current_session != UDS_SESSION_PROGRAMMING)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_CONDITIONS_NOT_CORRECT);
        return;
    }

    access_type = request->payload[0] & 0x7FU;
    switch(access_type)
    {
    case UDS_SECURITY_REQUEST_SEED:
        if(request->payload_len != 1U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
            return;
        }

        current_seed = UDS_SECURITY_SEED_VALUE;
        seed_issued = 1U;
        security_unlocked = 0U;

        UDS_Response_Positive(response, request->sid);
        response->data[1] = UDS_SECURITY_REQUEST_SEED;
        response->data[2] = (uint8_t)(current_seed >> 24);
        response->data[3] = (uint8_t)(current_seed >> 16);
        response->data[4] = (uint8_t)(current_seed >> 8);
        response->data[5] = (uint8_t)current_seed;
        response->len = 6U;
        break;

    case UDS_SECURITY_SEND_KEY:
        if(request->payload_len != 5U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
            return;
        }

        if(seed_issued == 0U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_SEQUENCE_ERROR);
            return;
        }

        key = UDS_ReadU32BE(&request->payload[1]);
        if(key != UDS_Security_CalculateKey(current_seed))
        {
            security_unlocked = 0U;
            UDS_Response_Negative(response, request->sid, UDS_NRC_INVALID_KEY);
            return;
        }

        security_unlocked = 1U;
        seed_issued = 0U;
        UDS_Response_Positive(response, request->sid);
        response->data[1] = UDS_SECURITY_SEND_KEY;
        response->len = 2U;
        break;

    default:
        UDS_Response_Negative(response, request->sid, UDS_NRC_SUBFUNCTION_NOT_SUPPORTED);
        break;
    }
}

static void UDS_Service_RequestDownload(const UDS_Request_t *request, UDS_Response_t *response)
{
    uint8_t data_format;
    uint8_t address_length_format;
    uint32_t requested_addr;
    uint32_t requested_size;
    uint32_t inactive_slot;

    if(request->payload_len != 10U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
        return;
    }

    if(current_session != UDS_SESSION_PROGRAMMING)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_CONDITIONS_NOT_CORRECT);
        return;
    }

    if(security_unlocked == 0U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_SECURITY_ACCESS_DENIED);
        return;
    }

    data_format = request->payload[0];
    address_length_format = request->payload[1];
    requested_addr = UDS_ReadU32BE(&request->payload[2]);
    requested_size = UDS_ReadU32BE(&request->payload[6]);
    inactive_slot = UDS_GetInactiveSlotAddr();

    if(requested_addr == 0U)
    {
        requested_addr = inactive_slot;
    }

    if((data_format != UDS_DOWNLOAD_FORMAT_RAW) ||
       (address_length_format != UDS_DOWNLOAD_ALFI_44) ||
       (requested_addr != inactive_slot) ||
       ((requested_size & 3U) != 0U) ||
       (UDS_IsRangeInsideSlot(requested_addr, requested_size, inactive_slot) == 0U))
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_OUT_OF_RANGE);
        return;
    }

    download_active = 1U;
    download_base_addr = requested_addr;
    download_next_addr = requested_addr;
    download_expected_size = requested_size;
    download_received_size = 0U;
    download_expected_block = 1U;

    UDS_Response_Positive(response, request->sid);
    response->data[1] = 0x20U;
    response->data[2] = 0x00U;
    response->data[3] = (uint8_t)UDS_TRANSFER_BLOCK_MAX;
    response->len = 4U;
}

static void UDS_Service_TransferData(const UDS_Request_t *request, UDS_Response_t *response)
{
    uint8_t block_sequence;
    uint16_t data_len;

    if(request->payload_len < 2U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
        return;
    }

    if(download_active == 0U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_SEQUENCE_ERROR);
        return;
    }

    block_sequence = request->payload[0];
    data_len = request->payload_len - 1U;

    if(block_sequence != download_expected_block)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_WRONG_BLOCK_SEQUENCE);
        return;
    }

    if(((data_len & 1U) != 0U) ||
       ((download_received_size + data_len) > download_expected_size))
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_TRANSFER_DATA_SUSPENDED);
        return;
    }

    if(UDS_WriteFlash(download_next_addr, &request->payload[1], data_len) != HAL_OK)
    {
        UDS_ResetDownloadState();
        UDS_Response_Negative(response, request->sid, UDS_NRC_GENERAL_PROGRAMMING_FAIL);
        return;
    }

    download_next_addr += data_len;
    download_received_size += data_len;
    download_expected_block++;

    UDS_Response_Positive(response, request->sid);
    response->data[1] = block_sequence;
    response->len = 2U;
}

static void UDS_Service_RequestTransferExit(const UDS_Request_t *request, UDS_Response_t *response)
{
    uint32_t requested_size;
    uint32_t expected_crc;
    uint32_t calculated_crc;

    if(request->payload_len != 8U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
        return;
    }

    if(download_active == 0U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_SEQUENCE_ERROR);
        return;
    }

    requested_size = UDS_ReadU32BE(&request->payload[0]);
    expected_crc = UDS_ReadU32BE(&request->payload[4]);

    if((requested_size != download_expected_size) || (download_received_size != download_expected_size))
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_SEQUENCE_ERROR);
        return;
    }

    HAL_IWDG_Refresh(&hiwdg);
    calculated_crc = UDS_CalculateSlotCrc(download_base_addr, download_expected_size);
    if(calculated_crc != expected_crc)
    {
        UDS_ResetDownloadState();
        UDS_Response_Negative(response, request->sid, UDS_NRC_GENERAL_PROGRAMMING_FAIL);
        return;
    }

    if(UDS_IsImageLinkedForSlot(download_base_addr) == 0U)
    {
        UDS_ResetDownloadState();
        UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_OUT_OF_RANGE);
        return;
    }

    HAL_IWDG_Refresh(&hiwdg);
    if(UDS_UpdatePendingMetadata(download_base_addr, download_expected_size, calculated_crc) == 0U)
    {
        UDS_ResetDownloadState();
        UDS_Response_Negative(response, request->sid, UDS_NRC_GENERAL_PROGRAMMING_FAIL);
        return;
    }

    UDS_ResetDownloadState();
    UDS_Response_Positive(response, request->sid);
    response->data[1] = (uint8_t)(calculated_crc >> 24);
    response->data[2] = (uint8_t)(calculated_crc >> 16);
    response->data[3] = (uint8_t)(calculated_crc >> 8);
    response->data[4] = (uint8_t)calculated_crc;
    response->len = 5U;
}

static void UDS_Service_RoutineControl(const UDS_Request_t *request, UDS_Response_t *response)
{
    uint8_t routine_type;
    uint16_t routine_id;
    uint32_t inactive_slot;
    uint32_t requested_size;
    uint32_t expected_crc;
    uint32_t calculated_crc;

    if(request->payload_len < 3U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
        return;
    }

    if(current_session != UDS_SESSION_PROGRAMMING)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_CONDITIONS_NOT_CORRECT);
        return;
    }

    if(security_unlocked == 0U)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_SECURITY_ACCESS_DENIED);
        return;
    }

    routine_type = request->payload[0] & 0x7FU;
    routine_id = UDS_ReadU16BE(&request->payload[1]);

    if(routine_type != UDS_ROUTINE_START)
    {
        UDS_Response_Negative(response, request->sid, UDS_NRC_SUBFUNCTION_NOT_SUPPORTED);
        return;
    }

    switch(routine_id)
    {
    case UDS_ROUTINE_BOOT_INFO:
    {
        Metadata_t metadata;
        uint8_t metadata_valid;

        if(request->payload_len != 3U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
            return;
        }

        metadata_valid = Metadata_Read(&metadata);
        if(metadata_valid == 0U)
        {
            metadata.magic_word = METADATA_MAGIC_WORD;
            metadata.firmware_size = 0U;
            metadata.update_state = STATE_IDLE;
            metadata.active_slot = 0U;
            metadata.crc_value = 0U;
            metadata.candidate_slot = 0U;
            metadata.boot_attempts = 0U;
            metadata.max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
            metadata.reserved = 0U;
            metadata.sequence = 0U;
            metadata.record_crc = 0U;
        }

        inactive_slot = (metadata.active_slot == 1U) ? APP_SLOT_A_ADDR : APP_SLOT_B_ADDR;

        UDS_Response_Positive(response, request->sid);
        response->data[1] = UDS_ROUTINE_START;
        response->data[2] = (uint8_t)(routine_id >> 8);
        response->data[3] = (uint8_t)routine_id;
        response->data[4] = metadata_valid;
        response->data[5] = (uint8_t)metadata.update_state;
        response->data[6] = (uint8_t)metadata.active_slot;
        response->data[7] = (uint8_t)metadata.candidate_slot;
        response->data[8] = (uint8_t)metadata.boot_attempts;
        response->data[9] = (uint8_t)metadata.max_boot_attempts;
        UDS_WriteU32BE(&response->data[10], metadata.firmware_size);
        UDS_WriteU32BE(&response->data[14], metadata.crc_value);
        UDS_WriteU32BE(&response->data[18], inactive_slot);
        UDS_WriteU32BE(&response->data[22], metadata.sequence);
        response->len = 26U;
        break;
    }

    case UDS_ROUTINE_ERASE_INACTIVE_SLOT:
        if(request->payload_len != 3U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
            return;
        }

        UDS_ResetDownloadState();
        inactive_slot = UDS_GetInactiveSlotAddr();
        if(UDS_ResetInactiveUpdateState(inactive_slot) == 0U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_GENERAL_PROGRAMMING_FAIL);
            return;
        }

        HAL_Delay(500U);
        if(UDS_EraseSlot(inactive_slot) != HAL_OK)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_GENERAL_PROGRAMMING_FAIL);
            return;
        }

        UDS_Response_Positive(response, request->sid);
        response->data[1] = UDS_ROUTINE_START;
        response->data[2] = (uint8_t)(routine_id >> 8);
        response->data[3] = (uint8_t)routine_id;
        response->len = 4U;
        break;

    case UDS_ROUTINE_VERIFY_INACTIVE_CRC:
        if(request->payload_len != 11U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_INCORRECT_MESSAGE_LENGTH);
            return;
        }

        inactive_slot = UDS_GetInactiveSlotAddr();
        requested_size = UDS_ReadU32BE(&request->payload[3]);
        expected_crc = UDS_ReadU32BE(&request->payload[7]);

        if(((requested_size & 3U) != 0U) ||
           (UDS_IsRangeInsideSlot(inactive_slot, requested_size, inactive_slot) == 0U))
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_OUT_OF_RANGE);
            return;
        }

        HAL_IWDG_Refresh(&hiwdg);
        calculated_crc = UDS_CalculateSlotCrc(inactive_slot, requested_size);
        if(calculated_crc != expected_crc)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_GENERAL_PROGRAMMING_FAIL);
            return;
        }

        if(UDS_IsImageLinkedForSlot(inactive_slot) == 0U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_OUT_OF_RANGE);
            return;
        }

        HAL_IWDG_Refresh(&hiwdg);
        if(UDS_UpdatePendingMetadata(inactive_slot, requested_size, calculated_crc) == 0U)
        {
            UDS_Response_Negative(response, request->sid, UDS_NRC_GENERAL_PROGRAMMING_FAIL);
            return;
        }

        UDS_ResetDownloadState();
        UDS_Response_Positive(response, request->sid);
        response->data[1] = UDS_ROUTINE_START;
        response->data[2] = (uint8_t)(routine_id >> 8);
        response->data[3] = (uint8_t)routine_id;
        response->data[4] = (uint8_t)(calculated_crc >> 24);
        response->data[5] = (uint8_t)(calculated_crc >> 16);
        response->data[6] = (uint8_t)(calculated_crc >> 8);
        response->data[7] = (uint8_t)calculated_crc;
        response->len = 8U;
        break;

    default:
        UDS_Response_Negative(response, request->sid, UDS_NRC_REQUEST_OUT_OF_RANGE);
        break;
    }
}

void UDS_Service_Init(void)
{
    current_session = UDS_SESSION_DEFAULT;
    reset_pending = 0U;
    security_unlocked = 0U;
    seed_issued = 0U;
    current_seed = 0U;
    UDS_ResetDownloadState();
}

void UDS_Service_Dispatch(const UDS_Request_t *request, UDS_Response_t *response)
{
    response->len = 0U;

    switch(request->sid)
    {
    case UDS_SID_DIAGNOSTIC_SESSION_CONTROL:
        UDS_Service_DiagnosticSessionControl(request, response);
        break;

    case UDS_SID_ECU_RESET:
        UDS_Service_EcuReset(request, response);
        break;

    case UDS_SID_SECURITY_ACCESS:
        UDS_Service_SecurityAccess(request, response);
        break;

    case UDS_SID_REQUEST_DOWNLOAD:
        UDS_Service_RequestDownload(request, response);
        break;

    case UDS_SID_TRANSFER_DATA:
        UDS_Service_TransferData(request, response);
        break;

    case UDS_SID_REQUEST_TRANSFER_EXIT:
        UDS_Service_RequestTransferExit(request, response);
        break;

    case UDS_SID_ROUTINE_CONTROL:
        UDS_Service_RoutineControl(request, response);
        break;

    default:
        UDS_Response_Negative(response, request->sid, UDS_NRC_SERVICE_NOT_SUPPORTED);
        break;
    }
}

uint8_t UDS_Service_IsResetPending(void)
{
    return reset_pending;
}

uint8_t UDS_Service_ShouldStayInBootloader(void)
{
    return (current_session == UDS_SESSION_PROGRAMMING) ? 1U : 0U;
}

UDS_Session_t UDS_Service_GetSession(void)
{
    return current_session;
}
