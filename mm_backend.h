// mm_backend.h —— 平台抽象层
// PC: 用 stdio 读文件 + malloc; ESP32: 用 esp_partition / mmap + heap_caps_malloc(PSRAM)
#ifndef MM_BACKEND_H
#define MM_BACKEND_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>

typedef struct mm_file mm_file;

// 打开一个只读 blob (PC: 文件路径; ESP32: 分区名或 mmap 地址)
mm_file *mmb_open(const char *path);
void     mmb_close(mm_file *f);
size_t   mmb_size(mm_file *f);
// 读取 [off, off+n) 到 dst; 返回实际字节数, <0 表示错误
long     mmb_read(mm_file *f, uint64_t off, void *dst, size_t n);
// 尝试返回直接指针(可用于 mmap 零拷贝); 不支持则返回 NULL
const uint8_t *mmb_mmap(mm_file *f);

// 内存分配: PC 用 malloc, ESP32 优先 PSRAM
void *mmb_alloc(size_t n);
void  mmb_free(void *p);
// 平台初始化/收尾 (ESP32: 挂载分区等)
void  mmb_init(void);
void  mmb_deinit(void);

// 日志
void  mmb_log(const char *fmt, ...);
// 可选: 设置日志输出钩子 (Arduino 下指向 Serial.printf, 否则走 printf/UART0)
void  mmb_set_log_hook(void (*fn)(const char *msg));

#ifdef __cplusplus
}
#endif

#endif // MM_BACKEND_H
