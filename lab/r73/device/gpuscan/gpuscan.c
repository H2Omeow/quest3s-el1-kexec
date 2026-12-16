// 逐块分配显存并让显卡填充，记录让显卡挂起的那一块的物理地址。用法: gpuscan <MB 上限> [块KB]
#define _GNU_SOURCE
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#define CK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "%s:%d -> %d\n", #x, __LINE__, r_); exit(2); } } while (0)
static VkInstance in; static VkPhysicalDevice pd; static VkDevice dv; static VkQueue q; static VkCommandPool cp; static VkCommandBuffer cb; static VkFence fe; static uint32_t mt;
static int pm;
static long availmb(void) { FILE *f = fopen("/proc/meminfo", "r"); char l[128]; long v = 0; while (fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %ld", &v) == 1) break; fclose(f); return v / 1024; }
static void mkdev(void) {
  float p = 0.0f; VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &p};
  VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qi}; CK(vkCreateDevice(pd, &di, 0, &dv)); vkGetDeviceQueue(dv, 0, 0, &q);
  VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0}; CK(vkCreateCommandPool(dv, &ci, 0, &cp));
  VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1}; CK(vkAllocateCommandBuffers(dv, &ai, &cb));
  VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; CK(vkCreateFence(dv, &fi, 0, &fe));
}
static void ranges(const char *tag, void *m, size_t n) {
  uint64_t s = 0, e = 0; printf("%s", tag);
  for (size_t o = 0; o < n; o += 4096) { uint64_t v = 0; pread(pm, &v, 8, ((uintptr_t)m + o) / 4096 * 8); uint64_t a = (v >> 63) ? (v & ((1ull << 55) - 1)) << 12 : 0;
    if (a == e && s) { e += 4096; continue; } if (s) printf(" %llx-%llx", (unsigned long long)s, (unsigned long long)e); s = a; e = a + 4096; }
  printf(" %llx-%llx\n", (unsigned long long)s, (unsigned long long)e); fflush(stdout);
}
int main(int c, char **v) {
  long lim = c > 1 ? atol(v[1]) : 256; size_t sz = (c > 2 ? atol(v[2]) : 1024) * 1024ul; pm = open("/proc/self/pagemap", O_RDONLY);
  VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; CK(vkCreateInstance(&ii, 0, &in)); uint32_t n = 1; vkEnumeratePhysicalDevices(in, &n, &pd); if (!n) return 3;
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
  for (mt = 0; mt < mp.memoryTypeCount; mt++) if ((mp.memoryTypes[mt].propertyFlags & 6) == 6) break;
  mkdev(); long done = 0, bad = 0, total = lim * 1048576 / sz; struct timespec a, b; int first = 1;
  for (long i = 0; i < total; i++) {
    if ((i & 15) == 0 && availmb() < 900) { printf("内存不足，停在 %ld 块\n", i); break; }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, sz, VK_BUFFER_USAGE_TRANSFER_DST_BIT}; VkBuffer bf; CK(vkCreateBuffer(dv, &bi, 0, &bf));
    VkMemoryAllocateInfo mi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, sz, mt}; VkDeviceMemory me; if (vkAllocateMemory(dv, &mi, 0, &me)) { puts("分配失败，停止"); break; }
    CK(vkBindBufferMemory(dv, bf, me, 0)); uint32_t *m; CK(vkMapMemory(dv, me, 0, sz, 0, (void **)&m)); memset(m, 0, sz);
    if (first) { ranges("示例块:", m, sz); first = 0; }
    VkCommandBufferBeginInfo be = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CK(vkBeginCommandBuffer(cb, &be)); vkCmdFillBuffer(cb, bf, 0, sz, 0xa5000000u + i); CK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, 1, &cb}; clock_gettime(CLOCK_MONOTONIC, &a); VkResult r = vkQueueSubmit(q, 1, &si, fe); if (!r) r = vkWaitForFences(dv, 1, &fe, 1, 3000000000ull); clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6; int wrong = 0; if (!r) for (size_t k = 0; k < sz / 4; k += 1024) wrong += m[k] != 0xa5000000u + i;
    done++;
    if (r || wrong || ms > 250) { char t[96]; snprintf(t, sizeof t, "异常 块%ld r=%d 错页=%d %.0fms:", i, r, wrong, ms); ranges(t, m, sz); bad++; }
    if (r) { vkDestroyDevice(dv, 0); mkdev(); if (bad > 12) break; continue; }  // 显卡丢失后重建；好块一直占着，逼出新的物理页
    vkResetFences(dv, 1, &fe);
  }
  printf("完成 %ld 块 (%ld MB)，异常 %ld\n", done, (long)(done * sz >> 20), bad); return 0;
}
