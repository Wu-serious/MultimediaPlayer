#include "sd_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>

#include "bsp/esp32_s31_korvo.h"

static bool s_mounted = false;

esp_err_t sd_store_mount(void)
{
    if (s_mounted) {
        return ESP_OK;
    }

    /* 不自动格式化：失败就按"无卡/文件系统不支持"处理 */
    bsp_sdcard_config_t cfg = BSP_SDCARD_DEFAULT_CONFIG();
    cfg.max_files = 8;

    sdmmc_card_t *card = NULL;
    esp_err_t ret = bsp_sdcard_mount(&cfg, &card);
    if (ret != ESP_OK) {
        printf("[SD] mount failed: %s (0x%x)\r\n", esp_err_to_name(ret), (unsigned)ret);
        return ret;
    }

    s_mounted = true;
    printf("[SD] mounted at %s\r\n", bsp_sdcard_get_mount_point());
    return ESP_OK;
}

void sd_store_unmount(void)
{
    if (!s_mounted) {
        return;
    }
    esp_err_t ret = bsp_sdcard_unmount();
    if (ret == ESP_OK) {
        s_mounted = false;
        printf("[SD] unmounted\r\n");
    } else {
        printf("[SD] unmount failed: %s\r\n", esp_err_to_name(ret));
    }
}

bool sd_store_is_mounted(void)
{
    return s_mounted;
}

static bool has_wav_ext(const char *name)
{
    size_t len = strlen(name);
    if (len < 4) {
        return false;
    }
    return strcasecmp(name + len - 4, ".wav") == 0;
}

static int cmp_name(const void *a, const void *b)
{
    const sd_file_t *fa = (const sd_file_t *)a;
    const sd_file_t *fb = (const sd_file_t *)b;
    return strcasecmp(fa->name, fb->name);
}

int sd_store_scan_wav(sd_file_t *out, int max_files)
{
    if (!s_mounted || !out || max_files <= 0) {
        return 0;
    }

    DIR *dir = opendir(SD_STORE_MOUNT_POINT);
    if (!dir) {
        printf("[SD] opendir %s failed\r\n", SD_STORE_MOUNT_POINT);
        return 0;
    }

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        if (!has_wav_ext(ent->d_name)) {
            continue;
        }
        if (strlen(ent->d_name) >= SD_STORE_NAME_LEN) {
            printf("[SD] skip long name: %s\r\n", ent->d_name);
            continue;
        }
        if (count >= max_files) {
            printf("[SD] too many wav files, only first %d kept\r\n", max_files);
            break;
        }

        char path[SD_STORE_NAME_LEN + 16];
        snprintf(path, sizeof(path), SD_STORE_MOUNT_POINT "/%s", ent->d_name);

        struct stat st;
        uint32_t size = 0;
        if (stat(path, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                continue;
            }
            size = (uint32_t)st.st_size;
        }

        strncpy(out[count].name, ent->d_name, SD_STORE_NAME_LEN - 1);
        out[count].name[SD_STORE_NAME_LEN - 1] = '\0';
        out[count].size = size;
        count++;
    }
    closedir(dir);

    qsort(out, (size_t)count, sizeof(sd_file_t), cmp_name);

    /* 分配 ID 并打印资源清单（证据：扫描/过滤结果） */
    for (int i = 0; i < count; i++) {
        printf("[SD] id=%d name=%s size=%lu\r\n", i + 1, out[i].name, (unsigned long)out[i].size);
    }
    printf("[SD] scan done: %d wav file(s)\r\n", count);
    return count;
}
