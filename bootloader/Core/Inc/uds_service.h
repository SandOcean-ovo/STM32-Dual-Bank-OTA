#ifndef __UDS_SERVICE_H
#define __UDS_SERVICE_H

#include <stdint.h>
#include "uds_protocol.h"

void UDS_Service_Init(void);
void UDS_Service_Dispatch(const UDS_Request_t *request, UDS_Response_t *response);
uint8_t UDS_Service_IsResetPending(void);
uint8_t UDS_Service_ShouldStayInBootloader(void);
UDS_Session_t UDS_Service_GetSession(void);

#endif
