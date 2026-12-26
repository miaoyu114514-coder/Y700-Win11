/*
 * Native Windows ARM64 kernel backend for Mesa Turnip talking to Y700A830.sys (\\.\Y700A830, NativeAdrenoABI v2).
 * Ported from tu_knl_darwin.cc (UniXNU) to Win32 CreateFileW / DeviceIoControl.
 * SPDX-License-Identifier: MIT
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "NativeAdrenoABI.h"

#include "util/os_time.h"
#include "util/u_atomic.h"
#include "util/rb_tree.h"
#include "util/timespec.h"
#include "util/u_debug.h"
#include "util/u_vector.h"
#include "vk_util.h"

#include "tu_cmd_buffer.h"
#include "tu_cs.h"
#include "tu_device.h"
#include "tu_dynamic_rendering.h"
#include "tu_knl.h"
#include "tu_queue.h"
#include "tu_rmv.h"

#define IOCTL_Y700_A830(m) (((0x22u) << 16) | ((0x800u + (m)) << 2))

#define Y7_OK      0
#define Y7_TIMEOUT 1
#define Y7_BUSY    2
#define Y7_ERR     -1

static struct {
   HANDLE conn;
   bool open;
   pthread_mutex_t lock;
   uint32_t inflight[8];
   unsigned inflight_count;
   uint32_t last_fence;
   NativeAdrenoAbiDeviceInfo info;
   NativeAdrenoAbiParams params;
} y7 = { .conn = INVALID_HANDLE_VALUE, .open = false, .lock = PTHREAD_MUTEX_INITIALIZER };

struct y7_retired_bo {
   uint64_t handle, iova, size;
   void *mapping;
   uint32_t token, fence;
   bool cacheable, read_only;
};

struct y7_cached_bo {
   uint64_t handle, iova, size, stamp;
   void *mapping;
   uint32_t token;
   bool read_only;
};

struct y7_va_hole {
   struct rb_node by_address, by_size;
   uint64_t start, size;
};

struct y7_va {
   struct rb_tree address, size;
   bool seeded;
   uint64_t holes, allocs, frees, merges, used;
};

struct y7_retire_state {
   pthread_mutex_t lock;
   struct y7_retired_bo *entries;
   unsigned capacity, head, count;
   VkResult failure;
   uint64_t enqueued, reaped;
   struct y7_cached_bo *cache;
   unsigned cache_count, cache_capacity;
   uint64_t cache_bytes, cache_stamp;
   struct y7_va va;
};

static int
y7_call(uint32_t method, const void *in, size_t in_size, void *out, size_t out_size)
{
   if (y7.conn == INVALID_HANDLE_VALUE)
      return Y7_ERR;
   DWORD returned = 0;
   BOOL ok = DeviceIoControl(y7.conn, IOCTL_Y700_A830(method),
                             (LPVOID)in, (DWORD)in_size,
                             out, (DWORD)out_size, &returned, NULL);
   if (ok)
      return Y7_OK;
   DWORD err = GetLastError();
   if (err == ERROR_SEM_TIMEOUT || err == WAIT_TIMEOUT)
      return Y7_TIMEOUT;
   if (err == ERROR_BUSY)
      return Y7_BUSY;
   return Y7_ERR;
}

static VkResult
y7_open_connection(struct tu_instance *instance)
{
   HANDLE h = CreateFileW(L"\\\\.\\Y700A830", GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL, NULL);
   if (h == INVALID_HANDLE_VALUE)
      return VK_ERROR_INCOMPATIBLE_DRIVER;

   y7.conn = h;
   memset(&y7.params, 0, sizeof(y7.params));
   y7.params.abi_version = NativeAdrenoAbiVersion;
   int rc = y7_call(NativeAdrenoMethodQuery, &y7.params, sizeof(y7.params),
                    &y7.params, sizeof(y7.params));
   if (rc == Y7_OK && y7.params.abi_version != NativeAdrenoAbiVersion)
      rc = Y7_ERR;
   if (rc == Y7_OK) {
      memset(&y7.info, 0, sizeof(y7.info));
      rc = y7_call(NativeAdrenoMethodGetDeviceInfo, NULL, 0, &y7.info, sizeof(y7.info));
   }
   if (rc != Y7_OK) {
      CloseHandle(y7.conn);
      y7.conn = INVALID_HANDLE_VALUE;
      return vk_startup_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,
                               "Y700A830 query failed (rc=%d, err=%lu)", rc, GetLastError());
   }
   y7.open = true;
   y7.inflight_count = 0;
   y7.last_fence = 0;
   return VK_SUCCESS;
}

static void
y7_close_connection(void)
{
   if (y7.open && y7.conn != INVALID_HANDLE_VALUE) {
      CloseHandle(y7.conn);
      y7.conn = INVALID_HANDLE_VALUE;
      y7.open = false;
   }
}

static VkResult
y7_wait_fence_raw(struct tu_device *dev, uint32_t fence, uint64_t abs_timeout_ns)
{
   for (;;) {
      uint64_t now = os_time_get_nano();
      uint64_t slice = 100000000ULL; /* 100 ms */
      if (abs_timeout_ns != UINT64_MAX)
         slice = abs_timeout_ns > now ? MIN2(abs_timeout_ns - now, slice) : 0;
      NativeAdrenoAbiWaitFence req = {.fence = fence, .timeout_ns = slice};
      int rc = y7_call(NativeAdrenoMethodWaitFence, &req, sizeof(req), NULL, 0);
      if (rc == Y7_OK)
         return VK_SUCCESS;
      if (rc != Y7_TIMEOUT)
         return vk_device_set_lost(&dev->vk, "wait fence failed (rc=%d, err=%lu)", rc, GetLastError());
      if (slice == 0)
         return VK_TIMEOUT;
      if (abs_timeout_ns != UINT64_MAX && os_time_get_nano() >= abs_timeout_ns)
         return VK_TIMEOUT;
   }
}

