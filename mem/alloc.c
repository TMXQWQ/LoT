#include "alloc.h"
#include "spin_lock.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h> // for memcpy, memset

/* -------------------- 配置与宏 -------------------- */

#define DEFAULT_ALIGNMENT 8 // 默认对齐字节数
#define ALIGN_UP(x, a)    (((x) + ((a) - 1)) & ~((a) - 1))

/* 块头部（仅包含 size_flags） */
typedef struct block_header {
        size_t size_flags; // 低 1 位：1=已分配，0=空闲；其余位为块总大小
} header_t;

/* 块尾部（仅存储总大小） */
typedef size_t footer_t;

/* 最小块大小：至少能容纳 头部 + 存储的块起始指针 + 尾部 + 1 字节用户数据，并向上对齐到默认对齐 */
#define MIN_DATA_SIZE  1
#define MIN_BLOCK_SIZE ALIGN_UP(sizeof(header_t) + sizeof(void *) + sizeof(footer_t) + MIN_DATA_SIZE, DEFAULT_ALIGNMENT)

/* 从块起始地址获取头部、尾部、用户数据起始地址的辅助宏 */
#define HEADER(ptr)       ((header_t *)(ptr))
#define FOOTER(ptr, size) ((footer_t *)((uint8_t *)(ptr) + (size) - sizeof(footer_t)))
#define USER_DATA(ptr)    ((uint8_t *)(ptr) + sizeof(header_t) + sizeof(void *)) // 未对齐时的基准

/* -------------------- 全局变量 -------------------- */

static uint8_t *heap_start       = NULL; // 堆起始地址
static uint8_t *heap_end         = NULL; // 堆结束地址（不含）
static int      heap_initialized = 0;    // 是否已初始化

/* 保护堆分配器的自旋锁 */
static spinlock_t heap_lock = {0, 0};

/* -------------------- 内部辅助函数 -------------------- */

/* 检查地址是否在堆范围内 */
static int is_in_heap(void *ptr)
{ return (heap_initialized && (uint8_t *)ptr >= heap_start && (uint8_t *)ptr < heap_end); }

/* 从用户数据指针获取块起始地址（通过读取其前 sizeof(void*) 字节） */
static void *get_block_start(void *user_ptr)
{
    if (user_ptr == NULL) return NULL;
    void *block_start = *(void **)((uint8_t *)user_ptr - sizeof(void *));
    // 验证该地址是否在堆内
    if (!is_in_heap(block_start)) return NULL;
    return block_start;
}

/* 获取块的总大小（去掉标志位） */
static size_t get_block_size(void *block_start)
{
    header_t *hdr = HEADER(block_start);
    return hdr->size_flags & ~(size_t)1;
}

/* 检查块是否已分配 */
static int is_allocated(void *block_start)
{
    header_t *hdr = HEADER(block_start);
    return (hdr->size_flags & 1) != 0;
}

/* 设置块的分配标志 */
static void set_allocated(void *block_start, int alloc)
{
    header_t *hdr = HEADER(block_start);
    if (alloc)
        hdr->size_flags |= 1;
    else
        hdr->size_flags &= ~(size_t)1;
}

/* 设置块大小（保留标志位） */
static void set_block_size(void *block_start, size_t size)
{
    header_t *hdr   = HEADER(block_start);
    hdr->size_flags = (hdr->size_flags & 1) | size;
}

/* 写入尾部 */
static void set_footer(void *block_start, size_t size)
{
    footer_t *ftr = FOOTER(block_start, size);
    *ftr          = size;
}

/* 向前合并：尝试合并前一个空闲块，返回合并后的块起始地址 */
static void *merge_prev(void *block_start)
{
    if (block_start == heap_start) return block_start; // 第一个块，无前驱

    // 读取前一个块的总大小（通过当前块的尾部之前的 size_t）
    size_t   prev_size  = *(footer_t *)((uint8_t *)block_start - sizeof(footer_t));
    uint8_t *prev_start = (uint8_t *)block_start - prev_size;

    if (prev_start < heap_start) return block_start; // 越界保护

    if (!is_allocated(prev_start)) {
        // 前一个块空闲，合并
        size_t curr_size = get_block_size(block_start);
        size_t new_size  = prev_size + curr_size;
        set_block_size(prev_start, new_size);
        set_footer(prev_start, new_size);
        return prev_start;
    }
    return block_start;
}

