// mm_prefetch.h —— 双核权重预读（Core0 搬数据 / Core1 算）
//
// 设计目标：把 "从 Flash 读权重" 与 "解包+点积" 在时间上重叠。
//
//   现状（单核串行）：  读 922ms + 算 691ms = 1613ms
//   目标（双核流水）：  max(922, 691)      =  922ms  → 约 1.75x
//
// 分工原则（重要）：
//   Core 0 只做**顺序**读取（memcpy 一整批到 PSRAM 缓冲），
//   Core 1 只访问 PSRAM 缓冲，**完全不碰 Flash**。
//   这样两核不会争用共享的 Flash cache。
//
// 不采用 "一核解压、一核计算" 的原因：解包与乘加在同一条指令流里
// （见 mm_pie.c 的 mm_dot_i4_i8），强行拆开需把中间结果写回内存，
// 多一次往返反而更慢。
//
// PC 上（无 FreeRTOS）自动降级为同步模式：prefetch_next() 直接读，
// 语义完全一致，便于在 PC 上验证正确性。

#ifndef MM_PREFETCH_H
#define MM_PREFETCH_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// 槽位数量：双缓冲即可重叠，4 槽再留一点抖动余量
#define MMPF_SLOTS      4

// 槽容量：单槽同时装权重与 scales。
// 取 48KB —— 覆盖 embed(256B/行 * 64行) 与 ffn(704B/行 * 64行) 都够用。
#define MMPF_SLOT_BYTES (48 * 1024)

typedef struct {
    // 本次任务参数（Core1 填，Core0 读）
    const uint8_t *src_w;     // Flash mmap 指针（或 PSRAM 指针）
    const uint8_t *src_s;
    uint32_t       w_len;
    uint32_t       s_len;
    uint32_t       seq;       // 任务序号，用于校验

    // 完成标志
    volatile int   ready;
    volatile int   busy;

    // 数据区（PSRAM）
    uint8_t       *w;
    uint8_t       *s;
} mm_pf_slot;

typedef struct {
    mm_pf_slot slot[MMPF_SLOTS];
    int        head;          // Core1 正在消费的槽
    int        tail;          // Core0 正在填充的槽
    volatile int running;
    // 统计
    volatile uint32_t jobs_done;
    volatile uint32_t jobs_wait;   // Core1 等待次数
} mm_pf_ctx;

// 初始化：分配 PSRAM 槽缓冲并启动 Core0 任务
// 返回 0 成功；PC 上返回 0 但 running=0（走同步回退）
int  mmpf_init(mm_pf_ctx *ctx);

// 关闭任务、释放缓冲
void mmpf_deinit(mm_pf_ctx *ctx);

// 提交一批读取任务（非阻塞）。src 为 NULL 表示该批无数据。
// 返回槽指针；调用方随后应调用 mmpf_wait() 取数据。
mm_pf_slot *mmpf_submit(mm_pf_ctx *ctx,
                        const uint8_t *src_w, const uint8_t *src_s,
                        uint32_t w_len, uint32_t s_len);

// 等待槽就绪。同步模式下会立即完成读取。
void mmpf_wait(mm_pf_ctx *ctx, mm_pf_slot *slot);

#ifdef __cplusplus
}
#endif
#endif // MM_PREFETCH_H
