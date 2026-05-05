#ifndef __METADATA_SHARED_H
#define __METADATA_SHARED_H

#include <stdint.h>

#ifndef METADATA_MAGIC_WORD
#error "METADATA_MAGIC_WORD must be defined before including metadata_shared.h"
#endif

#ifndef APP_SLOT_SIZE
#error "APP_SLOT_SIZE must be defined before including metadata_shared.h"
#endif

#ifndef METADATA_PRIMARY_ADDR
#error "METADATA_PRIMARY_ADDR must be defined before including metadata_shared.h"
#endif

#ifndef METADATA_SECONDARY_ADDR
#error "METADATA_SECONDARY_ADDR must be defined before including metadata_shared.h"
#endif

#ifndef METADATA_MAX_BOOT_ATTEMPTS
#define METADATA_MAX_BOOT_ATTEMPTS 2U
#endif

#define MAGIC_WORD METADATA_MAGIC_WORD
#define METADATA_BOOT_ATTEMPTS_LIMIT 10U

#ifndef METADATA_ADDR
#define METADATA_ADDR METADATA_PRIMARY_ADDR
#endif

typedef enum {
    STATE_IDLE = 0,
    STATE_PENDING,
    STATE_CONFIRMED,
    STATE_TESTRUN,
} State_t;

typedef struct
{
    uint32_t magic_word;
    uint32_t firmware_size;
    uint16_t update_state;
    uint16_t active_slot;
    uint32_t crc_value;
    uint16_t candidate_slot;
    uint16_t boot_attempts;
    uint16_t max_boot_attempts;
    uint16_t reserved;
    uint32_t sequence;
    uint32_t record_crc;
} Metadata_t;

typedef struct
{
    uint32_t magic_word;
    uint32_t firmware_size;
    uint16_t update_state;
    uint16_t active_slot;
    uint32_t crc_value;
    uint32_t sequence;
    uint32_t record_crc;
} MetadataV1_t;

typedef struct
{
    uint32_t magic_word;
    uint32_t firmware_size;
    uint16_t update_state;
    uint16_t active_slot;
    uint32_t crc_value;
} MetadataLegacy_t;

static uint16_t Metadata_OtherSlot(uint16_t slot)
{
    return (slot == 0U) ? 1U : 0U;
}

static uint8_t Metadata_IsSlotValid(uint16_t slot)
{
    return (slot <= 1U) ? 1U : 0U;
}

static uint32_t Metadata_RecordCrc(const Metadata_t *record)
{
    const uint8_t *data = (const uint8_t *)record;
    uint32_t crc = 2166136261UL;
    uint32_t i;

    for(i = 0U; i < (sizeof(Metadata_t) - sizeof(record->record_crc)); i += 1U)
    {
        crc ^= data[i];
        crc *= 16777619UL;
    }

    return crc;
}

static uint32_t MetadataV1_RecordCrc(const MetadataV1_t *record)
{
    const uint8_t *data = (const uint8_t *)record;
    uint32_t crc = 2166136261UL;
    uint32_t i;

    for(i = 0U; i < (sizeof(MetadataV1_t) - sizeof(record->record_crc)); i += 1U)
    {
        crc ^= data[i];
        crc *= 16777619UL;
    }

    return crc;
}

static uint8_t Metadata_IsStateValid(uint16_t state)
{
    return ((state == STATE_IDLE) ||
            (state == STATE_PENDING) ||
            (state == STATE_CONFIRMED) ||
            (state == STATE_TESTRUN)) ? 1U : 0U;
}

static uint8_t Metadata_IsFirmwareInfoValid(uint32_t firmware_size, uint16_t state)
{
    if((state == STATE_PENDING) || (state == STATE_TESTRUN))
    {
        if((firmware_size == 0U) || (firmware_size > APP_SLOT_SIZE) || ((firmware_size & 3U) != 0U))
        {
            return 0U;
        }
    }

    return 1U;
}

static uint8_t Metadata_IsPayloadValid(const Metadata_t *record)
{
    if((Metadata_IsStateValid(record->update_state) == 0U) ||
       (Metadata_IsSlotValid(record->active_slot) == 0U) ||
       (Metadata_IsSlotValid(record->candidate_slot) == 0U))
    {
        return 0U;
    }

    if((record->max_boot_attempts == 0U) ||
       (record->max_boot_attempts > METADATA_BOOT_ATTEMPTS_LIMIT) ||
       (record->boot_attempts > record->max_boot_attempts))
    {
        return 0U;
    }

    if(((record->update_state == STATE_PENDING) || (record->update_state == STATE_TESTRUN)) &&
       (record->candidate_slot == record->active_slot))
    {
        return 0U;
    }

    return Metadata_IsFirmwareInfoValid(record->firmware_size, record->update_state);
}

