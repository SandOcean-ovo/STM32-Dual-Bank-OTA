#ifndef __BOOT_CONFIG_H
#define __BOOT_CONFIG_H

#include <stdint.h>
#include "../../../common/boot_shared.h"

#define BOOT_ENABLE_UART_TRANSPORT 1U
#define BOOT_ENABLE_CAN_TRANSPORT  1U

#define BOOT_CAN_REQUEST_STD_ID    0x7E0U
#define BOOT_CAN_RESPONSE_STD_ID   0x7E8U

#endif
