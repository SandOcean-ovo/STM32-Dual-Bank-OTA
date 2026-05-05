#ifndef __UDS_PROTOCOL_H
#define __UDS_PROTOCOL_H

#include <stdint.h>

#define UDS_MAX_REQUEST_LEN       64U
#define UDS_MAX_RESPONSE_LEN      64U
#define UDS_POSITIVE_RESPONSE_ADD 0x40U

typedef enum
{
    UDS_SID_DIAGNOSTIC_SESSION_CONTROL = 0x10U,
    UDS_SID_ECU_RESET                  = 0x11U,
    UDS_SID_SECURITY_ACCESS            = 0x27U,
    UDS_SID_REQUEST_DOWNLOAD           = 0x34U,
    UDS_SID_TRANSFER_DATA              = 0x36U,
    UDS_SID_REQUEST_TRANSFER_EXIT      = 0x37U,
    UDS_SID_ROUTINE_CONTROL            = 0x31U,
    UDS_SID_NEGATIVE_RESPONSE          = 0x7FU
} UDS_ServiceId_t;

typedef enum
{
    UDS_NRC_SERVICE_NOT_SUPPORTED     = 0x11U,
    UDS_NRC_SUBFUNCTION_NOT_SUPPORTED = 0x12U,
    UDS_NRC_INCORRECT_MESSAGE_LENGTH  = 0x13U,
    UDS_NRC_CONDITIONS_NOT_CORRECT    = 0x22U,
    UDS_NRC_REQUEST_SEQUENCE_ERROR    = 0x24U,
    UDS_NRC_REQUEST_OUT_OF_RANGE      = 0x31U,
    UDS_NRC_SECURITY_ACCESS_DENIED    = 0x33U,
    UDS_NRC_INVALID_KEY               = 0x35U,
    UDS_NRC_TRANSFER_DATA_SUSPENDED   = 0x71U,
    UDS_NRC_GENERAL_PROGRAMMING_FAIL  = 0x72U,
    UDS_NRC_WRONG_BLOCK_SEQUENCE      = 0x73U
} UDS_NegativeResponseCode_t;

typedef enum
{
    UDS_SESSION_DEFAULT     = 0x01U,
    UDS_SESSION_PROGRAMMING = 0x02U,
    UDS_SESSION_EXTENDED    = 0x03U
} UDS_Session_t;

typedef enum
{
    UDS_RESET_HARD = 0x01U,
    UDS_RESET_SOFT = 0x03U
} UDS_ResetType_t;

typedef enum
{
    UDS_SECURITY_REQUEST_SEED = 0x01U,
    UDS_SECURITY_SEND_KEY     = 0x02U
} UDS_SecurityAccessType_t;

typedef enum
{
    UDS_ROUTINE_START = 0x01U
} UDS_RoutineControlType_t;

#define UDS_ROUTINE_ERASE_INACTIVE_SLOT 0xFF00U
#define UDS_ROUTINE_VERIFY_INACTIVE_CRC 0xFF01U
#define UDS_ROUTINE_BOOT_INFO           0xFF02U

typedef struct
{
    uint8_t sid;
    const uint8_t *payload;
    uint16_t payload_len;
} UDS_Request_t;

typedef struct
{
    uint8_t data[UDS_MAX_RESPONSE_LEN];
    uint16_t len;
} UDS_Response_t;

#endif
