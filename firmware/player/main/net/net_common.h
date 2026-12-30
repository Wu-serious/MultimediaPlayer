/* W13：联网公共底座（供清单/下载/OTA/在线音源共用，与具体音源解耦）
 *
 * - net_require_online()：WiFi 已连接检查（未连接给出中文原因）
 * - net_time_ready()：等待 SNTP 同步完成（HTTPS 证书校验依赖系统时间）
 * - net_load_ca()：读取 SD /config/ca.pem（不存在返回 NULL，调用方 free）
 * - net_http_config_with_ca()：填好 CA（或内置证书包）的 HTTPS 客户端配置 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_http_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/* WiFi 未连接返回 false 并写原因；已连接返回 true */
bool net_require_online(char *err, size_t err_sz);
/* 等待系统时间同步（最多 wait_ms 毫秒），失败写原因 */
bool net_time_ready(uint32_t wait_ms, char *err, size_t err_sz);
/* 读取 SD 卡 /config/ca.pem；不存在返回 NULL，成功返回堆内存（调用方 free） */
char *net_load_ca(void);
/* 基于传入配置附加证书校验：优先 /config/ca.pem，否则内置证书包 */
void net_http_config_with_ca(esp_http_client_config_t *cfg, char **ca_out);

#ifdef __cplusplus
}
#endif