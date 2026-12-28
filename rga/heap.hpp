// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gst/allocators/gstdmabuf.h>
#include <linux/dma-heap.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

// Only the allocation primitive is platform-specific. GstVideoBufferPool
// manages preallocation, VideoMeta, flushing and last-reference recycling.
struct CamioHeap {
    GstDmaBufAllocator parent;
};
using CamioHeapClass = GstDmaBufAllocatorClass;
G_DEFINE_TYPE(CamioHeap, camio_heap, GST_TYPE_DMABUF_ALLOCATOR)

static GstMemory *heap_alloc(GstAllocator *allocator, gsize size, GstAllocationParams *params)
{
    if (params && (params->prefix || params->padding || params->align > 4095))
        return nullptr;
    int heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
    if (heap < 0)
        return nullptr;
    dma_heap_allocation_data req{};
    req.len = size;
    req.fd_flags = O_RDWR | O_CLOEXEC;
    int status = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &req);
    close(heap);
    if (status < 0)
        return nullptr;
    auto *mem = gst_dmabuf_allocator_alloc(allocator, req.fd, size);
    if (!mem)
        close(req.fd);
    return mem;
}
static void camio_heap_class_init(CamioHeapClass *klass)
{
    GST_ALLOCATOR_CLASS(klass)->alloc = heap_alloc;
}
static void camio_heap_init(CamioHeap *) {}