static uint8_t Metadata_IsV1PayloadValid(uint32_t firmware_size, uint16_t state, uint16_t active_slot)
{
    if((Metadata_IsStateValid(state) == 0U) || (Metadata_IsSlotValid(active_slot) == 0U))
    {
        return 0U;
    }

    return Metadata_IsFirmwareInfoValid(firmware_size, state);
}

static uint8_t Metadata_IsRecordValid(const Metadata_t *record)
{
    if(record->magic_word != METADATA_MAGIC_WORD)
    {
        return 0U;
    }

    if(Metadata_IsPayloadValid(record) == 0U)
    {
        return 0U;
    }

    return (record->record_crc == Metadata_RecordCrc(record)) ? 1U : 0U;
}

static uint8_t Metadata_IsV1RecordValid(const MetadataV1_t *record)
{
    if(record->magic_word != METADATA_MAGIC_WORD)
    {
        return 0U;
    }

    if(Metadata_IsV1PayloadValid(record->firmware_size, record->update_state, record->active_slot) == 0U)
    {
        return 0U;
    }

    return (record->record_crc == MetadataV1_RecordCrc(record)) ? 1U : 0U;
}

static uint8_t Metadata_IsLegacyValid(const MetadataLegacy_t *record)
{
    if(record->magic_word != METADATA_MAGIC_WORD)
    {
        return 0U;
    }

    return Metadata_IsV1PayloadValid(record->firmware_size, record->update_state, record->active_slot);
}

static uint8_t Metadata_IsSequenceNewer(uint32_t a, uint32_t b)
{
    return (((int32_t)(a - b)) > 0) ? 1U : 0U;
}

static void Metadata_FillRuntimeFields(Metadata_t *metadata)
{
    if(Metadata_IsSlotValid(metadata->active_slot) == 0U)
    {
        metadata->active_slot = 0U;
    }

    if(Metadata_IsSlotValid(metadata->candidate_slot) == 0U)
    {
        metadata->candidate_slot = metadata->active_slot;
    }

    if((metadata->max_boot_attempts == 0U) ||
       (metadata->max_boot_attempts > METADATA_BOOT_ATTEMPTS_LIMIT))
    {
        metadata->max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
    }

    if(metadata->boot_attempts > metadata->max_boot_attempts)
    {
        metadata->boot_attempts = metadata->max_boot_attempts;
    }

    metadata->reserved = 0U;
}

static void Metadata_FromV1(Metadata_t *metadata, const MetadataV1_t *source)
{
    metadata->magic_word = source->magic_word;
    metadata->firmware_size = source->firmware_size;
    metadata->update_state = source->update_state;
    metadata->active_slot = source->active_slot;
    metadata->crc_value = source->crc_value;
    metadata->candidate_slot = source->active_slot;
    metadata->boot_attempts = 0U;
    metadata->max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
    metadata->reserved = 0U;
    metadata->sequence = source->sequence;

    if(source->update_state == STATE_PENDING)
    {
        metadata->candidate_slot = Metadata_OtherSlot(source->active_slot);
    }
    else if(source->update_state == STATE_TESTRUN)
    {
        metadata->active_slot = Metadata_OtherSlot(source->active_slot);
        metadata->candidate_slot = source->active_slot;
        metadata->boot_attempts = metadata->max_boot_attempts;
    }

    metadata->record_crc = Metadata_RecordCrc(metadata);
}

static void Metadata_FromLegacy(Metadata_t *metadata, const MetadataLegacy_t *source)
{
    metadata->magic_word = source->magic_word;
    metadata->firmware_size = source->firmware_size;
    metadata->update_state = source->update_state;
    metadata->active_slot = source->active_slot;
    metadata->crc_value = source->crc_value;
    metadata->candidate_slot = source->active_slot;
    metadata->boot_attempts = 0U;
    metadata->max_boot_attempts = METADATA_MAX_BOOT_ATTEMPTS;
    metadata->reserved = 0U;
    metadata->sequence = 0U;

    if(source->update_state == STATE_PENDING)
    {
        metadata->candidate_slot = Metadata_OtherSlot(source->active_slot);
    }
    else if(source->update_state == STATE_TESTRUN)
    {
        metadata->active_slot = Metadata_OtherSlot(source->active_slot);
        metadata->candidate_slot = source->active_slot;
        metadata->boot_attempts = metadata->max_boot_attempts;
    }

    metadata->record_crc = Metadata_RecordCrc(metadata);
}

