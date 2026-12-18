// SPDX-License-Identifier: GPL-2.0-only
/*
 * Linux memory allocation from one block of identity-mapped RAM.
 *
 * Every page has a real struct page, because mt76, skbuffs and page_pool keep
 * state there. Small blocks come from per-size free lists.
 */
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/percpu.h>
#include <linux/vmalloc.h>
#include <linux/dma-mapping.h>
#include "host.h"

#define SMALLEST 5 /* 32 bytes */
#define LARGEST 11 /* 2 KiB */

enum page_use { FREE, SMALL, LARGE, PAGES, INSIDE };

struct page_record {
	u8 use;
	u8 shift; /* SMALL: log2 of the block size */
	u32 count; /* LARGE and PAGES: pages in this allocation */
};

struct free_block {
	struct free_block *next;
};

struct kmem_cache {
	unsigned int size;
	void (*constructor)(void *);
};

unsigned long page_offset_base, vmemmap_base, phys_base;
kmem_buckets kmalloc_caches[NR_KMALLOC_TYPES];

static struct page_record *records;
static unsigned long first_frame, frames, next_frame, frames_used, most_used;
static struct free_block *free_blocks[LARGEST + 1];

void memory_start(void)
{
	unsigned long total = host.memory_bytes >> PAGE_SHIFT;
	unsigned long overhead = total * (sizeof(struct page) + sizeof(*records));
	unsigned long reserved = DIV_ROUND_UP(overhead, PAGE_SIZE);

	memset((void *)host.memory, 0, reserved << PAGE_SHIFT);
	records = (void *)(host.memory + total * sizeof(struct page));
	first_frame = (host.memory >> PAGE_SHIFT) + reserved;
	frames = total - reserved;
	/* Physical and virtual addresses are the same. */
	vmemmap_base = host.memory - first_frame * sizeof(struct page);
}

static struct page_record *record_of(const void *address)
{
	unsigned long frame = (unsigned long)address >> PAGE_SHIFT;

	if (frame < first_frame || frame >= first_frame + frames)
		linux_stop("Memory %px was not allocated by Linux", address);
	return &records[frame - first_frame];
}

static void *take_pages(unsigned long count, unsigned long align, enum page_use use)
{
	for (int pass = 0; pass < 2; pass++) {
		unsigned long start = pass ? 0 : next_frame;

		while (start + count <= frames) {
			unsigned long run = 0;

			start = ALIGN(first_frame + start, align) - first_frame;
			if (start + count > frames)
				break;
			while (run < count && records[start + run].use == FREE)
				run++;
			if (run == count) {
				struct page *pages = pfn_to_page(first_frame + start);

				memset(pages, 0, count * sizeof(*pages));
				for (unsigned long i = 0; i < count; i++)
					records[start + i].use = i ? INSIDE : use;
				records[start].count = count;
				next_frame = start + count;
				frames_used += count;
				most_used = max(most_used, frames_used);
				return (void *)((first_frame + start) << PAGE_SHIFT);
			}
			start += run + 1;
		}
	}
	linux_log("Linux Wi-Fi is out of memory: %lu pages wanted, %lu of %lu used",
		  count, frames_used, frames);
	return NULL;
}

static void give_pages(struct page_record *record)
{
	unsigned long count = record->count;

	frames_used -= count;
	for (unsigned long i = 0; i < count; i++)
		record[i].use = FREE;
	record->count = 0;
}

static void *allocate(size_t size, gfp_t flags)
{
	void *block;

	if (!size)
		return ZERO_SIZE_PTR;
	if (size > 1UL << LARGEST) {
		unsigned long count = DIV_ROUND_UP(size, PAGE_SIZE);

		block = take_pages(count, 1, LARGE);
	} else {
		int shift = max_t(int, SMALLEST, order_base_2(size));

		if (!free_blocks[shift]) {
			u8 *page = take_pages(1, 1, SMALL);

			if (!page)
				return NULL;
			record_of(page)->shift = shift;
			for (unsigned long i = 0; i < PAGE_SIZE; i += 1UL << shift) {
				struct free_block *entry = (void *)(page + i);

				entry->next = free_blocks[shift];
				free_blocks[shift] = entry;
			}
		}
		block = free_blocks[shift];
		free_blocks[shift] = free_blocks[shift]->next;
	}
	if (block && (flags & __GFP_ZERO))
		memset(block, 0, size);
	return block;
}

bool gfp_pfmemalloc_allowed(gfp_t flags)
{
	return false;
}

void kfree(const void *block)
{
	struct page_record *record;

	if (ZERO_OR_NULL_PTR(block))
		return;
	record = record_of(block);
	if (record->use == LARGE && PAGE_ALIGNED(block)) {
		give_pages(record);
	} else if (record->use == SMALL &&
		   IS_ALIGNED((unsigned long)block, 1UL << record->shift)) {
		struct free_block *entry = (void *)block;

		entry->next = free_blocks[record->shift];
		free_blocks[record->shift] = entry;
	} else {
		linux_stop("kfree of %px, which is not an allocated block", block);
	}
}