static VkResult y7_collect_retired(struct tu_device *dev);

static VkResult
y7_wait_fence_locked_free(struct tu_device *dev, uint32_t fence, uint64_t abs_timeout_ns)
{
   VkResult result = y7_wait_fence_raw(dev, fence, abs_timeout_ns);
   return result == VK_SUCCESS ? y7_collect_retired(dev) : result;
}

static VkResult
y7_queue_wait_fence(struct tu_queue *queue, uint32_t fence, uint64_t timeout_ns)
{
   uint64_t abs = timeout_ns == UINT64_MAX ? UINT64_MAX : os_time_get_nano() + timeout_ns;
   return y7_wait_fence_locked_free(queue->device, fence, abs);
}

static int
y7_submitqueue_new(struct tu_device *dev, struct tu_queue *queue)
{
   queue->msm_queue_id = 0;
   return 0;
}

static void
y7_submitqueue_close(struct tu_device *dev, struct tu_queue *queue)
{
}

/* ---- GPU VA allocator (red-black trees over free holes) ---- */

static int
y7_va_cmp_address(const struct rb_node *a, const struct rb_node *b)
{
   const struct y7_va_hole *x = rb_node_data(struct y7_va_hole, a, by_address);
   const struct y7_va_hole *y = rb_node_data(struct y7_va_hole, b, by_address);
   return x->start > y->start ? -1 : x->start < y->start ? 1 : 0;
}

static int
y7_va_cmp_size(const struct rb_node *a, const struct rb_node *b)
{
   const struct y7_va_hole *x = rb_node_data(struct y7_va_hole, a, by_size);
   const struct y7_va_hole *y = rb_node_data(struct y7_va_hole, b, by_size);
   if (x->size != y->size)
      return x->size > y->size ? -1 : 1;
   return x->start > y->start ? -1 : x->start < y->start ? 1 : 0;
}

static struct y7_va_hole *
y7_va_smallest_fit(struct y7_va *va, uint64_t size)
{
   struct rb_node *best = NULL;
   for (struct rb_node *x = va->size.root; x;) {
      if (rb_node_data(struct y7_va_hole, x, by_size)->size >= size) {
         best = x;
         x = x->left;
      } else {
         x = x->right;
      }
   }
   return best ? rb_node_data(struct y7_va_hole, best, by_size) : NULL;
}

static struct y7_va_hole *
y7_va_hole_at_or_below(struct y7_va *va, uint64_t address)
{
   struct rb_node *best = NULL;
   for (struct rb_node *x = va->address.root; x;) {
      if (rb_node_data(struct y7_va_hole, x, by_address)->start <= address) {
         best = x;
         x = x->right;
      } else {
         x = x->left;
      }
   }
   return best ? rb_node_data(struct y7_va_hole, best, by_address) : NULL;
}

static bool
y7_va_add(struct y7_va *va, uint64_t start, uint64_t size)
{
   if (!size)
      return true;
   struct y7_va_hole *hole = (struct y7_va_hole *)calloc(1, sizeof(*hole));
   if (!hole)
      return false;
   hole->start = start;
   hole->size = size;
   rb_tree_insert(&va->address, &hole->by_address, y7_va_cmp_address);
   rb_tree_insert(&va->size, &hole->by_size, y7_va_cmp_size);
   ++va->holes;
   return true;
}

static void
y7_va_del(struct y7_va *va, struct y7_va_hole *hole)
{
   rb_tree_remove(&va->address, &hole->by_address);
   rb_tree_remove(&va->size, &hole->by_size);
   --va->holes;
   free(hole);
}

static void
y7_va_carve(struct y7_va *va, struct y7_va_hole *hole, uint64_t at, uint64_t size)
{
   const uint64_t begin = hole->start, end = hole->start + hole->size;
   y7_va_del(va, hole);
   y7_va_add(va, begin, at - begin);
   y7_va_add(va, at + size, end - (at + size));
   ++va->allocs;
   va->used += size;
}

static uint64_t
y7_va_alloc(struct y7_va *va, uint64_t size, uint64_t alignment, bool high)
{
   if (!size || !alignment || (alignment & (alignment - 1)))
      return 0;
   struct y7_va_hole *hole = y7_va_smallest_fit(va, size);
   while (hole) {
      const uint64_t end = hole->start + hole->size;
      uint64_t at;
      bool fits;
      if (high) {
         at = (end - size) & ~(alignment - 1);
         fits = at >= hole->start;
      } else {
         at = (hole->start + alignment - 1) & ~(alignment - 1);
         fits = at >= hole->start && at <= end && end - at >= size;
      }
      if (fits) {
         y7_va_carve(va, hole, at, size);
         return at;
      }
      struct rb_node *next = rb_node_next(&hole->by_size);
      hole = next ? rb_node_data(struct y7_va_hole, next, by_size) : NULL;
   }
   return 0;
}

static bool
y7_va_alloc_at(struct y7_va *va, uint64_t address, uint64_t size)
{
   struct y7_va_hole *hole = y7_va_hole_at_or_below(va, address);
   if (!size || !hole || address - hole->start >= hole->size || hole->start + hole->size - address < size)
      return false;
   y7_va_carve(va, hole, address, size);
   return true;
}

static void
y7_va_free(struct y7_va *va, uint64_t address, uint64_t size)
{
   if (!size)
      return;
   struct y7_va_hole *below = y7_va_hole_at_or_below(va, address);
   struct rb_node *after = below ? rb_node_next(&below->by_address) : rb_tree_first(&va->address);
   struct y7_va_hole *above = after ? rb_node_data(struct y7_va_hole, after, by_address) : NULL;
   if ((below && below->start + below->size > address) || (above && above->start < address + size))
      return;
   uint64_t begin = address, end = address + size;
   if (below && below->start + below->size == address) {
      begin = below->start;
      y7_va_del(va, below);
      ++va->merges;
   }
   if (above && above->start == end) {
      end = above->start + above->size;
      y7_va_del(va, above);
      ++va->merges;
   }
   y7_va_add(va, begin, end - begin);
   ++va->frees;
   va->used -= size;
}

