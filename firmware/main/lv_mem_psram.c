/* LVGL heap in PSRAM. With the C-library allocator every small LVGL object (most of them) landed in
 * internal RAM, which Wi-Fi and TLS need: the 0.5.0 UI used ~40 KB more of it and the board could no
 * longer connect. Selected by CONFIG_LV_USE_CUSTOM_MALLOC. */
#include "lvgl.h"
#include "esp_heap_caps.h"

#define CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

void lv_mem_init(void) {}
void lv_mem_deinit(void) {}
lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes) { LV_UNUSED(mem); LV_UNUSED(bytes); return NULL; }
void lv_mem_remove_pool(lv_mem_pool_t pool) { LV_UNUSED(pool); }
void *lv_malloc_core(size_t size) { return heap_caps_malloc(size, CAPS); }
void *lv_realloc_core(void *p, size_t new_size) { return heap_caps_realloc(p, new_size, CAPS); }
void lv_free_core(void *p) { heap_caps_free(p); }
void lv_mem_monitor_core(lv_mem_monitor_t *mon)
{
    multi_heap_info_t i;
    heap_caps_get_info(&i, CAPS);
    mon->total_size = i.total_free_bytes + i.total_allocated_bytes;
    mon->free_size = i.total_free_bytes;
    mon->free_biggest_size = i.largest_free_block;
    mon->used_pct = mon->total_size ? 100 - (uint8_t)(100ULL * i.total_free_bytes / mon->total_size) : 0;
}
lv_result_t lv_mem_test_core(void) { return LV_RESULT_OK; }
