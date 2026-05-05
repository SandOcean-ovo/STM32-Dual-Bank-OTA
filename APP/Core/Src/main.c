/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "can.h"
#include "crc.h"
#include "dma.h"
#include "iwdg.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include "metadata.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#if defined(SLOT_A_BUILD)
#define CURRENT_SLOT_ADDR APP_SLOT_A_ADDR
#define CURRENT_SLOT_INDEX 0U
#define CURRENT_SLOT_BLINK_TIME 100U
#elif defined(SLOT_B_BUILD)
#define CURRENT_SLOT_ADDR APP_SLOT_B_ADDR
#define CURRENT_SLOT_INDEX 1U
#define CURRENT_SLOT_BLINK_TIME 1000U
#else
#error "Define SLOT_A_BUILD or SLOT_B_BUILD in the APP target."
#endif

#define APP_SELFTEST_CONFIRMED "APP_CONFIRMED\r\n"
#define APP_BOOT_BANNER "APP_BOOT slot=%u\r\n"
#define APP_METADATA_BANNER "APP_META state=%u active=%u candidate=%u attempts=%u/%u seq=%lu\r\n"

#define APP_SELFTEST_REQ_PERIOD_MS 1000U
#define APP_SELFTEST_TIMEOUT_MS    20000U
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
uint32_t blink_time = CURRENT_SLOT_BLINK_TIME;
uint32_t feed_time = 1500U;
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

void UART_Printf(const char *format, ...)
{
    char tx_buffer[128];
    va_list args;
    int len;

    va_start(args, format);
    len = vsnprintf(tx_buffer, sizeof(tx_buffer), format, args);
    va_end(args);

    if(len > 0)
    {
        HAL_UART_Transmit(&huart1, (uint8_t *)tx_buffer, (uint16_t)len, HAL_MAX_DELAY);
    }
}

static HAL_StatusTypeDef App_Can_ConfigAckFilter(void)
{
    CAN_FilterTypeDef filter;

    filter.FilterBank = 0U;
    filter.FilterMode = CAN_FILTERMODE_IDMASK;
    filter.FilterScale = CAN_FILTERSCALE_32BIT;
    filter.FilterIdHigh = (uint16_t)(APP_SELFTEST_ACK_STD_ID << 5);
    filter.FilterIdLow = 0U;
    filter.FilterMaskIdHigh = (uint16_t)(0x7FFU << 5);
    filter.FilterMaskIdLow = 0U;
    filter.FilterFIFOAssignment = CAN_RX_FIFO0;
    filter.FilterActivation = CAN_FILTER_ENABLE;
    filter.SlaveStartFilterBank = 14U;

    return HAL_CAN_ConfigFilter(&hcan, &filter);
}

static HAL_StatusTypeDef App_Can_SendSelftestRequest(void)
{
    CAN_TxHeaderTypeDef tx_header;
    uint8_t tx_data[APP_SELFTEST_FRAME_DLC];
    uint32_t tx_mailbox;
    uint32_t start_tick;

    tx_header.StdId = APP_SELFTEST_REQ_STD_ID;
    tx_header.ExtId = 0U;
    tx_header.IDE = CAN_ID_STD;
    tx_header.RTR = CAN_RTR_DATA;
    tx_header.DLC = APP_SELFTEST_FRAME_DLC;
    tx_header.TransmitGlobalTime = DISABLE;

    tx_data[0] = APP_SELFTEST_TAG0;
    tx_data[1] = APP_SELFTEST_TAG1;
    tx_data[2] = APP_SELFTEST_TAG2;
    tx_data[3] = APP_SELFTEST_REQ_TAG3;
    tx_data[4] = (uint8_t)CURRENT_SLOT_INDEX;

    start_tick = HAL_GetTick();
    while(HAL_CAN_GetTxMailboxesFreeLevel(&hcan) == 0U)
    {
        if((HAL_GetTick() - start_tick) >= 50U)
        {
            return HAL_TIMEOUT;
        }
    }

    return HAL_CAN_AddTxMessage(&hcan, &tx_header, tx_data, &tx_mailbox);
}

static HAL_StatusTypeDef App_Can_SendSelftestStatus(uint8_t status_tag)
{
    CAN_TxHeaderTypeDef tx_header;
    uint8_t tx_data[APP_SELFTEST_FRAME_DLC];
    uint32_t tx_mailbox;
    uint32_t start_tick;

    tx_header.StdId = APP_SELFTEST_REQ_STD_ID;
    tx_header.ExtId = 0U;
    tx_header.IDE = CAN_ID_STD;
    tx_header.RTR = CAN_RTR_DATA;
    tx_header.DLC = APP_SELFTEST_FRAME_DLC;
    tx_header.TransmitGlobalTime = DISABLE;

    tx_data[0] = APP_SELFTEST_TAG0;
    tx_data[1] = APP_SELFTEST_TAG1;
    tx_data[2] = APP_SELFTEST_TAG2;
    tx_data[3] = status_tag;
    tx_data[4] = (uint8_t)CURRENT_SLOT_INDEX;

    start_tick = HAL_GetTick();
    while(HAL_CAN_GetTxMailboxesFreeLevel(&hcan) == 0U)
    {
        if((HAL_GetTick() - start_tick) >= 50U)
        {
            return HAL_TIMEOUT;
        }
    }

    return HAL_CAN_AddTxMessage(&hcan, &tx_header, tx_data, &tx_mailbox);
}

