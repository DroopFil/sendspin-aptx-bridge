/*
 * The same application image runs in two flash layouts: the single-factory
 * layout of older installations and layout B (the application in ota_0 at
 * the same offset, the recovery image in ota_1, otadata; see partitions.csv).
 * In the single-factory layout the stock update calls cannot
 * reach a recovery image, so an update cannot be offered there; the board
 * has to be migrated once over serial. This file only reports which case
 * applies, so that the image stays usable in both.
 */

#include "app_layout.h"

#include <inttypes.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "spi_flash_mmap.h"

static const char *TAG = "layout";

/* The application partition holding this code (the public equivalent of
 * esp_ota_get_running_partition(), without linking app_update). */
static const esp_partition_t *running_partition(void)
{
    const size_t phys = spi_flash_cache2phys((const void *)running_partition);
    if (phys == SPI_FLASH_CACHE2PHYS_FAIL) {
        return NULL;
    }
    const esp_partition_t *found = NULL;
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it != NULL && found == NULL; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        if (phys >= p->address && phys < p->address + p->size) {
            found = p;
        }
    }
    esp_partition_iterator_release(it);
    return found;
}

bool app_layout_report(void)
{
    const esp_partition_t *run = running_partition();
    const esp_partition_t *otadata =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    const esp_partition_t *recovery =
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);

    if (run == NULL) {
        ESP_LOGW(TAG, "running partition not found; OTA unavailable");
        return false;
    }
    if (run->subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY) {
        ESP_LOGW(TAG, "running from a factory partition at 0x%" PRIx32 " (the single-application layout); OTA unavailable. "
                      "Migrate once over serial: partition table, recovery image and otadata with "
                      "tools/flash.sh --init-otadata (tools/README.md); the application and the settings stay.",
                 run->address);
        return false;
    }
    if (otadata == NULL) {
        ESP_LOGW(TAG, "running from %s at 0x%" PRIx32 ", but the partition table has no otadata; OTA unavailable",
                 run->label, run->address);
        return false;
    }
    if (run->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0 || recovery == NULL) {
        ESP_LOGW(TAG, "running from %s at 0x%" PRIx32 "; the table has no recovery slot next to the application "
                      "slot; OTA unavailable", run->label, run->address);
        return false;
    }
    ESP_LOGI(TAG, "application in %s at 0x%" PRIx32 " (%" PRIu32 " KB), recovery slot at 0x%" PRIx32
                  ", otadata at 0x%" PRIx32, run->label, run->address, run->size / 1024, recovery->address,
             otadata->address);
    return true;
}
