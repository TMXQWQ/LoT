#include "acpi.h"
#include "alloc.h"
#include "debug.h"
#include "eis.h"
#include "frame.h"
#include "gdt.h"
#include "heap.h"
#include "idt.h"
#include "interrupt.h"
#include "kernel.h"
#include "page.h"
#include "printk.h"
#include "stddef.h"
#include "tkm.h"
#include "tty.h"
#include "video.h"
#include <elf.h>
#include <stdint.h>
#include <stdlib.h>

/* Module Info */
#define Mod_Name               UxTK
#define __macro_to_str_impl(m) #m
#define __macro_to_str(m)      __macro_to_str_impl(m)

#define MI_NAME __macro_to_str(Mod_Name)
/* End Of Module Info */

kernel_info *_kinfo;
uintptr_t    module_init(void);

/* ---------- 导出符号表 ---------- */
// Export Symbols
#define EXPORT_COUNT 2
kpi_export_sym mm_exports[] = {
    {"alloc_frames", (uintptr_t)alloc_frames, STT_FUNC},
    {"free_frame",   (uintptr_t)free_frame,   STT_FUNC},
};

module_info mi = {
    .name         = MI_NAME,
    .init         = module_init,
    .version      = KPI_VERSION,
    .export_table = mm_exports,
    .export_count = EXPORT_COUNT,
    .dependencies = NULL,
    .dep_count    = 0,
};

uintptr_t module_init(void)
{
    plogk_info_stack[++plogk_info_ptr] = "UxTK";
    plogk("Start init Limine_on_TKernel module.\n");
    init_fpu(); // Initialize FPU/MMX
    init_sse(); // Initialize SSE/SSE2
    init_avx(); // Initialize AVX/AVX2
    page_init();
    init_gdt();
    init_idt();
    isr_registe_handle();
    acpi_init();
    init_frame();
    init_heap();
    video_init();
    // stdio.handler = tty_writer_handler;
    uint32_t *ptr = (uint32_t *)calloc(1, sizeof(uint32_t));
    if (!ptr) { panic("Error while initing heap. "); }
    *ptr = 0;
    free(ptr);
    plogk_info_ptr--;
    return 0;
}
module_info *_start(kernel_info *ki)
{
    _kinfo = ki;
    return (module_info *)&mi;
}