static uint8_t App_Can_PollSelftestAck(void)
{
    CAN_RxHeaderTypeDef rx_header;
    uint8_t rx_data[8];

    if(HAL_CAN_GetRxFifoFillLevel(&hcan, CAN_RX_FIFO0) == 0U)
    {
        return 0U;
    }

    if(HAL_CAN_GetRxMessage(&hcan, CAN_RX_FIFO0, &rx_header, rx_data) != HAL_OK)
    {
        return 0U;
    }

    if((rx_header.IDE != CAN_ID_STD) ||
       (rx_header.RTR != CAN_RTR_DATA) ||
       (rx_header.StdId != APP_SELFTEST_ACK_STD_ID) ||
       (rx_header.DLC < APP_SELFTEST_FRAME_DLC))
    {
        return 0U;
    }

    if((rx_data[0] != APP_SELFTEST_TAG0) ||
       (rx_data[1] != APP_SELFTEST_TAG1) ||
       (rx_data[2] != APP_SELFTEST_TAG2) ||
       (rx_data[3] != APP_SELFTEST_ACK_TAG3) ||
       (rx_data[4] != (uint8_t)CURRENT_SLOT_INDEX))
    {
        return 0U;
    }

    return 1U;
}

static uint8_t App_WaitForSelftestAckOverCan(void)
{
    uint32_t start_tick;
    uint32_t last_request_tick;
    HAL_StatusTypeDef status;

    start_tick = HAL_GetTick();
    last_request_tick = start_tick - APP_SELFTEST_REQ_PERIOD_MS;

    while((HAL_GetTick() - start_tick) < APP_SELFTEST_TIMEOUT_MS)
    {
        HAL_IWDG_Refresh(&hiwdg);

        if((HAL_GetTick() - last_request_tick) >= APP_SELFTEST_REQ_PERIOD_MS)
        {
            last_request_tick = HAL_GetTick();
            status = App_Can_SendSelftestRequest();
            if(status == HAL_OK)
            {
                UART_Printf("APP_SELFTEST_REQ slot=%u\r\n", CURRENT_SLOT_INDEX);
            }
        }

        if(App_Can_PollSelftestAck() != 0U)
        {
            UART_Printf("APP_SELFTEST_ACK slot=%u\r\n", CURRENT_SLOT_INDEX);
            return 1U;
        }
    }

    UART_Printf("APP_SELFTEST_TIMEOUT slot=%u\r\n", CURRENT_SLOT_INDEX);
    return 0U;
}

void App_ConfirmIfSelfTestPassed(void)
{
    Metadata_t metadata;

    if(Metadata_Read(&metadata) == 0U)
    {
        UART_Printf("APP_META invalid\r\n");
        return;
    }

    UART_Printf(APP_METADATA_BANNER,
                metadata.update_state,
                metadata.active_slot,
                metadata.candidate_slot,
                metadata.boot_attempts,
                metadata.max_boot_attempts,
                metadata.sequence);

    if(App_Can_ConfigAckFilter() == HAL_OK)
    {
        if(HAL_CAN_Start(&hcan) == HAL_OK)
        {
            (void)App_Can_SendSelftestStatus(APP_SELFTEST_BOOT_TAG3);
        }
    }

    if((metadata.update_state != STATE_TESTRUN) || (metadata.candidate_slot != CURRENT_SLOT_INDEX))
    {
        return;
    }

    if(App_WaitForSelftestAckOverCan() == 0U)
    {
        UART_Printf("APP_SELFTEST_RESET slot=%u\r\n", CURRENT_SLOT_INDEX);
        HAL_Delay(100U);
        HAL_NVIC_SystemReset();
        while(1)
        {
        }
    }

    metadata.update_state = STATE_CONFIRMED;
    metadata.active_slot = CURRENT_SLOT_INDEX;
    metadata.candidate_slot = CURRENT_SLOT_INDEX;
    metadata.boot_attempts = 0U;
    metadata.max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
    metadata.reserved = 0U;
    metadata.firmware_size = 0U;
    metadata.crc_value = 0U;
    if(Update_Metadata(&metadata) != 0U)
    {
        UART_Printf(APP_SELFTEST_CONFIRMED);
        (void)App_Can_SendSelftestStatus(APP_SELFTEST_DONE_TAG3);
    }
    else
    {
        (void)App_Can_SendSelftestStatus(APP_SELFTEST_FAIL_TAG3);
        HAL_IWDG_Refresh(&hiwdg);
        HAL_Delay(500U);
        HAL_NVIC_SystemReset();
    }
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

    SCB->VTOR = CURRENT_SLOT_ADDR;
    __enable_irq();

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_DMA_Init();
  MX_USART1_UART_Init();
  UART_Printf("DBG1_UART_OK slot=%u\r\n", CURRENT_SLOT_INDEX);
  MX_CRC_Init();
  UART_Printf("DBG2_CRC_OK\r\n");
  MX_IWDG_Init();
  UART_Printf("DBG3_IWDG_OK\r\n");
  MX_CAN_Init();
  UART_Printf("DBG4_CAN_OK\r\n");
  /* USER CODE BEGIN 2 */

  HAL_IWDG_Refresh(&hiwdg);
  UART_Printf(APP_BOOT_BANNER, CURRENT_SLOT_INDEX);
  App_ConfirmIfSelfTestPassed();

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  {
    uint32_t last_blink_time = HAL_GetTick();
    uint32_t last_feed_time = HAL_GetTick();

    while (1)
    {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
        if((HAL_GetTick() - last_blink_time) >= blink_time)
        {
            last_blink_time = HAL_GetTick();
            HAL_GPIO_TogglePin(LED_GPIO_Port, LED_Pin);
        }

        if((HAL_GetTick() - last_feed_time) >= feed_time)
        {
            last_feed_time = HAL_GetTick();
            HAL_IWDG_Refresh(&hiwdg);
        }
    }
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_LSI|RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.LSIState = RCC_LSI_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLMUL = RCC_PLL_MUL9;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  (void)file;
  (void)line;
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