size_t ksize(const void *block)
{
	struct page_record *record;

	if (ZERO_OR_NULL_PTR(block))
		return 0;
	record = record_of(block);
	if (record->use == SMALL)
		return 1UL << record->shift;
	if (record->use == LARGE)
		return (size_t)record->count << PAGE_SHIFT;
	linux_stop("ksize of %px, which is not an allocated block", block);
}

size_t kmalloc_size_roundup(size_t size)
{
	if (!size)
		return 0;
	if (size > 1UL << LARGEST)
		return PAGE_ALIGN(size);
	return 1UL << max_t(int, SMALLEST, order_base_2(size));
}

void *__kmalloc_noprof(size_t size, gfp_t flags)
{
	return allocate(size, flags);
}

void *__kmalloc_node_noprof(DECL_BUCKET_PARAMS(size, b), gfp_t flags, int node)
{
	return allocate(size, flags);
}

void *__kmalloc_node_track_caller_noprof(DECL_BUCKET_PARAMS(size, b), gfp_t flags,
					 int node, unsigned long caller)
{
	return allocate(size, flags);
}

void *__kmalloc_large_noprof(size_t size, gfp_t flags)
{
	return allocate(size, flags);
}

void *__kmalloc_large_node_noprof(size_t size, gfp_t flags, int node)
{
	return allocate(size, flags);
}

void *__kmalloc_cache_noprof(struct kmem_cache *cache, gfp_t flags, size_t size)
{
	return allocate(size, flags);
}

void *__kmalloc_cache_node_noprof(struct kmem_cache *cache, gfp_t flags, int node,
				  size_t size)
{
	return allocate(size, flags);
}

void *__kvmalloc_node_noprof(DECL_BUCKET_PARAMS(size, b), gfp_t flags, int node)
{
	return allocate(size, flags);
}

void *vzalloc_noprof(unsigned long size)
{
	return allocate(size, __GFP_ZERO);
}

void kvfree(const void *block)
{
	kfree(block);
}

void vfree(const void *block)
{
	kfree(block);
}

void kfree_sensitive(const void *block)
{
	memzero_explicit((void *)block, ksize(block));
	kfree(block);
}

void *krealloc_noprof(const void *old, size_t size, gfp_t flags)
{
	size_t had = ksize(old);
	void *block;

	if (!size) {
		kfree(old);
		return ZERO_SIZE_PTR;
	}
	block = allocate(size, flags);
	if (block && had) {
		memcpy(block, old, min(had, size));
		kfree(old);
	}
	return block;
}

void *kmemdup_noprof(const void *source, size_t size, gfp_t flags)
{
	void *block = allocate(size, flags);

	if (block)
		memcpy(block, source, size);
	return block;
}

void *kmemdup_array(const void *source, size_t count, size_t size, gfp_t flags)
{
	return kmemdup_noprof(source, size_mul(size, count), flags);
}

char *kstrdup(const char *text, gfp_t flags)
{
	return text ? kmemdup_noprof(text, strlen(text) + 1, flags) : NULL;
}

bool is_vmalloc_addr(const void *address)
{
	return false; /* All memory here is contiguous. */
}

struct kmem_cache *__kmem_cache_create_args(const char *name, unsigned int size,
					    struct kmem_cache_args *arguments,
					    slab_flags_t flags)
{
	struct kmem_cache *cache = allocate(sizeof(*cache), __GFP_ZERO);

	if (!cache)
		return NULL;
	if (arguments->align > size)
		size = arguments->align;
	cache->size = size;
	cache->constructor = arguments->ctor;
	return cache;
}

unsigned int kmem_cache_size(struct kmem_cache *cache)
{
	return cache->size;
}

void *kmem_cache_alloc_noprof(struct kmem_cache *cache, gfp_t flags)
{
	void *block = allocate(cache->size, flags);

	if (block && cache->constructor)
		cache->constructor(block);
	return block;
}

void *kmem_cache_alloc_lru_noprof(struct kmem_cache *cache, struct list_lru *lru,
				  gfp_t flags)
{
	return kmem_cache_alloc_noprof(cache, flags);
}

void *kmem_cache_alloc_node_noprof(struct kmem_cache *cache, gfp_t flags, int node)
{
	return kmem_cache_alloc_noprof(cache, flags);
}

int kmem_cache_alloc_bulk_noprof(struct kmem_cache *cache, gfp_t flags, size_t count,
				 void **blocks)
{
	for (size_t i = 0; i < count; i++) {
		blocks[i] = kmem_cache_alloc_noprof(cache, flags);
		if (!blocks[i]) {
			while (i)
				kfree(blocks[--i]);
			return 0;
		}
	}
	return count;
}

