#include <stdio.h>

#include "esp_check.h"
#include "esp_vfs_eventfd.h"

extern int arti_runtime_probe(void);

void app_main(void)
{
    const esp_vfs_eventfd_config_t config = ESP_VFS_EVENTD_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_vfs_eventfd_register(&config));
    printf("Arti platform probe returned %d\n", arti_runtime_probe());
}
