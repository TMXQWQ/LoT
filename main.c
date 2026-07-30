#include "acpi.h"
#include "frame.h"
#include "gdt.h"
#include "heap.h"
#include "idt.h"
#include "kernel.h"
#include "page.h"
#include "printk.h"
#include "tkm.h"
#include <elf.h>
#include <stdint.h>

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
    init_gdt();
    init_idt();
    acpi_init();
    page_init();
    init_frame();
    init_heap();
    plogk_info_ptr--;
    return 0;
}
module_info *_start(kernel_info *ki)
{
    _kinfo = ki;
    return (module_info *)&mi;
}
