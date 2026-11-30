#pragma once
#include <esp_heap_caps.h>

namespace HalMemory {
struct Heap { size_t freeBytes, largestBlockBytes; };
inline Heap heap(uint32_t caps) { return {heap_caps_get_free_size(caps), heap_caps_get_largest_free_block(caps)}; }
inline Heap getDefaultHeap() { return heap(MALLOC_CAP_DEFAULT); }
inline Heap getInternalHeap() { return heap(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
inline Heap getPsramHeap() { return heap(MALLOC_CAP_SPIRAM); }
}
