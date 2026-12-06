// mm_backend_pc.c —— PC 端平台实现（验证用）
//
// 用途：在 PC 上跑同一份推理内核，与 PyTorch 数值对拍，定位固件与数学实现
//       之间的差异。不改动任何 ESP32 代码。
//
// 编译：
//   gcc -O2 -std=c11 -DMM_PC_BUILD \
//       mm_backend_pc.c mm_model.c mm_pie.c mm_tok.c ../tools/mm_pc_main.c \
//       -o mm_pc -lm -lpthread
//
// 与 ESP32 版的差异：
//   - 所有权重走 FILE* 读取，不依赖 esp_partition
//   - 内存用 malloc，无 PSRAM 概念
//   - 日志走 stderr，避免污染 stdout 的数值输出

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "mm_backend.h"

struct mm_file {
    FILE    *fp;
    uint8_t *mm_buf;   // 整文件 slurp 后的副本（模拟 mmap）
    size_t   size;
};

// ---------------- 打开 / 关闭 ----------------

mm_file *mmb_open(const char *path) {
    if (!path) return NULL;

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "[E] fopen failed: %s\n", path);
        return NULL;
    }

    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return NULL; }
    rewind(fp);

    mm_file *f = (mm_file *)calloc(1, sizeof(mm_file));
    if (!f) { fclose(fp); return NULL; }

    f->fp   = fp;
    f->size = (size_t)sz;

    // PC 上直接整个读进内存，行为上等价于 ESP32 的 mmap——
    // 两者都是"随机访问零拷贝/无额外解析"，区别只在数据来源。
    f->mm_buf = (uint8_t *)malloc(f->size ? f->size : 1);
    if (!f->mm_buf) { fclose(fp); free(f); return NULL; }

    if (f->size && fread(f->mm_buf, 1, f->size, fp) != f->size) {
        fprintf(stderr, "[E] read failed: %s\n", path);
        fclose(fp); free(f->mm_buf); free(f);
        return NULL;
    }

    fprintf(stderr, "[I] opened '%s' size=%zu\n", path, f->size);
    return f;
}

void mmb_close(mm_file *f) {
    if (!f) return;
    if (f->fp) fclose(f->fp);
    free(f->mm_buf);
    free(f);
}

size_t mmb_size(mm_file *f) {
    return f ? f->size : 0;
}

// ---------------- 读取 ----------------

long mmb_read(mm_file *f, uint64_t off, void *dst, size_t n) {
    if (!f || !dst) return -1;
    if (off + n > f->size) {
        fprintf(stderr, "[E] read out of range: off=%llu n=%zu size=%zu\n",
                (unsigned long long)off, n, f->size);
        return -1;
    }
    // 从 slurp 的副本拿，不走 stdio——与 ESP32 的 mmap 路径语义一致
    memcpy(dst, f->mm_buf + off, n);
    return (long)n;
}

const uint8_t *mmb_mmap(mm_file *f) {
    if (!f) return NULL;
    return f->mm_buf;   // 已整体入内存，直接给指针
}

// ---------------- 内存 ----------------

void *mmb_alloc(size_t n) {
    return malloc(n ? n : 1);
}

void mmb_free(void *p) {
    free(p);
}

// ---------------- 初始化 ----------------

void mmb_init(void)   { }
void mmb_deinit(void) { }

// ---------------- 日志 ----------------

static void (*g_log_hook)(const char *msg) = NULL;

void mmb_set_log_hook(void (*fn)(const char *msg)) {
    g_log_hook = fn;
}

void mmb_log(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (g_log_hook) {
        g_log_hook(buf);
    } else {
        // 走 stderr：stdout 留给数值转储，便于重定向到文件后脚本比对
        fputs(buf, stderr);
    }
}
