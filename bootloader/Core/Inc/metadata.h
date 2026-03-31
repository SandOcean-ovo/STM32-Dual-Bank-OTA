#ifndef __METADATA_H
#define __METADATA_H

#include <stdint.h>

#define MAGIC_WORD 0xDEADBEEF
#define METADATA_ADDR 0x0801F000

typedef enum {
    STATE_IDLE = 0,   // 元数据初始化或回滚完成
    STATE_PENDING,    // 更新数据接收完毕，开始试运行
    STATE_CONFIRMED,  // APP自检成功
    STATE_TESTRUN,    // 更新后试运行，随时可能回滚
} State_t;

typedef struct
{
    uint32_t magic_word;

    uint32_t firmware_size;

    uint16_t update_state;

    uint16_t active_slot;

    uint32_t crc_value;

} Metadata_t;

uint8_t Update_Metadata(Metadata_t *new_data)
{
    FLASH_EraseInitTypeDef erase_init;
    uint32_t page_error = 0;
    Metadata_t copy_data = *new_data;
    HAL_StatusTypeDef status;
    uint8_t ret = 1;
    if(HAL_FLASH_Unlock() == HAL_OK)
    {
        erase_init.TypeErase = FLASH_TYPEERASE_PAGES;
        erase_init.Banks = FLASH_BANK_1;
        erase_init.PageAddress = METADATA_ADDR;
        erase_init.NbPages = 1;

        status = HAL_FLASHEx_Erase(&erase_init, &page_error);

        if(status == HAL_OK)
        {
            uint16_t* data_buf = (uint16_t *)&copy_data;
            for(uint32_t i = 2; i < (sizeof(Metadata_t) + 1) / 2; i += 1)
            {
                if(HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, METADATA_ADDR + (i * 2), data_buf[i]) != HAL_OK)
                {
                    ret = 0;
                    break;
                }
            }
            if(ret == 1)
            {
                for(uint32_t i = 0; i < 2; i += 1)
                {
                    if(HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, METADATA_ADDR + (i * 2), data_buf[i]) != HAL_OK)
                    {
                        ret = 0;
                        break;
                    }
                }
            }

        }

        HAL_FLASH_Lock();
        return ret;
    }
    return 0;
}



#endif