/* 向后合并：尝试合并后一个空闲块 */
static void *merge_next(void *block_start)
{
    size_t   curr_size  = get_block_size(block_start);
    uint8_t *next_start = (uint8_t *)block_start + curr_size;
    if (next_start >= heap_end) return block_start; // 已是最后一个块

    if (!is_allocated(next_start)) {
        size_t next_size = get_block_size(next_start);
        size_t new_size  = curr_size + next_size;
        set_block_size(block_start, new_size);
        set_footer(block_start, new_size);
    }
    return block_start;
}

/* 合并前后空闲块（free 后调用） */
static void *merge_both(void *block_start)
{
    block_start = merge_prev(block_start);
    block_start = merge_next(block_start);
    return block_start;
}

/* 分割块：将空闲块 split 为分配块和剩余空闲块 */
static void split_block(void *block_start, size_t needed_size)
{
    size_t total_size  = get_block_size(block_start);
    size_t remain_size = total_size - needed_size;

    if (remain_size >= MIN_BLOCK_SIZE) {
        // 设置分配块
        set_block_size(block_start, needed_size);
        set_footer(block_start, needed_size);
        set_allocated(block_start, 1);

        // 设置剩余空闲块
        void *remain_start = (uint8_t *)block_start + needed_size;
        set_block_size(remain_start, remain_size);
        set_footer(remain_start, remain_size);
        set_allocated(remain_start, 0);
    } else {
        // 剩余太小，不分割，整个分配
        set_block_size(block_start, total_size);
        set_footer(block_start, total_size);
        set_allocated(block_start, 1);
    }
}

/* 核心分配函数：分配 size 字节，对齐到 alignment */
static void *alloc_base(size_t size, size_t alignment)
{
    if (!heap_initialized) return NULL;
    if (size == 0) return NULL;

    // 确保对齐值是 2 的幂且不小于默认对齐
    if (alignment < DEFAULT_ALIGNMENT) alignment = DEFAULT_ALIGNMENT;
    if ((alignment & (alignment - 1)) != 0) return NULL; // 非 2 的幂

    // 实际需要的用户数据大小（对齐到 alignment 以便后续使用）
    size_t user_size = size;

    // 遍历所有块（隐式链表）
    uint8_t *cur = heap_start;
    while (cur < heap_end) {
        size_t cur_size = get_block_size(cur);
        if (cur_size == 0) break; // 异常保护

        if (!is_allocated(cur)) {
            // 计算在当前块中，用户数据起始地址需要多少 padding 才能对齐到 alignment
            uintptr_t base_addr    = (uintptr_t)cur + sizeof(header_t) + sizeof(void *);
            size_t    padding      = (alignment - (base_addr % alignment)) % alignment;
            size_t    needed_total = sizeof(header_t) + sizeof(void *) + padding + user_size + sizeof(footer_t);
            // 确保 needed_total 按默认对齐向上对齐，便于后续合并
            needed_total = ALIGN_UP(needed_total, DEFAULT_ALIGNMENT);

            if (cur_size >= needed_total) {
                // 分割并分配
                split_block(cur, needed_total);
                // 返回的用户数据起始地址
                uint8_t *user_ptr = (uint8_t *)cur + sizeof(header_t) + sizeof(void *) + padding;
                // 在用户数据前存储块起始地址（供 free 使用）
                *(void **)(user_ptr - sizeof(void *)) = cur;
                // 将用户数据区清零（非必须，但可靠）
                // memset(user_ptr, 0, user_size);
                return (void *)user_ptr;
            }
        }
        // 跳到下一个块
        cur = (uint8_t *)cur + cur_size;
    }
    return NULL; // 无足够空间
}

/* -------------------- 对外接口实现 -------------------- */

