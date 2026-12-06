// mm_backend_esp.c —— ESP32-S3 平台实现
// 权重从自定义 Flash 分区读取 (esp_partition), 内存优先 PSRAM
#include "mm_backend.h"

#include <string.h>
#include <stdarg.h>
#include <stdio.h>

#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"

static const char *TAG = "mmb";

// mm_file 直接复用 esp_partition_t
struct mm_file {
    const esp_partition_t *part;
    const uint8_t         *mm_ptr;      // mmap 指针 (NULL=未映射)
    esp_partition_mmap_handle_t mm_handle;
};

// 分区名映射: 传入 "weights" / "scales" / "tokpack"
static const char *resolve_label(const char *path) {
    return path;   // 直接当分区 label 用
}

mm_file *mmb_open(const char *path) {
    const esp_partition_t *p = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, resolve_label(path));
    if (!p) {
        // 退路: 按类型 DATA / 任意 subtype 搜
        p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                     ESP_PARTITION_SUBTYPE_ANY, resolve_label(path));
    }
    if (!p) {
        mmb_log("[E] partition not found: %s\n", path);
        return NULL;
    }
    mm_file *f = (mm_file *)heap_caps_malloc(sizeof(mm_file), MALLOC_CAP_INTERNAL);
    if (!f) return NULL;
    f->part = p;
    f->mm_ptr = NULL;
    f->mm_handle = 0;
    mmb_log("[I] opened '%s' @0x%lx size=%lu\n", path,
            (unsigned long)p->address, (unsigned long)p->size);
    return f;
}

void mmb_close(mm_file *f) {
    if (!f) return;
    if (f->mm_ptr && f->mm_handle) {
        esp_partition_munmap(f->mm_handle);
        f->mm_ptr = NULL;
    }
    heap_caps_free(f);
}

size_t mmb_size(mm_file *f) {
    return f ? f->part->size : 0;
}

long mmb_read(mm_file *f, uint64_t off, void *dst, size_t n) {
    if (!f) return -1;
    if (off + n > f->part->size) {
        mmb_log("[E] read out of range: off=%llu n=%u size=%lu\n",
                (unsigned long long)off, (unsigned)n, (unsigned long)f->part->size);
        return -1;
    }
    esp_err_t err = esp_partition_read(f->part, (size_t)off, dst, n);
    return (err == ESP_OK) ? (long)n : -1;
}

// 真正实现 mmap: 用 esp_partition_mmap 把整个分区映射到 DROM 地址空间
// 映射后按普通指针读取, 走 Flash cache, 速度比 esp_partition_read 快 10 倍以上
const uint8_t *mmb_mmap(mm_file *f) {
    if (!f || f->mm_ptr) return f ? f->mm_ptr : NULL;

    const esp_partition_t *p = f->part;
    // esp_partition_mmap(partition, offset, size, memory, &ptr, &handle)
    // ESP_PARTITION_MMAP_DATA = 1 (映射到 DROM, 可读)
    esp_partition_mmap_handle_t handle;
    const void *ptr = NULL;
    esp_err_t err = esp_partition_mmap(p, 0, p->size,
                                       ESP_PARTITION_MMAP_DATA,
                                       &ptr, &handle);
    if (err != ESP_OK) {
        mmb_log("[E] mmap failed for '%s' (err=%d)\n", p->label, err);
        return NULL;
    }
    f->mm_ptr = (const uint8_t *)ptr;
    f->mm_handle = handle;
    mmb_log("[I] mmap '%s' -> %p (%lu KB)\n",
            p->label, (void*)ptr, (unsigned long)(p->size/1024));
    return f->mm_ptr;
}

// 内存分配: 优先 PSRAM (权重行缓冲、KV cache、激活都用它)
void *mmb_alloc(size_t n) {
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        mmb_log("[W] PSRAM alloc %u failed, fallback to internal\n", (unsigned)n);
        p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

void mmb_free(void *p) {
    if (p) heap_caps_free(p);
}

void mmb_init(void) {
    mmb_log("[I] free PSRAM=%u  free internal=%u\n",
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

void mmb_deinit(void) {
    mmb_log("[I] bye\n");
}

static void (*g_log_hook)(const char *msg) = NULL;

void mmb_set_log_hook(void (*fn)(const char *msg)) {
    g_log_hook = fn;
}

void mmb_log(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_log_hook) {
        g_log_hook(buf);
    } else {
        printf("%s", buf);   // 注意: 走 UART0, USB-JTAG 口看不到
    }
}