static uint8_t Metadata_Read(Metadata_t *metadata)
{
    const Metadata_t *primary = (const Metadata_t *)METADATA_PRIMARY_ADDR;
    const Metadata_t *secondary = (const Metadata_t *)METADATA_SECONDARY_ADDR;
    const MetadataV1_t *primary_v1 = (const MetadataV1_t *)METADATA_PRIMARY_ADDR;
    const MetadataV1_t *secondary_v1 = (const MetadataV1_t *)METADATA_SECONDARY_ADDR;
    uint8_t primary_valid;
    uint8_t secondary_valid;

    if(metadata == 0)
    {
        return 0U;
    }

    primary_valid = Metadata_IsRecordValid(primary);
    secondary_valid = Metadata_IsRecordValid(secondary);

    if((primary_valid != 0U) && (secondary_valid != 0U))
    {
        *metadata = (Metadata_IsSequenceNewer(primary->sequence, secondary->sequence) != 0U) ? *primary : *secondary;
        return 1U;
    }

    if(primary_valid != 0U)
    {
        *metadata = *primary;
        return 1U;
    }

    if(secondary_valid != 0U)
    {
        *metadata = *secondary;
        return 1U;
    }

    primary_valid = Metadata_IsV1RecordValid(primary_v1);
    secondary_valid = Metadata_IsV1RecordValid(secondary_v1);

    if((primary_valid != 0U) && (secondary_valid != 0U))
    {
        Metadata_FromV1(metadata,
                        (Metadata_IsSequenceNewer(primary_v1->sequence, secondary_v1->sequence) != 0U) ? primary_v1 : secondary_v1);
        return 1U;
    }

    if(primary_valid != 0U)
    {
        Metadata_FromV1(metadata, primary_v1);
        return 1U;
    }

    if(secondary_valid != 0U)
    {
        Metadata_FromV1(metadata, secondary_v1);
        return 1U;
    }

    if(Metadata_IsLegacyValid((const MetadataLegacy_t *)METADATA_PRIMARY_ADDR) != 0U)
    {
        Metadata_FromLegacy(metadata, (const MetadataLegacy_t *)METADATA_PRIMARY_ADDR);
        return 1U;
    }

    return 0U;
}

#if defined(METADATA_WRITE_HELPERS) || defined(METADATA_INLINE_WRITE)
static uint32_t Metadata_SelectWriteAddress(void)
{
    const Metadata_t *primary = (const Metadata_t *)METADATA_PRIMARY_ADDR;
    const Metadata_t *secondary = (const Metadata_t *)METADATA_SECONDARY_ADDR;
    const MetadataV1_t *primary_v1 = (const MetadataV1_t *)METADATA_PRIMARY_ADDR;
    const MetadataV1_t *secondary_v1 = (const MetadataV1_t *)METADATA_SECONDARY_ADDR;
    uint8_t primary_valid = Metadata_IsRecordValid(primary);
    uint8_t secondary_valid = Metadata_IsRecordValid(secondary);
    uint8_t primary_v1_valid;
    uint8_t secondary_v1_valid;

    if((primary_valid != 0U) && (secondary_valid != 0U))
    {
        return (Metadata_IsSequenceNewer(primary->sequence, secondary->sequence) != 0U) ?
               METADATA_SECONDARY_ADDR : METADATA_PRIMARY_ADDR;
    }

    if(primary_valid != 0U)
    {
        return METADATA_SECONDARY_ADDR;
    }

    if(secondary_valid != 0U)
    {
        return METADATA_PRIMARY_ADDR;
    }

    primary_v1_valid = Metadata_IsV1RecordValid(primary_v1);
    secondary_v1_valid = Metadata_IsV1RecordValid(secondary_v1);

    if((primary_v1_valid != 0U) && (secondary_v1_valid != 0U))
    {
        return (Metadata_IsSequenceNewer(primary_v1->sequence, secondary_v1->sequence) != 0U) ?
               METADATA_SECONDARY_ADDR : METADATA_PRIMARY_ADDR;
    }

    if(primary_v1_valid != 0U)
    {
        return METADATA_SECONDARY_ADDR;
    }

    if(secondary_v1_valid != 0U)
    {
        return METADATA_PRIMARY_ADDR;
    }

    if(Metadata_IsLegacyValid((const MetadataLegacy_t *)METADATA_PRIMARY_ADDR) != 0U)
    {
        return METADATA_SECONDARY_ADDR;
    }

    return METADATA_PRIMARY_ADDR;
}
#endif

#ifdef METADATA_INLINE_WRITE
#ifndef METADATA_WRITE_SETTLE_MS
#define METADATA_WRITE_SETTLE_MS BOOT_METADATA_SETTLE_MS
#endif

static uint8_t Update_Metadata(Metadata_t *new_data)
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
#endif

#endif
