/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-11-25                  The first version.
 */
#include "drv_flash.h"
#include "py32f4xx_hal.h"
#include <string.h>

#define USER_START (FLASH_END + 1U - DRV_FLASH_USER_SIZE)

const uint8_t *drv_flash_user(void)
{
    return (const uint8_t *)USER_START;
}

static bool _flash_update_page(uint32_t address, uint32_t *page)
{
    FLASH_EraseInitTypeDef erase = {.TypeErase = FLASH_TYPEERASE_PAGEERASE, .PageAddress = address, .NbPages = 1U};
    uint32_t error;

    if (memcmp((const void *)address, page, FLASH_PAGE_SIZE) == 0)
    {
        return true;
    }
    return HAL_FLASHEx_Erase(&erase, &error) == HAL_OK &&
           HAL_FLASH_Program(FLASH_TYPEPROGRAM_PAGE, address, page) == HAL_OK &&
           memcmp((const void *)address, page, FLASH_PAGE_SIZE) == 0;
}

bool drv_flash_user_write(const uint8_t *image, uint16_t length)
{
    uint32_t page[FLASH_PAGE_SIZE / sizeof(uint32_t)];
    uint32_t offset;
    uint32_t count;
    bool ok;

    if (length > DRV_FLASH_USER_SIZE || HAL_FLASH_Unlock() != HAL_OK)
    {
        return false;
    }
    for (offset = 0U; offset < DRV_FLASH_USER_SIZE; offset += FLASH_PAGE_SIZE)
    {
        memset(page, 0xFF, sizeof(page));
        if (offset < length)
        {
            count = length - offset;
            memcpy(page, image + offset, count > FLASH_PAGE_SIZE ? FLASH_PAGE_SIZE : count);
        }
        if (!_flash_update_page(USER_START + offset, page))
        {
            break;
        }
    }
    ok = offset == DRV_FLASH_USER_SIZE;
    return HAL_FLASH_Lock() == HAL_OK && ok;
}
