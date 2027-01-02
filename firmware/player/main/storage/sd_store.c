#include "sd_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>

#include "bsp/esp32_s31_korvo.h"
#include "esp_heap_caps.h"

static bool s_mounted = false;
static char s_music_subdir[24] = "";   /* 当前音乐实际所在子目录（music 或空=根目录回退） */
static void *s_sd_dma_buf = NULL;      /* SDMMC 静态 DMA 缓冲，避免读块时动态分配失败 */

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

    /* WiFi 连接后内部 DMA RAM 会从 ~47KB 降到 ~8KB，SDMMC 读未对齐缓冲时
     * 每次临时分配 MALLOC_CAP_DMA 可能失败（err=0x101）。改为挂载期一次性
     * 分配静态 DMA 缓冲（4KB=8 扇区，匹配 unaligned_multi_block_rw_max_chunk_size=8），
     * 常驻后 SD 读块不再动态分配，彻底消除 allocate_dma_buf 失败。 */
    if (!s_sd_dma_buf) {
        s_sd_dma_buf = heap_caps_malloc(4096, MALLOC_CAP_DMA);
        if (s_sd_dma_buf) {
            printf("[SD] static DMA buf 4096B ready\r\n");
        } else {
            printf("[SD] warn: static DMA buf alloc failed\r\n");
        }
    }
    if (card && s_sd_dma_buf) {
        card->host.dma_aligned_buffer = s_sd_dma_buf;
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
        s_music_subdir[0] = '\0';
        printf("[SD] unmounted\r\n");
    } else {
        printf("[SD] unmount failed: %s\r\n", esp_err_to_name(ret));
    }
}

bool sd_store_is_mounted(void)
{
    return s_mounted;
}

void sd_store_path(const char *subdir, const char *name, char *out, size_t out_sz)
{
    if (!out || out_sz == 0) {
        return;
    }
    if (subdir && *subdir) {
        snprintf(out, out_sz, "%s/%s/%s", SD_STORE_MOUNT_POINT, subdir,
                 name ? name : "");
    } else {
        snprintf(out, out_sz, "%s/%s", SD_STORE_MOUNT_POINT, name ? name : "");
    }
}

esp_err_t sd_store_ensure_dir(const char *subdir)
{
    if (!s_mounted || !subdir || !*subdir) {
        return ESP_ERR_INVALID_STATE;
    }
    char path[SD_STORE_PATH_LEN];
    sd_store_path(subdir, "", path, sizeof(path));
    size_t n = strlen(path);
    if (n > 1 && path[n - 1] == '/') path[n - 1] = '\0';
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    }
    return (mkdir(path, 0777) == 0) ? ESP_OK : ESP_FAIL;
}

void sd_store_music_path(const char *name, char *out, size_t out_sz)
{
    sd_store_path(s_music_subdir, name, out, out_sz);
}

static bool has_ext(const char *name, const char *ext)
{
    size_t len = strlen(name);
    size_t elen = strlen(ext);
    if (len < elen) {
        return false;
    }
    return strcasecmp(name + len - elen, ext) == 0;
}

static bool match_ext(const char *name, const char *ext1, const char *ext2)
{
    return has_ext(name, ext1) || (ext2 && has_ext(name, ext2));
}

static int cmp_name(const void *a, const void *b)
{
    const sd_file_t *fa = (const sd_file_t *)a;
    const sd_file_t *fb = (const sd_file_t *)b;
    return strcasecmp(fa->name, fb->name);
}

/* 扫描单个目录：dirpath 为目录全路径、subdir 为相对挂载点的子目录名（根目录传 ""） */
static int scan_one_dir(const char *dirpath, const char *subdir,
                        const char *ext1, const char *ext2,
                        sd_file_t *out, int max_files)
{
    DIR *dir = opendir(dirpath);
    if (!dir) {
        printf("[SD] opendir %s failed\r\n", dirpath);
        return 0;
    }

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        if (!match_ext(ent->d_name, ext1, ext2)) {
            continue;
        }
        if (strlen(ent->d_name) >= SD_STORE_NAME_LEN) {
            printf("[SD] skip long name: %s\r\n", ent->d_name);
            continue;
        }

        char path[SD_STORE_PATH_LEN];
        sd_store_path(subdir, ent->d_name, path, sizeof(path));

        struct stat st;
        if (stat(path, &st) != 0 || S_ISDIR(st.st_mode)) {
            continue;
        }
        if (count >= max_files) {
            printf("[SD] too many files, only first %d kept\r\n", max_files);
            break;
        }

        snprintf(out[count].name, sizeof(out[count].name), "%s", ent->d_name);
        snprintf(out[count].path, sizeof(out[count].path), "%s", path);
        out[count].size = (uint32_t)st.st_size;
        count++;
    }
    closedir(dir);

    qsort(out, (size_t)count, sizeof(sd_file_t), cmp_name);
    return count;
}

int sd_store_scan_dir(const char *subdir, const char *ext1, const char *ext2,
                      sd_file_t *out, int max_files)
{
    if (!s_mounted || !out || max_files <= 0 || !ext1) {
        return 0;
    }

    char dirpath[SD_STORE_PATH_LEN];
    sd_store_path(subdir, "", dirpath, sizeof(dirpath));
    size_t dl = strlen(dirpath);
    if (dl > 1 && dirpath[dl - 1] == '/') {
        dirpath[dl - 1] = '\0';   /* 去掉 sd_store_path 拼出的尾部斜杠 */
    }

    int count = scan_one_dir(dirpath, subdir ? subdir : "", ext1, ext2, out, max_files);
    const char *used_subdir = subdir ? subdir : "";

    /* 子目录不存在或为空：回退扫描根目录，兼容素材尚未归位的情况 */
    if (count <= 0 && subdir && *subdir) {
        printf("[SD] dir %s empty/missing, fallback to %s\r\n",
               dirpath, SD_STORE_MOUNT_POINT);
        count = scan_one_dir(SD_STORE_MOUNT_POINT, "", ext1, ext2, out, max_files);
        used_subdir = "";
    }

    if (subdir && strcmp(subdir, SD_STORE_DIR_MUSIC) == 0) {
        snprintf(s_music_subdir, sizeof(s_music_subdir), "%s", used_subdir);
    }

    for (int i = 0; i < count; i++) {
        printf("[SD] id=%d name=%s path=%s size=%lu\r\n", i + 1,
               out[i].name, out[i].path, (unsigned long)out[i].size);
    }
    printf("[SD] scan done: %d file(s) in %s\r\n", count,
           used_subdir[0] ? used_subdir : "/");
    return count;
}

int sd_store_scan_music(sd_file_t *out, int max_files)
{
    /* W15：music 目录同时纳入 .wav（语音采集测试录音 w15_rec.wav 可直接在音乐列表回放） */
    return sd_store_scan_dir(SD_STORE_DIR_MUSIC, ".mp3", ".wav", out, max_files);
}

int sd_store_scan_books(sd_file_t *out, int max_files)
{
    return sd_store_scan_dir(SD_STORE_DIR_BOOKS, ".txt", NULL, out, max_files);
}

int sd_store_scan_photos(sd_file_t *out, int max_files)
{
    return sd_store_scan_dir(SD_STORE_DIR_PHOTOS, ".jpg", ".jpeg", out, max_files);
}

int sd_store_scan_wav(sd_file_t *out, int max_files)
{
    return sd_store_scan_dir(NULL, ".wav", NULL, out, max_files);
}

int sd_store_scan_media(sd_file_t *out, int max_files)
{
    return sd_store_scan_music(out, max_files);
}
