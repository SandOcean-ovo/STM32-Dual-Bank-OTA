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
#include "iwdg.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include "boot_config.h"
#include "metadata.h"
#include "transport_can.h"
#include "transport_uart.h"
#include "uds_server.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
typedef void(* Jump)(void);
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define BOOTLOADER_UDS_WINDOW_MS 1000U
#define APP_SLOT_ADDR(slot) (((slot) == 0U) ? APP_SLOT_A_ADDR : APP_SLOT_B_ADDR)
#define APP_SLOT_OTHER(slot) (((slot) == 0U) ? 1U : 0U)
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

void JumpToApp(uint32_t slot_addr)
{
    /* 第一步：防爆处理 */
    __disable_irq(); // 关闭全局中断
    HAL_UART_DeInit(&huart1);
    HAL_CAN_Stop(&hcan);
    HAL_CAN_DeInit(&hcan);
    for(int i = 0; i < 8; i++) // STM32 最多支持 240 个外部中断，分 8 个寄存器
    {
        NVIC->ICER[i] = 0xFFFFFFFF; // 禁用所有中断
        NVIC->ICPR[i] = 0xFFFFFFFF; // 清除所有挂起的中断
    }

    SysTick->CTRL &= ~(1UL); // 关闭SysTick的使能
    SysTick->VAL = 0;
    HAL_RCC_DeInit();
    HAL_IWDG_Refresh(&hiwdg);

    /* 第二步：设置MSP */
    uint32_t msp = *(uint32_t *)(slot_addr); 
    if ((msp & 0x2FFE0000) != 0x20000000) return; // 选择这个掩码的原因是STM32最大RAM通常不超过1MB，这句等价于app_sp >= 0x20000000 && app_sp <= 0x200FFFFF
    __set_MSP(msp); // 设置MSP值为我们的APP地址
    SCB->VTOR = slot_addr;
    __DSB();
    __ISB(); // 内存屏障
 
    /* 第三步：跳转 */
    Jump pc = (Jump)*(uint32_t *)(slot_addr + 4);
    pc();
}

uint32_t CRC_Calculate(uint32_t start_addr, uint32_t buffer_length)
{
    uint32_t word_length = buffer_length / 4;

    return HAL_CRC_Calculate(&hcrc, (uint32_t *)start_addr, word_length);
}

