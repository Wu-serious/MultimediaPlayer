/* W11：最小 HTTPS OTA（从资源清单 firmware 项下载到备用 OTA 分区并重启）
 * 校验证书（crt bundle 或 SD /config/ca.pem）+ 可选 sha256；W18 再扩展确认/回滚。 */
#pragma once

#include <stdbool.h>
#include "resource_manifest.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OTA_STATE_IDLE = 0,
    OTA_STATE_RUNNING,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAILED,
} ota_state_t;

typedef struct {
    ota_state_t state;
    int         progress;       /* 0~100，-1 表示未知 */
    char        message[128];
    char        target_version[24];
} ota_snapshot_t;

void ota_update_init(void);
bool ota_update_is_busy(void);
bool ota_update_start(const res_item_t *fw);
void ota_update_get_snapshot(ota_snapshot_t *out);
const char *ota_update_current_version(void);

#ifdef __cplusplus
}
#endif