void kmem_cache_free(struct kmem_cache *cache, void *block)
{
	kfree(block);
}

void kmem_cache_free_bulk(struct kmem_cache *cache, size_t count, void **blocks)
{
	for (size_t i = 0; i < count; i++)
		kfree(blocks[i]);
}

/* Processor-local data needs no per-processor copies here. */
void __percpu *pcpu_alloc_noprof(size_t size, size_t align, bool reserved, gfp_t flags)
{
	return (void __percpu *)allocate(max(size, align), flags | __GFP_ZERO);
}

void free_percpu(void __percpu *block)
{
	kfree((void __force *)block);
}

/* Pages */

struct page *__alloc_pages_noprof(gfp_t flags, unsigned int order, int node,
				  nodemask_t *nodes)
{
	unsigned long count = 1UL << order;
	void *memory = take_pages(count, count, PAGES);
	struct page *page;

	if (!memory)
		return NULL;
	if (flags & __GFP_ZERO)
		memset(memory, 0, count << PAGE_SHIFT);
	page = virt_to_page(memory);
	set_page_count(page, 1);
	if (order && (flags & __GFP_COMP)) {
		struct folio *folio = (struct folio *)page;

		__SetPageHead(page);
		for (unsigned long i = 1; i < count; i++)
			set_compound_head(page + i, page);
		folio->_flags_1 = (folio->_flags_1 & ~0xffUL) | order;
		folio->_folio_nr_pages = count;
	}
	return page;
}

unsigned long alloc_pages_bulk_noprof(gfp_t flags, int node, nodemask_t *nodes,
				      int count, struct list_head *list,
				      struct page **pages)
{
	int filled = 0;

	if (list)
		linux_stop("Bulk page allocation into a list is not provided");
	for (; filled < count; filled++) {
		if (pages[filled])
			continue;
		pages[filled] = __alloc_pages_noprof(flags, 0, node, nodes);
		if (!pages[filled])
			break;
	}
	return filled;
}

static void free_page_block(struct page *page)
{
	struct page_record *record = record_of(page_address(page));

	if (record->use != PAGES)
		linux_stop("Page %px freed twice or never allocated", page_address(page));
	give_pages(record);
}

void __folio_put(struct folio *folio)
{
	free_page_block(&folio->page);
}

void __free_pages(struct page *page, unsigned int order)
{
	if (put_page_testzero(page))
		free_page_block(page);
}

unsigned long get_free_pages_noprof(gfp_t flags, unsigned int order)
{
	struct page *page = __alloc_pages_noprof(flags, order, 0, NULL);

	return page ? (unsigned long)page_address(page) : 0;
}

void free_pages(unsigned long address, unsigned int order)
{
	if (address)
		__free_pages(virt_to_page((void *)address), order);
}

/* Give each fragment its own page instead of sharing one. */
void *__page_frag_alloc_align(struct page_frag_cache *cache, unsigned int size,
			      gfp_t flags, unsigned int align_mask)
{
	struct page *page = __alloc_pages_noprof(flags | __GFP_COMP, get_order(size),
						 0, NULL);

	return page ? page_address(page) : NULL;
}

void page_frag_free(void *address)
{
	struct page *page = virt_to_head_page(address);

	if (put_page_testzero(page))
		free_page_block(page);
}

/* DMA. PCIe devices see the processor's caches, and addresses are physical. */

dma_addr_t dma_map_page_attrs(struct device *dev, struct page *page, size_t offset,
			      size_t size, enum dma_data_direction direction,
			      unsigned long attributes)
{
	return page_to_phys(page) + offset;
}

void dma_unmap_page_attrs(struct device *dev, dma_addr_t address, size_t size,
			  enum dma_data_direction direction, unsigned long attributes)
{
}

void __dma_sync_single_for_cpu(struct device *dev, dma_addr_t address, size_t size,
			       enum dma_data_direction direction)
{
	barrier();
}

void __dma_sync_single_for_device(struct device *dev, dma_addr_t address, size_t size,
				  enum dma_data_direction direction)
{
	wmb();
}

int dma_set_mask(struct device *dev, u64 mask)
{
	return host.memory + host.memory_bytes - 1 > mask ? -EIO : 0;
}

void *dmam_alloc_attrs(struct device *dev, size_t size, dma_addr_t *address,
		       gfp_t flags, unsigned long attributes)
{
	void *block = take_pages(DIV_ROUND_UP(size, PAGE_SIZE), 1, LARGE);

	if (block) {
		memset(block, 0, size);
		*address = virt_to_phys(block);
	}
	return block;
}

void memory_report(void)
{
	linux_log("Linux Wi-Fi memory: %lu KiB used, %lu KiB at most, %lu KiB available",
		  frames_used * 4, most_used * 4, frames * 4);
}