static VkResult
y7_allocate_iova(struct tu_device *dev, uint64_t size, uint64_t align, uint64_t client_iova,
                 enum tu_bo_alloc_flags flags, uint64_t *iova)
{
   struct y7_va *va = &((struct y7_retire_state *)dev->darwin_retire)->va;
   uint64_t real_align = align > 4096 ? align : 4096;
   *iova = 0;
   mtx_lock(&dev->vma_mutex);
   if (!va->seeded) {
      va->seeded = true;
      y7_va_add(va, dev->physical_device->va_start, dev->physical_device->va_size);
   }
   if (flags & TU_BO_ALLOC_REPLAYABLE) {
      if (client_iova) {
         if (y7_va_alloc_at(va, client_iova, size))
            *iova = client_iova;
         else {
            mtx_unlock(&dev->vma_mutex);
            return VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
         }
      } else {
         *iova = y7_va_alloc(va, size, real_align, true);
      }
   } else {
      *iova = y7_va_alloc(va, size, real_align, false);
   }
   mtx_unlock(&dev->vma_mutex);
   return *iova ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static void
y7_free_iova(struct tu_device *dev, uint64_t iova, uint64_t size)
{
   struct y7_va *va = &((struct y7_retire_state *)dev->darwin_retire)->va;
   mtx_lock(&dev->vma_mutex);
   y7_va_free(va, iova, size);
   mtx_unlock(&dev->vma_mutex);
}

static VkResult
y7_release_native(struct tu_device *dev, struct y7_retire_state *retire, uint64_t handle, uint64_t iova,
                  uint64_t size, void **mapping, uint32_t *token)
{
   if (*token) {
      NativeAdrenoAbiBoCpuUnmap undo = {.handle = handle, .token = *token};
      int rc = y7_call(NativeAdrenoMethodBoCpuUnmap, &undo, sizeof(undo), NULL, 0);
      if (rc != Y7_OK)
         return retire->failure = vk_device_set_lost(&dev->vk, "deferred CPU unmap failed");
      *mapping = NULL;
      *token = 0;
   }
   NativeAdrenoAbiBoFree release = {.handle = handle};
   int rc = y7_call(NativeAdrenoMethodBoFree, &release, sizeof(release), NULL, 0);
   if (rc == Y7_BUSY)
      return VK_NOT_READY;
   if (rc != Y7_OK)
      return retire->failure = vk_device_set_lost(&dev->vk, "deferred BoFree failed");
   y7_free_iova(dev, iova, size);
   return VK_SUCCESS;
}

static uint64_t
y7_size_class(uint64_t size)
{
   size = (size + 4095) & ~(uint64_t)4095;
   if (size <= 16384)
      return size;
   const uint64_t step = ((uint64_t)1 << (63 - __builtin_clzll(size - 1))) / 4;
   return (size + step - 1) / step * step;
}

static VkResult
y7_cache_evict(struct tu_device *dev, struct y7_retire_state *retire, unsigned at)
{
   struct y7_cached_bo *e = &retire->cache[at];
   VkResult result = y7_release_native(dev, retire, e->handle, e->iova, e->size, &e->mapping, &e->token);
   if (result != VK_SUCCESS)
      return result;
   retire->cache_bytes -= e->size;
   *e = retire->cache[--retire->cache_count];
   return VK_SUCCESS;
}

static bool
y7_cache_put(struct tu_device *dev, struct y7_retire_state *retire, const struct y7_retired_bo *bo)
{
   /* Cap cache at 32 MiB so our 128 MiB contiguous pool stays roomy. */
   if (retire->cache_bytes + bo->size > (32ULL << 20))
      return false;
   if (retire->cache_count == retire->cache_capacity) {
      const unsigned capacity = retire->cache_capacity ? retire->cache_capacity * 2 : 64;
      struct y7_cached_bo *cache = (struct y7_cached_bo *)realloc(retire->cache, capacity * sizeof(*cache));
      if (!cache)
         return false;
      retire->cache = cache;
      retire->cache_capacity = capacity;
   }
   retire->cache[retire->cache_count++] = {bo->handle, bo->iova, bo->size, ++retire->cache_stamp, bo->mapping, bo->token,
                                           bo->read_only};
   retire->cache_bytes += bo->size;
   return true;
}

static bool
y7_cache_get(struct y7_retire_state *retire, uint64_t size, bool read_only, bool need_mapping, struct y7_cached_bo *out)
{
   int best = -1;
   for (unsigned i = 0; i < retire->cache_count; ++i) {
      const struct y7_cached_bo *e = &retire->cache[i];
      if (e->size >= size && e->size - size <= size / 4 && e->read_only == read_only && (!need_mapping || e->mapping) &&
          (best < 0 || e->size < retire->cache[best].size ||
           (e->size == retire->cache[best].size && e->stamp > retire->cache[best].stamp)))
         best = (int)i;
   }
   if (best >= 0) {
      *out = retire->cache[best];
      retire->cache_bytes -= out->size;
      retire->cache[best] = retire->cache[--retire->cache_count];
   }
   return best >= 0;
}

static bool
y7_cache_flush(struct tu_device *dev, struct y7_retire_state *retire)
{
   bool any = retire->cache_count != 0;
   for (unsigned i = retire->cache_count; i-- > 0;)
      y7_cache_evict(dev, retire, i);
   return any;
}

static VkResult
y7_reap_locked(struct tu_device *dev, struct y7_retire_state *retire)
{
   if (retire->failure != VK_SUCCESS)
      return retire->failure;
   uint32_t completed_fence = 0, pending_fence = 0;
   bool have_completed_fence = false, have_pending_fence = false;
   const unsigned total = retire->count;
   unsigned kept = 0;
   for (unsigned i = 0; i < total; ++i) {
      struct y7_retired_bo *bo = &retire->entries[(retire->head + i) % retire->capacity];
      bool ready = true;
      if (bo->fence) {
         if (have_pending_fence && bo->fence == pending_fence) {
            ready = false;
         } else if (!have_completed_fence || bo->fence != completed_fence) {
            VkResult result = y7_wait_fence_raw(dev, bo->fence, 0);
            if (result == VK_TIMEOUT) {
               ready = false;
               have_pending_fence = true;
               pending_fence = bo->fence;
            } else if (result != VK_SUCCESS) {
               return retire->failure = result;
            } else {
               have_completed_fence = true;
               completed_fence = bo->fence;
            }
         }
      }
      if (ready && !(bo->cacheable && y7_cache_put(dev, retire, bo))) {
         VkResult released = y7_release_native(dev, retire, bo->handle, bo->iova, bo->size, &bo->mapping, &bo->token);
         if (released == VK_NOT_READY)
            ready = false;
         else if (released != VK_SUCCESS)
            return released;
      }
      if (ready) {
         ++retire->reaped;
      } else {
         retire->entries[(retire->head + kept) % retire->capacity] = *bo;
         ++kept;
      }
   }
   for (unsigned i = kept; i < total; ++i)
      retire->entries[(retire->head + i) % retire->capacity] = {};
   retire->count = kept;
   return VK_SUCCESS;
}

static VkResult
y7_collect_retired(struct tu_device *dev)
{
   struct y7_retire_state *retire = (struct y7_retire_state *)dev->darwin_retire;
   pthread_mutex_lock(&retire->lock);
   VkResult result = y7_reap_locked(dev, retire);
   pthread_mutex_unlock(&retire->lock);
   return result;
}

static VkResult
y7_map_failure(struct tu_device *dev, uint64_t handle, uint64_t iova, uint64_t size)
{
   NativeAdrenoAbiBoFree release = {.handle = handle};
   if (y7_call(NativeAdrenoMethodBoFree, &release, sizeof(release), NULL, 0) == Y7_OK) {
      y7_free_iova(dev, iova, size);
      return vk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }
   struct y7_retire_state *retire = (struct y7_retire_state *)dev->darwin_retire;
   pthread_mutex_lock(&retire->lock);
   retire->failure = vk_device_set_lost(&dev->vk, "BoMap cleanup failed");
   VkResult result = retire->failure;
   pthread_mutex_unlock(&retire->lock);
   return result;
}

/* ---- Buffer Objects ---- */

static VkResult
y7_bo_init(struct tu_device *dev, struct vk_object_base *base,
           struct tu_bo **out_bo, uint64_t size, uint64_t align,
           uint64_t client_iova,
           VkMemoryPropertyFlags mem_property,
           enum tu_bo_alloc_flags flags, struct tu_sparse_vma *lazy_vma,
           const char *name)
{
   if (lazy_vma)
      return vk_error(dev, VK_ERROR_FEATURE_NOT_PRESENT);

   VkResult collected = y7_collect_retired(dev);
   if (collected != VK_SUCCESS)
      return collected;

   struct y7_retire_state *retire = (struct y7_retire_state *)dev->darwin_retire;
   const bool cacheable = !(flags & TU_BO_ALLOC_REPLAYABLE);
   const bool read_only = !!(flags & TU_BO_ALLOC_GPU_READ_ONLY);
   uint64_t alloc_size = cacheable ? y7_size_class(size) : ((size + 4095) & ~(uint64_t)4095);

   uint64_t iova = 0, handle = 0;
   void *cached_mapping = NULL;
   uint32_t cached_token = 0;
   bool reused = false;
   if (cacheable) {
      struct y7_cached_bo hit;
      pthread_mutex_lock(&retire->lock);
      reused = y7_cache_get(retire, alloc_size, read_only, !!(flags & TU_BO_ALLOC_INTERNAL_RESOURCE), &hit);
      pthread_mutex_unlock(&retire->lock);
      if (reused) {
         handle = hit.handle;
         alloc_size = hit.size;
         iova = hit.iova;
         cached_mapping = hit.mapping;
         cached_token = hit.token;
         if ((flags & TU_BO_ALLOC_INTERNAL_RESOURCE) && cached_mapping)
            memset(cached_mapping, 0, size);
      }
   }

   for (bool flushed = false; !reused;) {
      VkResult result = y7_allocate_iova(dev, alloc_size, align, client_iova, flags, &iova);
      if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && !flushed) {
         flushed = true;
         pthread_mutex_lock(&retire->lock);
         bool any = y7_cache_flush(dev, retire);
         pthread_mutex_unlock(&retire->lock);
         if (any)
            continue;
      }
      if (result != VK_SUCCESS)
         return result;

      NativeAdrenoAbiBoAlloc alloc = {.bytes = alloc_size, .align_log2 = 12, .contiguous = 0};
      NativeAdrenoAbiBoAllocReply reply = {};
      int rc = y7_call(NativeAdrenoMethodBoAlloc, &alloc, sizeof(alloc), &reply, sizeof(reply));
      if (rc != Y7_OK) {
         y7_free_iova(dev, iova, alloc_size);
         if (!flushed) {
            flushed = true;
            pthread_mutex_lock(&retire->lock);
            bool any = y7_cache_flush(dev, retire);
            pthread_mutex_unlock(&retire->lock);
            if (any)
               continue;
         }
         return vk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY, "BoAlloc(%llu) failed", (unsigned long long)alloc_size);
      }

