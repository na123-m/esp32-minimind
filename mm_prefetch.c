// mm_prefetch.c —— 双核权重预读实现
//
// ESP32: Core 0 跑 FreeRTOS 任务，把 Flash 数据顺序 memcpy 到 PSRAM 槽；
//        Core 1 只读 PSRAM，不碰 Flash cache。
// PC:    无 FreeRTOS，mmpf_wait() 内部同步完成，语义一致、结果相同。
//
// 同步策略（关键）：
//   两个槽组成严格双缓冲。Core1 在「算第 n 批」之前先 submit 第 n+1 批，
//   随后才 wait 第 n 批。此时 Core0 正在读 n+1，与 Core1 算 n 并行。
//   submit 内部**不做任何自旋**——槽的可用性由调用顺序保证：
//   head 与 tail 最多相差 SLOTS-1，所以 tail 指向的槽必定空闲。

#include "mm_prefetch.h"
#include "mm_backend.h"
#include <string.h>

// 判断是否为 ESP32 目标。
// 注意：arduino-cli 编译 .c 文件时不一定定义 ARDUINO_ARCH_ESP32
// （那个宏通常在 .ino 的 Arduino 预包含里）。ESP_PLATFORM 是 ESP-IDF 的宏，
// 在纯 .c 文件里也存在，因此两者取或，避免误判为 PC 模式。
#if defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32) || defined(ESP32)
#  include "freertos/FreeRTOS.h"
#  include "freertos/task.h"
#  define MMPF_USE_RTOS 1
#else
#  define MMPF_USE_RTOS 0
#endif

static void do_read(mm_pf_slot *slot) {
    if (slot->src_w && slot->w_len) memcpy(slot->w, slot->src_w, slot->w_len);
    if (slot->src_s && slot->s_len) memcpy(slot->s, slot->src_s, slot->s_len);
    __sync_synchronize();          // 内存屏障：先写数据再置 ready
    slot->ready = 1;
}

#if MMPF_USE_RTOS

static void mmpf_task(void *arg) {
    mm_pf_ctx *ctx = (mm_pf_ctx *)arg;
    while (ctx->running) {
        int did = 0;
        for (int i = 0; i < MMPF_SLOTS; i++) {
            mm_pf_slot *sl = &ctx->slot[i];
            if (sl->busy && !sl->ready) {
                do_read(sl);            // 顺序 memcpy，不随机跳
                sl->busy = 0;
                ctx->jobs_done++;
                did = 1;
            }
        }
        if (!did) vTaskDelay(1);        // 无活可干时让出 CPU
    }
    vTaskDelete(NULL);
}

int mmpf_init(mm_pf_ctx *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    for (int i = 0; i < MMPF_SLOTS; i++) {
        // 槽缓冲放 PSRAM（mmb_alloc 在 ESP32 上优先 PSRAM）
        ctx->slot[i].w = (uint8_t *)mmb_alloc(MMPF_SLOT_BYTES);
        ctx->slot[i].s = (uint8_t *)mmb_alloc(MMPF_SLOT_BYTES / 8);
        if (!ctx->slot[i].w || !ctx->slot[i].s) {
            mmb_log("[pf] slot %d alloc failed\n", i);
            return -1;
        }
    }
    ctx->running = 1;
    // Core 0，优先级 1（与 loopTask 同级，但 Core 0 上无竞争者）
    xTaskCreatePinnedToCore(mmpf_task, "mm_pf", 4096, ctx, 1, NULL, 0);
    mmb_log("[pf] ready: %d slots x %dKB on core 0\n",
            MMPF_SLOTS, MMPF_SLOT_BYTES / 1024);
    return 0;
}

void mmpf_deinit(mm_pf_ctx *ctx) {
    ctx->running = 0;
    vTaskDelay(3);
    for (int i = 0; i < MMPF_SLOTS; i++) {
        if (ctx->slot[i].w) { mmb_free(ctx->slot[i].w); ctx->slot[i].w = NULL; }
        if (ctx->slot[i].s) { mmb_free(ctx->slot[i].s); ctx->slot[i].s = NULL; }
    }
}

mm_pf_slot *mmpf_submit(mm_pf_ctx *ctx,
                        const uint8_t *src_w, const uint8_t *src_s,
                        uint32_t w_len, uint32_t s_len) {
    // 严格双缓冲前提下，tail 槽必然已消费完毕，无需等待
    mm_pf_slot *sl = &ctx->slot[ctx->tail];
    sl->src_w = src_w;
    sl->src_s = src_s;
    sl->w_len = w_len;
    sl->s_len = s_len;
    sl->ready = 0;
    __sync_synchronize();
    sl->busy  = 1;                 // 通知 Core0 开读
    ctx->tail = (ctx->tail + 1) % MMPF_SLOTS;
    return sl;
}

void mmpf_wait(mm_pf_ctx *ctx, mm_pf_slot *slot) {
    if (!slot) return;
    // 等待 Core0 完成。用忙等而非阻塞，因为预期等待时间极短
    // （Core0 与 Core1 并行工作，等到时通常已就绪）
    uint32_t spins = 0;
    while (!slot->ready) {
        if (++spins > 4000000u) {
            // 兜底：Core0 卡住或未启动，自己读，保证正确性
            mmb_log("[pf] timeout, sync fallback\n");
            do_read(slot);
            slot->busy = 0;
            ctx->jobs_wait++;
            break;
        }
    }
    __sync_synchronize();
    ctx->head = (ctx->head + 1) % MMPF_SLOTS;
}

#else  // ---------- PC：同步回退 ----------

int mmpf_init(mm_pf_ctx *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    for (int i = 0; i < MMPF_SLOTS; i++) {
        ctx->slot[i].w = (uint8_t *)mmb_alloc(MMPF_SLOT_BYTES);
        ctx->slot[i].s = (uint8_t *)mmb_alloc(MMPF_SLOT_BYTES / 8);
        if (!ctx->slot[i].w || !ctx->slot[i].s) return -1;
    }
    ctx->running = 0;
    mmb_log("[pf] PC sync mode (no RTOS, identical semantics)\n");
    return 0;
}

void mmpf_deinit(mm_pf_ctx *ctx) {
    for (int i = 0; i < MMPF_SLOTS; i++) {
        if (ctx->slot[i].w) { mmb_free(ctx->slot[i].w); ctx->slot[i].w = NULL; }
        if (ctx->slot[i].s) { mmb_free(ctx->slot[i].s); ctx->slot[i].s = NULL; }
    }
}

mm_pf_slot *mmpf_submit(mm_pf_ctx *ctx,
                        const uint8_t *src_w, const uint8_t *src_s,
                        uint32_t w_len, uint32_t s_len) {
    mm_pf_slot *sl = &ctx->slot[ctx->tail];
    sl->src_w = src_w;
    sl->src_s = src_s;
    sl->w_len = w_len;
    sl->s_len = s_len;
    sl->ready = 0;
    sl->busy  = 1;
    ctx->tail = (ctx->tail + 1) % MMPF_SLOTS;
    return sl;
}

void mmpf_wait(mm_pf_ctx *ctx, mm_pf_slot *slot) {
    if (!slot) return;
    do_read(slot);                 // 同步完成
    slot->busy = 0;
    ctx->jobs_done++;
    ctx->head = (ctx->head + 1) % MMPF_SLOTS;
}

#endif