/* [FIX] heap_init: 修正未初始化头部和地址对齐溢出问题 */
int heap_init(uint8_t *address, size_t size)
{
    if (address == NULL || size < MIN_BLOCK_SIZE) return -1;

    // 将起始地址向上对齐到默认对齐
    uint8_t  *start  = (uint8_t *)ALIGN_UP((uintptr_t)address, DEFAULT_ALIGNMENT);
    ptrdiff_t offset = start - address;      // 偏移量（有符号）
    if (offset < 0 || (size_t)offset > size) // 若偏移超过总大小，则无法初始化
        return -1;

    size_t adjusted_size = size - (size_t)offset;
    adjusted_size        = (adjusted_size / DEFAULT_ALIGNMENT) * DEFAULT_ALIGNMENT;

    if (adjusted_size < MIN_BLOCK_SIZE) return -1;

    heap_start       = start;
    heap_end         = start + adjusted_size;
    heap_initialized = 1;

    // 【修复】直接写入干净的头部，低位默认为 0（空闲）
    header_t *hdr   = HEADER(heap_start);
    hdr->size_flags = adjusted_size; // 低位为 0，表示空闲
    set_footer(heap_start, adjusted_size);
    // 无需调用 set_allocated，因为低位已是 0

    return 0;
}

/* ---------- 内部不加锁实现（供加锁包装调用） ---------- */

static void *malloc_unlocked(size_t size)
{ return alloc_base(size, DEFAULT_ALIGNMENT); }

static void *aligned_alloc_unlocked(size_t alignment, size_t size)
{
    if (size == 0) return NULL;
    return alloc_base(size, alignment);
}

static void free_unlocked(void *ptr)
{
    if (ptr == NULL) return;
    if (!heap_initialized) return;

    void *block_start = get_block_start(ptr);
    if (block_start == NULL) return;

    if (!is_allocated(block_start)) return;
    if ((uint8_t *)ptr < (uint8_t *)block_start + sizeof(header_t) + sizeof(void *)) return;

    set_allocated(block_start, 0);
    merge_both(block_start);
}

static void *realloc_unlocked(void *ptr, size_t new_size)
{
    if (ptr == NULL) return malloc_unlocked(new_size);
    if (new_size == 0) {
        free_unlocked(ptr);
        return NULL;
    }
    if (!heap_initialized) return NULL;

    void *block_start = get_block_start(ptr);
    if (block_start == NULL) return NULL;
    if (!is_allocated(block_start)) return NULL;

    size_t cur_size = get_block_size(block_start);
    size_t offset = (uint8_t *)ptr - (uint8_t *)block_start;
    size_t usable = cur_size - offset - sizeof(footer_t);

    if (new_size <= usable) return ptr;

    uint8_t *next_start = (uint8_t *)block_start + cur_size;
    if (next_start < heap_end && !is_allocated(next_start)) {
        size_t next_size = get_block_size(next_start);
        size_t combined  = cur_size + next_size;
        size_t new_usable = combined - offset - sizeof(footer_t);
        if (new_usable >= new_size) {
            set_block_size(block_start, combined);
            set_footer(block_start, combined);
            set_allocated(block_start, 1);
            return ptr;
        }
    }

    void *new_ptr = malloc_unlocked(new_size);
    if (new_ptr == NULL) return NULL;

    size_t copy_size = (usable < new_size) ? usable : new_size;
    memcpy(new_ptr, ptr, copy_size);

    free_unlocked(ptr);
    return new_ptr;
}

static size_t usable_size_unlocked(void *ptr)
{
    if (ptr == NULL) return 0;
    if (!heap_initialized) return 0;

    void *block_start = get_block_start(ptr);
    if (block_start == NULL) return 0;
    if (!is_allocated(block_start)) return 0;

    size_t cur_size = get_block_size(block_start);
    size_t offset   = (uint8_t *)ptr - (uint8_t *)block_start;
    return cur_size - offset - sizeof(footer_t);
}

/* ---------- 公开加锁包装 ---------- */

void *malloc(size_t size)
{
    spin_lock(&heap_lock);
    void *p = malloc_unlocked(size);
    spin_unlock(&heap_lock);
    return p;
}

void *aligned_alloc(size_t alignment, size_t size)
{
    spin_lock(&heap_lock);
    void *p = aligned_alloc_unlocked(alignment, size);
    spin_unlock(&heap_lock);
    return p;
}

void free(void *ptr)
{
    spin_lock(&heap_lock);
    free_unlocked(ptr);
    spin_unlock(&heap_lock);
}

void *realloc(void *ptr, size_t new_size)
{
    spin_lock(&heap_lock);
    void *p = realloc_unlocked(ptr, new_size);
    spin_unlock(&heap_lock);
    return p;
}

size_t usable_size(void *ptr)
{
    spin_lock(&heap_lock);
    size_t sz = usable_size_unlocked(ptr);
    spin_unlock(&heap_lock);
    return sz;
}