      NativeAdrenoAbiBoMap map = {
         .handle = reply.handle,
         .iova = iova,
         .permissions = read_only ? 1u : 3u,
         .writeback = 0,
         .shareability = 2,
      };
      NativeAdrenoAbiBoMapReply mapped = {};
      rc = y7_call(NativeAdrenoMethodBoMap, &map, sizeof(map), &mapped, sizeof(mapped));
      if (rc != Y7_OK)
         return y7_map_failure(dev, reply.handle, iova, alloc_size);
      handle = reply.handle;
      break;
   }

   uint32_t gem_handle = (uint32_t)handle;
   struct tu_bo *bo = tu_device_lookup_bo(dev, gem_handle);
   assert(bo && bo->gem_handle == 0);

   name = tu_debug_bos_add(dev, size, name);
   *bo = (struct tu_bo) {
      .gem_handle = gem_handle,
      .size = size,
      .iova = iova,
      .name = name,
      .refcnt = 1,
      .implicit_sync = !!(flags & TU_BO_ALLOC_IMPLICIT_SYNC),
      .base = base,
      .unique_id = handle,
   };
   bo->darwin_handle = handle;
   bo->darwin_alloc_size = cacheable ? alloc_size : 0;
   bo->darwin_read_only = read_only;
   if (reused && cached_mapping) {
      bo->map = cached_mapping;
      bo->darwin_token = cached_token;
      bo->never_unmap = true;
   }

   *out_bo = bo;
   return VK_SUCCESS;
}

