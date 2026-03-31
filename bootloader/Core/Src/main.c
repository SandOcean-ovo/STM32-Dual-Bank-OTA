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
#include "crc.h"
#include "iwdg.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include "metadata.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
typedef void(* Jump)(void);
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define APP_A 0x08004000
#define APP_B 0x08011800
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
  /* USER CODE BEGIN 2 */
  // JumpToApp();
  /* 读取元数据 */
  Metadata_t metadata;
  void *addr = (uint8_t *)METADATA_ADDR;
  
  Metadata_t *p_metadata = (Metadata_t *)addr;
  metadata = *p_metadata;

  if(metadata.magic_word != MAGIC_WORD)
  {
    metadata.magic_word = MAGIC_WORD;
    metadata.active_slot = 0;
    metadata.update_state = STATE_IDLE;
    Update_Metadata(&metadata);
  }

  uint32_t jump_target = APP_A;
  uint32_t slot;
  uint32_t slot_addr;

  HAL_IWDG_Refresh(&hiwdg);

  switch (metadata.update_state)
  {
  case STATE_IDLE:
  case STATE_CONFIRMED:
    if(metadata.active_slot == 0)
        jump_target = APP_A;
    else
        jump_target = APP_B;
    break;

  case STATE_PENDING:

    if(metadata.active_slot == 0)
    {
        slot = 1;
        slot_addr = APP_B;
    }
    else
    {
        slot = 0;
        slot_addr = APP_A;
    }
    if(CRC_Calculate(slot_addr, metadata.firmware_size) == metadata.crc_value)
    {
        metadata.active_slot = slot;
        /* 留给APP确认，这里改成试运行 */
        metadata.update_state = STATE_TESTRUN;
        Update_Metadata(&metadata);
        jump_target = slot_addr;
    }
    else
    {
        metadata.update_state = STATE_IDLE;
        Update_Metadata(&metadata);
        jump_target = metadata.active_slot == 0? APP_A : APP_B;
    }

    break;

  case STATE_TESTRUN:
    /* 程序自检失败，回滚 */
    if(metadata.active_slot == 0)
    {
        slot = 1;
        slot_addr = APP_B;
    }
    else
    {
        slot = 0;
        slot_addr = APP_A;
    }
    metadata.active_slot = slot;
    metadata.update_state = STATE_IDLE;
    Update_Metadata(&metadata);
    jump_target = slot_addr;

    break;
  
  default:
    break;
  }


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
