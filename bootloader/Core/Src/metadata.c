#define METADATA_WRITE_HELPERS
#include "metadata.h"
#include "main.h"

#define METADATA_WRITE_SETTLE_MS BOOT_METADATA_SETTLE_MS

uint8_t Update_Metadata(Metadata_t *new_data)
{
    FLASH_EraseInitTypeDef erase_init;
    uint32_t page_error = 0U;
    Metadata_t current;
    Metadata_t copy_data;
    Metadata_t verify_data;
    HAL_StatusTypeDef status;
    uint32_t target_addr;
    uint16_t *data_buf;
    uint32_t i;
    uint8_t ret = 1U;

    if(new_data == 0)
    {
        return 0U;
    }

    copy_data = *new_data;
    copy_data.magic_word = METADATA_MAGIC_WORD;
    Metadata_FillRuntimeFields(&copy_data);
    copy_data.sequence = (Metadata_Read(&current) != 0U) ? (current.sequence + 1U) : 1U;
    copy_data.record_crc = Metadata_RecordCrc(&copy_data);
    target_addr = Metadata_SelectWriteAddress();

    if(HAL_FLASH_Unlock() != HAL_OK)
    {
        return 0U;
    }

    erase_init.TypeErase = FLASH_TYPEERASE_PAGES;
    erase_init.Banks = FLASH_BANK_1;
    erase_init.PageAddress = target_addr;
    erase_init.NbPages = 1U;

    status = HAL_FLASHEx_Erase(&erase_init, &page_error);
    if(status == HAL_OK)
    {
        data_buf = (uint16_t *)&copy_data;
        for(i = 2U; i < (sizeof(Metadata_t) + 1U) / 2U; i += 1U)
        {
            if(HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, target_addr + (i * 2U), data_buf[i]) != HAL_OK)
            {
                ret = 0U;
                break;
            }
        }

        if(ret == 1U)
        {
            for(i = 0U; i < 2U; i += 1U)
            {
                if(HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, target_addr + (i * 2U), data_buf[i]) != HAL_OK)
                {
                    ret = 0U;
                    break;
                }
            }
        }
    }
    else
    {
        ret = 0U;
    }

    HAL_FLASH_Lock();

    if(ret == 1U)
    {
        HAL_Delay(METADATA_WRITE_SETTLE_MS);
        ret = Metadata_Read(&verify_data);
        if((ret == 1U) &&
           ((verify_data.update_state != copy_data.update_state) ||
            (verify_data.active_slot != copy_data.active_slot) ||
            (verify_data.candidate_slot != copy_data.candidate_slot) ||
            (verify_data.firmware_size != copy_data.firmware_size) ||
            (verify_data.crc_value != copy_data.crc_value)))
        {
            ret = 0U;
        }
    }

    return ret;
}