static VkResult
y7_bo_init_dmabuf(struct tu_device *dev, struct tu_bo **out_bo,
                  uint64_t size, uint64_t align,
                  enum tu_bo_alloc_flags flags, int prime_fd)
{
   return vk_error(dev, VK_ERROR_FEATURE_NOT_PRESENT);
}

static int
y7_bo_export_dmabuf(struct tu_device *dev, struct tu_bo *bo)
{
   return -1;
}

static VkResult
y7_bo_map(struct tu_device *dev, struct tu_bo *bo, void *placed_addr)
{
   if (bo->map)
      return VK_SUCCESS;
   NativeAdrenoAbiBoCpuMap req = {.handle = bo->darwin_handle};
   uint64_t out[2] = {0, 0};
   int rc = y7_call(NativeAdrenoMethodBoCpuMap, &req, sizeof(req), out, sizeof(out));
   if (rc != Y7_OK || !out[0] || out[1] < bo->size)
      return vk_error(dev, VK_ERROR_MEMORY_MAP_FAILED);

   bo->map = (void *)(uintptr_t)out[0];
   bo->darwin_token = 1;
   bo->never_unmap = true;
   return VK_SUCCESS;
}

static void
y7_bo_allow_dump(struct tu_device *dev, struct tu_bo *bo)
{
}

static void
y7_bo_set_metadata(struct tu_device *dev, struct tu_bo *bo, void *metadata, uint32_t metadata_size)
{
   if (metadata_size > NativeAdrenoAbiMetadataBytes)
      return;
   NativeAdrenoAbiMetadata req = {.handle = bo->darwin_handle, .bytes = metadata_size};
   memcpy(req.text, metadata, metadata_size);
   y7_call(NativeAdrenoMethodSetMetadata, &req, sizeof(req), NULL, 0);
}

static int
y7_bo_get_metadata(struct tu_device *dev, struct tu_bo *bo, void *metadata, uint32_t metadata_size)
{
   NativeAdrenoAbiMetadata req = {.handle = bo->darwin_handle,
                                  .bytes = MIN2(metadata_size, NativeAdrenoAbiMetadataBytes)};
   NativeAdrenoAbiMetadata reply = {};
   if (y7_call(NativeAdrenoMethodGetMetadata, &req, sizeof(req), &reply, sizeof(reply)) != Y7_OK)
      return -1;
   memcpy(metadata, reply.text, MIN2(reply.bytes, metadata_size));
   return 0;
}

static void
y7_bo_finish(struct tu_device *dev, struct tu_bo *bo)
{
   assert(bo->gem_handle);
   u_rwlock_rdlock(&dev->dma_bo_lock);
   if (!p_atomic_dec_zero(&bo->refcnt)) {
      u_rwlock_rdunlock(&dev->dma_bo_lock);
      return;
   }
   tu_debug_bos_del(dev, bo);

   struct y7_retire_state *retire = (struct y7_retire_state *)dev->darwin_retire;
   pthread_mutex_lock(&retire->lock);
   y7_reap_locked(dev, retire);
   if (retire->count == retire->capacity && retire->failure == VK_SUCCESS) {
      const unsigned capacity = retire->capacity ? retire->capacity * 2 : 64;
      struct y7_retired_bo *entries = (struct y7_retired_bo *)calloc(capacity, sizeof(*entries));
      if (entries) {
         for (unsigned i = 0; i < retire->count; ++i)
            entries[i] = retire->entries[(retire->head + i) % retire->capacity];
         free(retire->entries);
         retire->entries = entries;
         retire->capacity = capacity;
         retire->head = 0;
      }
   }
   if (retire->count < retire->capacity) {
      pthread_mutex_lock(&y7.lock);
      uint32_t fence = y7.last_fence;
      pthread_mutex_unlock(&y7.lock);
      unsigned slot = (retire->head + retire->count) % retire->capacity;
      retire->entries[slot] = {bo->darwin_handle, bo->iova, bo->darwin_alloc_size ? bo->darwin_alloc_size : bo->size,
                               bo->map, bo->darwin_token, fence, bo->darwin_alloc_size != 0, bo->darwin_read_only};
      ++retire->count;
      ++retire->enqueued;
      y7_reap_locked(dev, retire);
   }
   pthread_mutex_unlock(&retire->lock);
   memset(bo, 0, sizeof(*bo));
   u_rwlock_rdunlock(&dev->dma_bo_lock);
}

/* ---- Submissions & Sync ---- */

struct tu_y7_queue_submit {
   struct util_dynarray commands;
};