uint8_t Boot_IsImageLinkedForSlot(uint32_t slot_addr)
{
    uint32_t msp = *(uint32_t *)slot_addr;
    uint32_t reset_vector = (*(uint32_t *)(slot_addr + 4U)) & 0xFFFFFFFEU;

    if((slot_addr != APP_SLOT_A_ADDR) && (slot_addr != APP_SLOT_B_ADDR))
    {
        return 0U;
    }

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

void Boot_MetadataSettleDelay(void)
{
    HAL_IWDG_Refresh(&hiwdg);
    HAL_Delay(BOOT_METADATA_SETTLE_MS);
    HAL_IWDG_Refresh(&hiwdg);
}

uint8_t Boot_UpdateMetadataChecked(Metadata_t *metadata, uint16_t expected_state, uint16_t expected_candidate_slot)
{
    Metadata_t verify_metadata;

    if(Update_Metadata(metadata) == 0U)
    {
        return 0U;
    }

    Boot_MetadataSettleDelay();

    if(Metadata_Read(&verify_metadata) == 0U)
    {
        return 0U;
    }

    if((verify_metadata.update_state != expected_state) ||
       (verify_metadata.candidate_slot != expected_candidate_slot))
    {
        return 0U;
    }

    *metadata = verify_metadata;
    return 1U;
}

void UART_Printf(const char *format, ...)
{
    char tx_buffer[128]; // 定义发送缓冲区，可根据实际需求调整大小
    va_list args;
    
    va_start(args, format);
    int len = vsnprintf(tx_buffer, sizeof(tx_buffer), format, args);
    va_end(args);
    
    if(len > 0)
    {
        HAL_UART_Transmit(&huart1, (uint8_t*)tx_buffer, len, HAL_MAX_DELAY);
    }
}

void Bootloader_RunUdsWindow(uint32_t timeout_ms)
{
    uint32_t start_time = HAL_GetTick();
    const transport_ops_t *uart_transport = 0;
    const transport_ops_t *can_transport = 0;

#if (BOOT_ENABLE_UART_TRANSPORT != 0U)
    UDS_Server_InitUart(&huart1);
    uart_transport = Transport_UART_GetOps();
#else
    UDS_Server_Init(0);
#endif

#if (BOOT_ENABLE_CAN_TRANSPORT != 0U)
    if(Transport_CAN_Init(&hcan) == HAL_OK)
    {
        can_transport = Transport_CAN_GetOps();
    }
#endif

    while(((HAL_GetTick() - start_time) < timeout_ms) || (UDS_Server_ShouldStayInBootloader() != 0U))
    {
#if (BOOT_ENABLE_UART_TRANSPORT != 0U)
        (void)UDS_Server_PollTransport(uart_transport);
#endif
#if (BOOT_ENABLE_CAN_TRANSPORT != 0U)
        (void)UDS_Server_PollTransport(can_transport);
#endif
        HAL_IWDG_Refresh(&hiwdg);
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
  MX_USART1_UART_Init();
  MX_CRC_Init();
  MX_IWDG_Init();
  MX_CAN_Init();
  /* USER CODE BEGIN 2 */
  // JumpToApp();
  Bootloader_RunUdsWindow(BOOTLOADER_UDS_WINDOW_MS);
  /* 读取元数据 */
  Metadata_t metadata;
  if(Metadata_Read(&metadata) == 0U)
  {
    metadata.magic_word = MAGIC_WORD;
    metadata.active_slot = 0;
    metadata.update_state = STATE_IDLE;
    metadata.firmware_size = 0;
    metadata.crc_value = 0;
    metadata.candidate_slot = 0;
    metadata.boot_attempts = 0;
    metadata.max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
    metadata.reserved = 0;
    metadata.sequence = 0;
    metadata.record_crc = 0;
    Update_Metadata(&metadata);
  }

  uint32_t jump_target = APP_SLOT_A_ADDR;
  uint16_t slot;
  uint32_t slot_addr;

  HAL_IWDG_Refresh(&hiwdg);

  switch (metadata.update_state)
  {
  case STATE_IDLE:
  case STATE_CONFIRMED:
    if(metadata.active_slot == 0)
        jump_target = APP_SLOT_A_ADDR;
    else
        jump_target = APP_SLOT_B_ADDR;
    break;

  case STATE_PENDING:

    slot = metadata.candidate_slot;
    slot_addr = APP_SLOT_ADDR(slot);
    if((Boot_IsImageLinkedForSlot(slot_addr) != 0U) &&
       (CRC_Calculate(slot_addr, metadata.firmware_size) == metadata.crc_value))
    {
        /* 留给APP确认，这里改成试运行 */
        metadata.update_state = STATE_TESTRUN;
        metadata.boot_attempts = 1U;
        if(Boot_UpdateMetadataChecked(&metadata, STATE_TESTRUN, slot) != 0U)
        {
            jump_target = slot_addr;
        }
        else
        {
            jump_target = APP_SLOT_ADDR(metadata.active_slot);
        }
    }
    else
    {
        metadata.update_state = STATE_IDLE;
        (void)Boot_UpdateMetadataChecked(&metadata, STATE_IDLE, metadata.candidate_slot);
        jump_target = APP_SLOT_ADDR(metadata.active_slot);
    }

    break;

  case STATE_TESTRUN:
    /* 程序自检失败，回滚 */
    slot = metadata.candidate_slot;
    slot_addr = APP_SLOT_ADDR(slot);
    if(Boot_IsImageLinkedForSlot(slot_addr) == 0U)
    {
        metadata.candidate_slot = metadata.active_slot;
        metadata.update_state = STATE_IDLE;
        metadata.firmware_size = 0U;
        metadata.crc_value = 0U;
        metadata.boot_attempts = 0U;
        (void)Boot_UpdateMetadataChecked(&metadata, STATE_IDLE, metadata.candidate_slot);
        jump_target = APP_SLOT_ADDR(metadata.active_slot);
    }
    else if(metadata.boot_attempts < metadata.max_boot_attempts)
    {
        metadata.boot_attempts += 1U;
        if(Boot_UpdateMetadataChecked(&metadata, STATE_TESTRUN, slot) != 0U)
        {
            jump_target = slot_addr;
        }
        else
        {
            jump_target = APP_SLOT_ADDR(metadata.active_slot);
        }
    }
    else
    {
        metadata.candidate_slot = metadata.active_slot;
        metadata.update_state = STATE_IDLE;
        metadata.firmware_size = 0U;
        metadata.crc_value = 0U;
        metadata.boot_attempts = 0U;
        (void)Boot_UpdateMetadataChecked(&metadata, STATE_IDLE, metadata.candidate_slot);
        jump_target = APP_SLOT_ADDR(metadata.active_slot);
    }

    break;
  
  default:
    break;
  }


  {
    char buf[32];
    uint8_t i;
    uint32_t v = jump_target;
    buf[0] = 'B'; buf[1] = 'L'; buf[2] = '_'; buf[3] = 'J'; buf[4] = '=';
    for(i = 0U; i < 8U; i += 1U)
    {
        uint8_t nib = (uint8_t)((v >> (28 - i * 4)) & 0xFU);
        buf[5 + i] = (char)((nib < 10U) ? ('0' + nib) : ('A' + nib - 10U));
    }
    buf[13] = ' ';
    buf[14] = 's';
    buf[15] = (char)('0' + (uint8_t)(metadata.update_state & 0x0FU));
    buf[16] = ' ';
    buf[17] = 'c';
    buf[18] = (char)('0' + (uint8_t)(metadata.candidate_slot & 0x0FU));
    buf[19] = ' ';
    buf[20] = 'a';
    buf[21] = (char)('0' + (uint8_t)(metadata.boot_attempts & 0x0FU));
    buf[22] = '\r';
    buf[23] = '\n';
    HAL_UART_Transmit(&huart1, (uint8_t *)buf, 24U, HAL_MAX_DELAY);
  }
  HAL_Delay(20);

  JumpToApp(jump_target);
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */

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
  /* User can add his own implementation to report the HAL error return state */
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
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
