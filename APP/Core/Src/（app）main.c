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
#include "dma.h"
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
#define APP_A 0x08004000
#define APP_B 0x08011800
#define DMA_RX_BUFFER_SIZE 1024
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
volatile uint8_t rx_buffer[1024];
volatile uint16_t rx_index = 0;   // 当前接收到的字节数索引
volatile uint8_t rx_ready = 0;    // 接收完成的标志位
volatile uint8_t crc_ready = 0;

#ifdef SLOT_A_BUILD
uint32_t target_slot_addr = APP_B;
uint32_t slot_addr = APP_B;
static uint32_t blink_time = 100;
#elif defined SLOT_B_BUILD
uint32_t target_slot_addr = APP_A;
uint32_t slot_addr = APP_A;
static uint32_t blink_time = 1000;

#endif
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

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

void Write_Flash_1KB(uint32_t target_address, uint8_t *data_buf)
{
    FLASH_EraseInitTypeDef erase_init;
    uint32_t page_error = 0;
    HAL_StatusTypeDef status;
    if(HAL_FLASH_Unlock() == HAL_OK)
    {
        erase_init.TypeErase = FLASH_TYPEERASE_PAGES;
        erase_init.Banks = FLASH_BANK_1;
        erase_init.PageAddress = target_address;
        erase_init.NbPages = 1;

        status = HAL_FLASHEx_Erase(&erase_init, &page_error);

        if(status == HAL_OK)
        {
            for(uint32_t i = 0; i < 1024; i += 2)
            {
                uint16_t data = data_buf[i] | (data_buf[i + 1] << 8);
                if(HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, target_address + i, data) != HAL_OK) break; 
            }
        }

        HAL_FLASH_Lock();
    }
}

/**
  * @brief  计算指定 Flash 地址范围的数据 CRC32 值
  * @param  start_addr: Flash 起始地址 (必须 4 字节对齐)
  * @param  BufferLength: 字节长度 (必须是 4 的倍数)
  * @retval 计算得到的 CRC32 值
  */
uint32_t CRC_Calculate(uint32_t start_addr, uint32_t buffer_length)
{
    uint32_t word_length = buffer_length / 4;

    return HAL_CRC_Calculate(&hcrc, (uint32_t *)start_addr, word_length);
}


/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */
#ifdef SLOT_A_BUILD
  SCB->VTOR = APP_A; // 配置中断向量表，虽然最好的地方是SystemInit函数，但是跳转直到这里都不会产生中断，所以没关系
#elif defined SLOT_B_BUILD 
  SCB->VTOR = APP_B;
#endif
	/*
	while(1)
	{
		HAL_GPIO_TogglePin(LED_GPIO_Port, LED_Pin);
		for(volatile int i = 0; i < 10000000; ++i);
	}
	*/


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
  MX_CRC_Init();
  __enable_irq();
  /* USER CODE BEGIN 2 */
  HAL_UARTEx_ReceiveToIdle_DMA(&huart1, rx_buffer, DMA_RX_BUFFER_SIZE);
  __HAL_DMA_DISABLE_IT(huart1.hdmarx, DMA_IT_HT);
#ifdef SLOT_A_BUILD  
  UART_Printf("Now Running on addr:0x%08X", APP_A);
#elif defined SLOT_B_BUILD
  UART_Printf("Now Running on addr:0x%08X", APP_B);
#endif
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  static uint32_t last_time;
  last_time = HAL_GetTick();
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    
    if(rx_ready == 1)
    {
        Write_Flash_1KB(slot_addr, rx_buffer);
        slot_addr += DMA_RX_BUFFER_SIZE;

        // rx_index = 0;
        rx_ready = 0;

        HAL_UARTEx_ReceiveToIdle_DMA(&huart1, rx_buffer, DMA_RX_BUFFER_SIZE);
        __HAL_DMA_DISABLE_IT(huart1.hdmarx, DMA_IT_HT);
    }

    if(crc_ready == 1)
    {
        uint32_t expected_crc = rx_buffer[0] | (rx_buffer[1] << 8) | (rx_buffer[2] << 16) | (rx_buffer[3] << 24);

        uint32_t firmware_size = slot_addr - target_slot_addr;
        uint32_t calculated_crc = CRC_Calculate(target_slot_addr, firmware_size);

        Metadata_t metadata;
        void *addr = (uint8_t *)METADATA_ADDR;
        
        Metadata_t *p_metadata = (Metadata_t *)addr;
        metadata = *p_metadata;

        if(expected_crc == calculated_crc)
        {
            UART_Printf("CRC Check OK! Addr: 0x%08X, Size: %lu bytes\r\n", target_slot_addr, firmware_size);
            metadata.firmware_size = firmware_size;
            metadata.update_state = STATE_PENDING;
            metadata.crc_value = calculated_crc;
            Update_Metadata(&metadata);
			HAL_Delay(100);
            HAL_NVIC_SystemReset();
            
        }
        else
        {
            UART_Printf("CRC Error! Expected: 0x%08X, Calculated: 0x%08X\r\n", expected_crc, calculated_crc);
            // todo 
        }
        crc_ready = 0;

    }

	if(HAL_GetTick() - last_time >= blink_time)
    {
        last_time = HAL_GetTick();
        HAL_GPIO_TogglePin(LED_GPIO_Port, LED_Pin);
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
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_NONE;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_0) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

/**
 * @brief  UART空闲中断回调函数
 * @param  huart: UART handle 串口句柄
 * @param  Size: 接收到的数据长度
 * @note   在HAL_UART_IRQHandler中被调用，用于处理IDLE中断
 * @retval None
 */
void HAL_UARTEx_RxEventCallback(UART_HandleTypeDef *huart, uint16_t Size)
{
    if(huart->Instance == USART1)
    {
        // rx_index += Size;
        if(Size == 1024)
        {
            rx_ready = 1;
        }
        else if (Size == 4)
        {
            crc_ready = 1;
        }
       
    }
}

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