static void *
y7_submit_create(struct tu_device *device)
{
   return vk_zalloc(&device->vk.alloc, sizeof(struct tu_y7_queue_submit), 8,
                    VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
}

static void
y7_submit_finish(struct tu_device *device, void *_submit)
{
   struct tu_y7_queue_submit *submit = (struct tu_y7_queue_submit *)_submit;
   util_dynarray_fini(&submit->commands);
   vk_free(&device->vk.alloc, submit);
}

static void
y7_submit_add_entries(struct tu_device *device, void *_submit,
                      struct tu_cs_entry *entries, unsigned num_entries)
{
   struct tu_y7_queue_submit *submit = (struct tu_y7_queue_submit *)_submit;
   NativeAdrenoAbiSubmitBuffer *cmds = (NativeAdrenoAbiSubmitBuffer *)
      util_dynarray_grow(&submit->commands, NativeAdrenoAbiSubmitBuffer, num_entries);
   for (unsigned i = 0; i < num_entries; i++) {
      cmds[i] = (NativeAdrenoAbiSubmitBuffer) {
         .handle = entries[i].bo->darwin_handle,
         .iova = entries[i].bo->iova + entries[i].offset,
         .bytes = entries[i].size,
      };
   }
}

static void
y7_submit_add_bind(struct tu_device *device, void *_submit,
                   struct tu_sparse_vma *vma, uint64_t vma_offset,
                   struct tu_bo *bo, uint64_t bo_offset, uint64_t size)
{
   UNREACHABLE("sparse binding not supported");
}

enum y7_sync_state {
   Y7_SYNC_UNSIGNALED,
   Y7_SYNC_SIGNALED,
   Y7_SYNC_FENCE,
};

struct vk_y7_sync {
   struct vk_sync vk;
   enum y7_sync_state state;
   uint32_t fence;
};

static VkResult
vk_y7_sync_init(struct vk_device *device, struct vk_sync *sync, uint64_t initial_value)
{
   struct vk_y7_sync *s = container_of(sync, struct vk_y7_sync, vk);
   s->state = initial_value ? Y7_SYNC_SIGNALED : Y7_SYNC_UNSIGNALED;
   s->fence = 0;
   return VK_SUCCESS;
}

static void
vk_y7_sync_finish(struct vk_device *device, struct vk_sync *sync)
{
}

static VkResult
vk_y7_sync_reset(struct vk_device *device, struct vk_sync *sync)
{
   struct vk_y7_sync *s = container_of(sync, struct vk_y7_sync, vk);
   s->state = Y7_SYNC_UNSIGNALED;
   s->fence = 0;
   return VK_SUCCESS;
}

static VkResult
vk_y7_sync_move(struct vk_device *device, struct vk_sync *dst, struct vk_sync *src)
{
   struct vk_y7_sync *d = container_of(dst, struct vk_y7_sync, vk);
   struct vk_y7_sync *s = container_of(src, struct vk_y7_sync, vk);
   d->state = s->state;
   d->fence = s->fence;
   s->state = Y7_SYNC_UNSIGNALED;
   s->fence = 0;
   return VK_SUCCESS;
}

static VkResult
y7_sync_wait(struct tu_device *device, struct vk_y7_sync *s, uint64_t abs_timeout_ns)
{
   if (s->state == Y7_SYNC_UNSIGNALED) {
      if (abs_timeout_ns == 0)
         return VK_TIMEOUT;
      mtx_lock(&device->submit_mutex);
      struct timespec abstime;
      timespec_from_nsec(&abstime, abs_timeout_ns);
      while (s->state == Y7_SYNC_UNSIGNALED) {
         int ret;
         if (abs_timeout_ns == UINT64_MAX)
            ret = u_cnd_monotonic_wait(&device->timeline_cond, &device->submit_mutex);
         else
            ret = u_cnd_monotonic_timedwait(&device->timeline_cond, &device->submit_mutex, &abstime);
         if (ret != thrd_success) {
            mtx_unlock(&device->submit_mutex);
            return VK_TIMEOUT;
         }
      }
      mtx_unlock(&device->submit_mutex);
   }
   if (s->state == Y7_SYNC_SIGNALED)
      return VK_SUCCESS;
   if (s->state == Y7_SYNC_FENCE)
      return y7_wait_fence_locked_free(device, s->fence, abs_timeout_ns);
   return VK_TIMEOUT;
}

static VkResult
vk_y7_sync_wait(struct vk_device *_device, struct vk_sync *sync, uint64_t wait_value,
                enum vk_sync_wait_flags wait_flags, uint64_t abs_timeout_ns)
{
   struct tu_device *device = container_of(_device, struct tu_device, vk);
   struct vk_y7_sync *s = container_of(sync, struct vk_y7_sync, vk);
   if (wait_flags & VK_SYNC_WAIT_PENDING)
      return VK_SUCCESS;
   return y7_sync_wait(device, s, abs_timeout_ns);
}

static VkResult
vk_y7_sync_wait_many(struct vk_device *_device, uint32_t wait_count,
                     const struct vk_sync_wait *waits,
                     enum vk_sync_wait_flags wait_flags, uint64_t abs_timeout_ns)
{
   struct tu_device *device = container_of(_device, struct tu_device, vk);
   if (wait_flags & VK_SYNC_WAIT_PENDING)
      return VK_SUCCESS;

   if (wait_flags & VK_SYNC_WAIT_ANY) {
      for (;;) {
         for (uint32_t i = 0; i < wait_count; i++) {
            struct vk_y7_sync *s = container_of(waits[i].sync, struct vk_y7_sync, vk);
            if (y7_sync_wait(device, s, 0) == VK_SUCCESS ||
                (s->state == Y7_SYNC_FENCE && y7_wait_fence_locked_free(device, s->fence, 0) == VK_SUCCESS))
               return VK_SUCCESS;
         }
         if (abs_timeout_ns != UINT64_MAX && os_time_get_nano() >= abs_timeout_ns)
            return VK_TIMEOUT;
         Sleep(1);
      }
   }

   for (uint32_t i = 0; i < wait_count; i++) {
      struct vk_y7_sync *s = container_of(waits[i].sync, struct vk_y7_sync, vk);
      VkResult result = y7_sync_wait(device, s, abs_timeout_ns);
      if (result != VK_SUCCESS)
         return result;
   }
   return VK_SUCCESS;
}

const struct vk_sync_type vk_y7_sync_type = {
   .size = sizeof(struct vk_y7_sync),
   .features = (enum vk_sync_features)
               (VK_SYNC_FEATURE_BINARY |
                VK_SYNC_FEATURE_GPU_WAIT |
                VK_SYNC_FEATURE_GPU_MULTI_WAIT |
                VK_SYNC_FEATURE_CPU_WAIT |
                VK_SYNC_FEATURE_CPU_RESET |
                VK_SYNC_FEATURE_WAIT_ANY |
                VK_SYNC_FEATURE_WAIT_PENDING),
   .init = vk_y7_sync_init,
   .finish = vk_y7_sync_finish,
   .reset = vk_y7_sync_reset,
   .move = vk_y7_sync_move,
   .wait = vk_y7_sync_wait,
   .wait_many = vk_y7_sync_wait_many,
};

static void
y7_note_fence(uint32_t fence)
{
   if (y7.inflight_count == 8) {
      memmove(y7.inflight, y7.inflight + 1, 7 * sizeof(y7.inflight[0]));
      y7.inflight_count = 7;
   }
   y7.inflight[y7.inflight_count++] = fence;
   y7.last_fence = fence;
}

static VkResult
y7_submit_chunk(struct tu_queue *queue, const NativeAdrenoAbiSubmitBuffer *entries,
                unsigned count, uint32_t *fence)
{
   struct tu_device *dev = queue->device;
   NativeAdrenoAbiSubmit req = {};
   req.buffer_count = count;
   req.queue = 0;
   for (unsigned i = 0; i < count; i++)
      req.buffers[i] = entries[i];

   for (;;) {
      NativeAdrenoAbiSubmitReply reply = {};
      int rc = y7_call(NativeAdrenoMethodSubmit, &req, sizeof(req), &reply, sizeof(reply));
      if (rc == Y7_OK) {
         *fence = (uint32_t)reply.fence;
         return VK_SUCCESS;
      }
      if (rc != Y7_BUSY)
         return vk_device_set_lost(&dev->vk, "submit failed (rc=%d, err=%lu)", rc, GetLastError());

      pthread_mutex_lock(&y7.lock);
      uint32_t oldest = y7.inflight_count ? y7.inflight[0] : 0;
      pthread_mutex_unlock(&y7.lock);
      if (!oldest)
         SwitchToThread();
      else if (y7_wait_fence_locked_free(dev, oldest, UINT64_MAX) != VK_SUCCESS)
         return vk_device_set_lost(&dev->vk, "submit: waiting for ring space failed");
   }
}

static VkResult
y7_queue_submit(struct tu_queue *queue, void *_submit,
                struct vk_sync_wait *waits, uint32_t wait_count,
                struct vk_sync_signal *signals, uint32_t signal_count,
                struct tu_u_trace_submission_data *u_trace_submission_data)
{
   struct tu_y7_queue_submit *submit = (struct tu_y7_queue_submit *)_submit;
   struct tu_device *dev = queue->device;

   for (uint32_t i = 0; i < wait_count; i++) {
      struct vk_y7_sync *s = container_of(waits[i].sync, struct vk_y7_sync, vk);
      while (s->state == Y7_SYNC_UNSIGNALED)
         u_cnd_monotonic_wait(&dev->timeline_cond, &dev->submit_mutex);
   }

   uint32_t fence = 0;
   const unsigned total = util_dynarray_num_elements(&submit->commands, NativeAdrenoAbiSubmitBuffer);
   if (total) {
      const NativeAdrenoAbiSubmitBuffer *all =
         util_dynarray_element(&submit->commands, NativeAdrenoAbiSubmitBuffer, 0);
      for (unsigned at = 0; at < total; at += NativeAdrenoAbiMaxBuffers) {
         unsigned count = MIN2(total - at, (unsigned)NativeAdrenoAbiMaxBuffers);
         uint32_t chunk_fence = 0;
         VkResult result = y7_submit_chunk(queue, all + at, count, &chunk_fence);
         if (result != VK_SUCCESS)
            return result;
         pthread_mutex_lock(&y7.lock);
         y7_note_fence(chunk_fence);
         pthread_mutex_unlock(&y7.lock);
         fence = chunk_fence;
      }
      p_atomic_set(&queue->fence, fence);
   } else {
      fence = p_atomic_read(&queue->fence) > 0 ? (uint32_t)p_atomic_read(&queue->fence) : 0;
   }

   for (uint32_t i = 0; i < signal_count; i++) {
      struct vk_y7_sync *s = container_of(signals[i].sync, struct vk_y7_sync, vk);
      s->fence = fence;
      s->state = fence ? Y7_SYNC_FENCE : Y7_SYNC_SIGNALED;
   }

   if (u_trace_submission_data)
      u_trace_submission_data->gpu_ts_offset = 0;
   return VK_SUCCESS;
}

/* ---- Device lifecycle ---- */

static VkResult
y7_device_init(struct tu_device *dev)
{
   dev->fd = -1;
   if (!y7.open) {
      VkResult result = y7_open_connection(dev->physical_device->instance);
      if (result != VK_SUCCESS)
         return result;
   }
   struct y7_retire_state *retire = (struct y7_retire_state *)
      vk_zalloc(&dev->vk.alloc, sizeof(*retire), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!retire) {
      y7_close_connection();
      return vk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   }
   if (pthread_mutex_init(&retire->lock, NULL)) {
      vk_free(&dev->vk.alloc, retire);
      y7_close_connection();
      return vk_error(dev, VK_ERROR_INITIALIZATION_FAILED);
   }
   dev->darwin_retire = retire;
   return VK_SUCCESS;
}

static void
y7_device_finish(struct tu_device *dev)
{
   y7_close_connection();
   struct y7_retire_state *retire = (struct y7_retire_state *)dev->darwin_retire;
   if (retire) {
      rb_tree_foreach_safe(struct y7_va_hole, hole, &retire->va.address, by_address)
         free(hole);
      pthread_mutex_destroy(&retire->lock);
      free(retire->entries);
      free(retire->cache);
      vk_free(&dev->vk.alloc, retire);
      dev->darwin_retire = NULL;
   }
}

static int
y7_device_get_gpu_timestamp(struct tu_device *dev, uint64_t *ts)
{
   NativeAdrenoAbiTimestamp reply = {};
   if (y7_call(NativeAdrenoMethodGetTimestamp, NULL, 0, &reply, sizeof(reply)) != Y7_OK)
      return -1;
   *ts = reply.ticks;
   return 0;
}

static int
y7_device_get_suspend_count(struct tu_device *dev, uint64_t *suspend_count)
{
   NativeAdrenoAbiStatus reply = {};
   if (y7_call(NativeAdrenoMethodGetStatus, NULL, 0, &reply, sizeof(reply)) != Y7_OK)
      *suspend_count = 0;
   else
      *suspend_count = reply.suspends;
   return 0;
}

static VkResult
y7_device_check_status(struct tu_device *device)
{
   NativeAdrenoAbiStatus reply = {};
   if (y7_call(NativeAdrenoMethodGetStatus, NULL, 0, &reply, sizeof(reply)) != Y7_OK)
      return VK_SUCCESS;
   if (reply.faults != device->fault_count) {
      device->fault_count = reply.faults;
      return vk_device_set_lost(&device->vk, "GPU context lost");
   }
   return VK_SUCCESS;
}

static VkResult
y7_sparse_vma_init(struct tu_device *dev, struct vk_object_base *base,
                   struct tu_sparse_vma *out_vma, uint64_t *out_iova,
                   enum tu_sparse_vma_flags flags, uint64_t size, uint64_t align, uint64_t client_iova)
{
   return vk_error(dev, VK_ERROR_FEATURE_NOT_PRESENT);
}

static void
y7_sparse_vma_finish(struct tu_device *dev, struct tu_sparse_vma *vma)
{
}

static const struct tu_knl y7_knl_funcs = {
   .name = "y700",
   .device_init = y7_device_init,
   .device_finish = y7_device_finish,
   .device_get_gpu_timestamp = y7_device_get_gpu_timestamp,
   .device_get_suspend_count = y7_device_get_suspend_count,
   .device_check_status = y7_device_check_status,
   .submitqueue_new = y7_submitqueue_new,
   .submitqueue_close = y7_submitqueue_close,
   .bo_init = y7_bo_init,
   .bo_init_dmabuf = y7_bo_init_dmabuf,
   .bo_export_dmabuf = y7_bo_export_dmabuf,
   .bo_map = y7_bo_map,
   .bo_allow_dump = y7_bo_allow_dump,
   .bo_finish = y7_bo_finish,
   .bo_set_metadata = y7_bo_set_metadata,
   .bo_get_metadata = y7_bo_get_metadata,
   .submit_create = y7_submit_create,
   .submit_finish = y7_submit_finish,
   .submit_add_entries = y7_submit_add_entries,
   .submit_add_bind = y7_submit_add_bind,
   .queue_submit = y7_queue_submit,
   .queue_wait_fence = y7_queue_wait_fence,
   .sparse_vma_init = y7_sparse_vma_init,
   .sparse_vma_finish = y7_sparse_vma_finish,
};

VkResult
tu_knl_y700_load(struct tu_instance *instance)
{
   VkResult result = y7_open_connection(instance);
   if (result != VK_SUCCESS)
      return result;

   struct tu_physical_device *device = (struct tu_physical_device *)
      vk_zalloc(&instance->vk.alloc, sizeof(*device), 8, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!device) {
      y7_close_connection();
      return vk_error(instance, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   const NativeAdrenoAbiDeviceInfo *info = &y7.info;
   device->instance = instance;
   device->local_fd = -1;
   device->master_fd = -1;
   device->kgsl_dma_fd = -1;
   snprintf(device->fd_path, sizeof(device->fd_path), "Y700A830");

   device->dev_id.chip_id = info->chip_id;
   device->dev_id.gpu_id = ((info->chip_id >> 24) & 0xff) * 100 +
                           ((info->chip_id >> 16) & 0xff) * 10 +
                           ((info->chip_id >> 8) & 0xff);
   device->gmem_size = debug_get_num_option("TU_GMEM", info->gmem_bytes);
   device->gmem_base = info->gmem_base;
   device->uche_trap_base = info->uche_trap_base;

   device->has_set_iova = !!(info->flags & NativeAdrenoDeviceClientIova);
   device->va_start = info->va_start;
   device->va_size = info->va_size;
   device->has_lazy_bos = false;
   device->has_sparse = false;
   device->has_sparse_prr = false;
   device->has_raytracing = false;
   device->has_preemption = false;
   device->is_perf_cntr_selectable = false;
   device->has_cached_coherent_memory = false;
   device->submitqueue_priority_count = 1;

   device->ubwc_config.highest_bank_bit = info->highest_bank_bit;
   device->ubwc_config.bank_swizzle_levels = info->ubwc_swizzle;
   device->ubwc_config.macrotile_mode =
      info->macrotile_mode ? FDL_MACROTILE_8_CHANNEL : FDL_MACROTILE_4_CHANNEL;

   device->timeline_type = vk_sync_timeline_get_type(&vk_y7_sync_type);
   device->sync_types[0] = &vk_y7_sync_type;
   device->sync_types[1] = &device->timeline_type.sync;
   device->sync_types[2] = NULL;

   device->heap.size = 128ULL << 20;
   device->heap.flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;

   instance->knl = &y7_knl_funcs;

   result = tu_physical_device_init(device, instance);
   y7_close_connection();
   if (result != VK_SUCCESS) {
      mesa_loge("Y700A830: tu_physical_device_init failed (%d)", result);
      vk_free(&instance->vk.alloc, device);
      return result;
   }

   list_addtail(&device->vk.link, &instance->vk.physical_devices.list);
   return VK_SUCCESS;
}
