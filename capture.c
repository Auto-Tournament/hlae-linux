/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 *
 * mirv_streams' screen recording: a Vulkan layer inside liboacam.so. With VK_LAYER_PATH at oacam_layer.json's folder
 * and VK_INSTANCE_LAYERS=VK_LAYER_oacam_capture, the Vulkan loader opens the library the game already has from
 * LD_PRELOAD, so the layer sees oacam.c's mirv_streams state. While a take records, every present first copies the
 * swapchain image to host memory, which goes to FFmpeg's stdin: one frame per present, and so, with host_framerate
 * at the record fps, one frame per 1/fps of game time. The only exported symbol is the loader's negotiate function:
 * an exported vkGetInstanceProcAddr would, through LD_PRELOAD, take the game's own calls.
 * shortcut: one device and its newest swapchain, and the copy waits on the CPU every frame; enough for CS2's one
 * window, upgrade for several windows or for faster takes (overlap the copy with the next frame).
 */
#define _GNU_SOURCE
#include "streams.h"
#include <signal.h>
#include <vulkan/vk_layer.h>

extern streams oacam_streams;

#define DEVICE_FNS(X)                                                                                                  \
  X(vkGetDeviceQueue) X(vkGetDeviceQueue2) X(vkCreateSwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkQueuePresentKHR)     \
  X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)                     \
  X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) X(vkQueueSubmit) X(vkCreateFence) X(vkWaitForFences)               \
  X(vkResetFences) X(vkCreateSemaphore) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)          \
  X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory)
#define DECLARE(f) static PFN_##f n_##f;
DEVICE_FNS(DECLARE)
static PFN_vkGetInstanceProcAddr n_gipa;
static PFN_vkGetDeviceProcAddr n_gdpa;
static PFN_vkGetPhysicalDeviceMemoryProperties n_vkGetPhysicalDeviceMemoryProperties;
static PFN_vkSetDeviceLoaderData n_set_loader_data;
static VkInstance g_vk;
static VkPhysicalDevice g_phys;
static VkDevice g_dev;

static struct { VkQueue queue; uint32_t family; } g_queues[16];

static struct {
  VkSwapchainKHR handle;
  VkFormat format;
  VkExtent2D extent;
  uint32_t n; /* its images, 0 until the game asks for them */
  VkImage images[16];
} g_sc;

/* The copy: made on the present queue's family, its buffer sized for the swapchain. */
static struct {
  uint32_t family;
  VkCommandPool pool;
  VkCommandBuffer cmd;
  VkFence fence;
  VkSemaphore done[16]; /* per swapchain image: the copy is done, present may go */
  VkBuffer buf;
  VkDeviceMemory mem;
  VkDeviceSize size;
  void* data;
  uint64_t drawn[16]; /* per swapchain image: a hash of its pixels when last copied */
  unsigned char* last; /* the last frame written */
  FILE* pipe;
  unsigned take_id; /* the take the pipe belongs to; a failed pipe stays failed until the next take */
} g_cap = {.family = UINT32_MAX};

static VkResult VKAPI_CALL cap_CreateInstance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks* alloc, VkInstance* out) {
  VkLayerInstanceCreateInfo* link = (VkLayerInstanceCreateInfo*)ci->pNext;
  while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
    link = (VkLayerInstanceCreateInfo*)link->pNext;
  if (!link) return VK_ERROR_INITIALIZATION_FAILED;
  PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
  link->u.pLayerInfo = link->u.pLayerInfo->pNext;
  VkResult r = ((PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance"))(ci, alloc, out);
  if (r != VK_SUCCESS) return r;
  n_gipa = gipa, g_vk = *out;
  n_vkGetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(*out, "vkGetPhysicalDeviceMemoryProperties");
  return r;
}

static VkResult VKAPI_CALL cap_CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo* ci, const VkAllocationCallbacks* alloc, VkDevice* out) {
  VkLayerDeviceCreateInfo *link = NULL, *data = NULL;
  for (VkLayerDeviceCreateInfo* p = (VkLayerDeviceCreateInfo*)ci->pNext; p; p = (VkLayerDeviceCreateInfo*)p->pNext)
    if (p->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && p->function == VK_LAYER_LINK_INFO && !link) link = p;
    else if (p->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && p->function == VK_LOADER_DATA_CALLBACK && !data) data = p;
  if (!link) return VK_ERROR_INITIALIZATION_FAILED;
  PFN_vkGetDeviceProcAddr gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
  PFN_vkCreateDevice create = (PFN_vkCreateDevice)link->u.pLayerInfo->pfnNextGetInstanceProcAddr(g_vk, "vkCreateDevice");
  link->u.pLayerInfo = link->u.pLayerInfo->pNext;
  VkResult r = create(phys, ci, alloc, out);
  if (r != VK_SUCCESS) return r;
  g_dev = *out, g_phys = phys, n_gdpa = gdpa;
  n_set_loader_data = data ? data->u.pfnSetDeviceLoaderData : NULL;
#define LOAD(f) n_##f = (PFN_##f)gdpa(*out, #f);
  DEVICE_FNS(LOAD)
  return r;
}

static void remember_queue(VkQueue q, uint32_t family) {
  for (size_t i = 0; i < sizeof g_queues / sizeof *g_queues; ++i)
    if (!g_queues[i].queue || g_queues[i].queue == q) {
      g_queues[i].queue = q, g_queues[i].family = family;
      return;
    }
}

static void VKAPI_CALL cap_GetDeviceQueue(VkDevice d, uint32_t family, uint32_t index, VkQueue* q) {
  n_vkGetDeviceQueue(d, family, index, q);
  remember_queue(*q, family);
}

static void VKAPI_CALL cap_GetDeviceQueue2(VkDevice d, const VkDeviceQueueInfo2* info, VkQueue* q) {
  n_vkGetDeviceQueue2(d, info, q);
  remember_queue(*q, info->queueFamilyIndex);
}

static VkResult VKAPI_CALL cap_CreateSwapchainKHR(VkDevice d, const VkSwapchainCreateInfoKHR* ci, const VkAllocationCallbacks* alloc,
                                                  VkSwapchainKHR* out) {
  VkSwapchainCreateInfoKHR copyable = *ci;
  copyable.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  VkResult r = n_vkCreateSwapchainKHR(d, &copyable, alloc, out);
  if (r != VK_SUCCESS) return n_vkCreateSwapchainKHR(d, ci, alloc, out); /* not copyable here: no recording */
  g_sc.handle = *out, g_sc.format = ci->imageFormat, g_sc.extent = ci->imageExtent, g_sc.n = 0;
  return r;
}

static VkResult VKAPI_CALL cap_GetSwapchainImagesKHR(VkDevice d, VkSwapchainKHR sc, uint32_t* n, VkImage* images) {
  VkResult r = n_vkGetSwapchainImagesKHR(d, sc, n, images);
  if (images && sc == g_sc.handle && r == VK_SUCCESS && *n <= 16) memcpy(g_sc.images, images, *n * sizeof *images), g_sc.n = *n;
  return r;
}

/* FFmpeg's name for the swapchain's pixels; the alpha byte is padding. */
static const char* pixel_format(VkFormat f) {
  if (f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_B8G8R8A8_SRGB) return "bgr0";
  if (f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_R8G8B8A8_SRGB) return "rgb0";
  return NULL;
}

static int memory_type(uint32_t bits) {
  VkPhysicalDeviceMemoryProperties p;
  n_vkGetPhysicalDeviceMemoryProperties(g_phys, &p);
  const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  for (int cached = 1; cached >= 0; --cached) /* cached memory reads much faster from the CPU */
    for (uint32_t i = 0; i < p.memoryTypeCount; ++i) {
      VkMemoryPropertyFlags f = p.memoryTypes[i].propertyFlags;
      if (bits >> i & 1 && (f & want) == want && (!cached || f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) return (int)i;
    }
  return -1;
}

/* The command buffer, fence and a host buffer of `size` bytes, made once (the buffer again when the size changes). */
static int cap_setup(VkQueue q, VkDeviceSize size) {
  uint32_t family = UINT32_MAX;
  for (size_t i = 0; i < sizeof g_queues / sizeof *g_queues; ++i)
    if (g_queues[i].queue == q) family = g_queues[i].family;
  if (g_cap.family == UINT32_MAX && family != UINT32_MAX) {
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0};
    if (n_vkCreateCommandPool(g_dev, &pi, NULL, &g_cap.pool) || (ai.commandPool = g_cap.pool, n_vkAllocateCommandBuffers(g_dev, &ai, &g_cap.cmd)) ||
        (n_set_loader_data && n_set_loader_data(g_dev, g_cap.cmd)) || n_vkCreateFence(g_dev, &fi, NULL, &g_cap.fence))
      return fprintf(stderr, "oacam: could not make the frame copy\n"), 0;
    g_cap.family = family;
  }
  if (family == UINT32_MAX || family != g_cap.family) return 0;
  if (g_cap.size != size) {
    if (g_cap.buf) n_vkDestroyBuffer(g_dev, g_cap.buf, NULL), n_vkFreeMemory(g_dev, g_cap.mem, NULL);
    g_cap.buf = VK_NULL_HANDLE, g_cap.mem = VK_NULL_HANDLE, g_cap.size = 0;
    free(g_cap.last);
    if (!(g_cap.last = malloc(size))) return fprintf(stderr, "oacam: no memory for the frame copy\n"), 0;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkMemoryRequirements req;
    if (n_vkCreateBuffer(g_dev, &bi, NULL, &g_cap.buf)) return 0;
    n_vkGetBufferMemoryRequirements(g_dev, g_cap.buf, &req);
    int type = memory_type(req.memoryTypeBits);
    VkMemoryAllocateInfo mi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)type};
    if (type < 0 || n_vkAllocateMemory(g_dev, &mi, NULL, &g_cap.mem) || n_vkBindBufferMemory(g_dev, g_cap.buf, g_cap.mem, 0) ||
        n_vkMapMemory(g_dev, g_cap.mem, 0, VK_WHOLE_SIZE, 0, &g_cap.data))
      return fprintf(stderr, "oacam: no host memory for the frame copy\n"), 0;
    g_cap.size = size;
  }
  return 1;
}

static void record_copy(VkImage image, VkExtent2D e) {
  VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageMemoryBarrier to_copy = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_READ_BIT,
                                  VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, all};
  VkImageMemoryBarrier to_present = to_copy;
  to_present.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT, to_present.dstAccessMask = 0;
  to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  VkBufferMemoryBarrier to_host = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT,
                                   VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, g_cap.buf, 0, VK_WHOLE_SIZE};
  VkBufferImageCopy region = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {e.width, e.height, 1}};
  VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
  n_vkBeginCommandBuffer(g_cap.cmd, &begin);
  n_vkCmdPipelineBarrier(g_cap.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &to_copy);
  n_vkCmdCopyImageToBuffer(g_cap.cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_cap.buf, 1, &region);
  n_vkCmdPipelineBarrier(g_cap.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 0,
                         NULL, 1, &to_host, 1, &to_present);
  n_vkEndCommandBuffer(g_cap.cmd);
}

/* Submits the copy of the presented image: it waits for the game's rendering, and signals `done` for the present. */
static int copy_frame(VkQueue q, const VkPresentInfoKHR* pi, uint32_t image, VkDeviceSize size) {
  VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0};
  VkPipelineStageFlags stages[16];
  if (pi->waitSemaphoreCount > 16 || !cap_setup(q, size)) return 0;
  if (!g_cap.done[image] && n_vkCreateSemaphore(g_dev, &si, NULL, &g_cap.done[image])) return 0;
  for (uint32_t i = 0; i < pi->waitSemaphoreCount; ++i) stages[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;
  record_copy(g_sc.images[image], g_sc.extent);
  VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, pi->waitSemaphoreCount, pi->pWaitSemaphores, stages, 1, &g_cap.cmd, 1, &g_cap.done[image]};
  return n_vkQueueSubmit(q, 1, &submit, g_cap.fence) == VK_SUCCESS;
}

static uint64_t pixels_hash(const void* p, VkDeviceSize n) {
  const uint64_t* w = p;
  uint64_t h = 1469598103934665603ull; /* FNV-1a over 8-byte words */
  for (VkDeviceSize i = 0; i < n / 8; ++i) h = (h ^ w[i]) * 1099511628211ull;
  return h;
}

static VkResult VKAPI_CALL cap_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR* pi) {
  static int warned;
  char cmd[4096];
  unsigned take = 0;
  const char* fmt = pixel_format(g_sc.format);
  const char* exe = getenv("OACAM_FFMPEG");
  int one = pi->swapchainCount == 1 && pi->pSwapchains[0] == g_sc.handle && pi->pImageIndices[0] < g_sc.n;
  int want = one && fmt && streams_ffmpeg(&oacam_streams, g_sc.extent.width, g_sc.extent.height, fmt, exe ? exe : "ffmpeg", cmd, sizeof cmd, &take);
  if (one && !fmt && !warned++) fprintf(stderr, "oacam: swapchain format %d is not recordable\n", g_sc.format);
  if (g_cap.pipe && (!want || take != g_cap.take_id)) pclose(g_cap.pipe), g_cap.pipe = NULL; /* the take ended */
  if (want && take != g_cap.take_id) {
    char sh[sizeof cmd + 48];
    /* FFmpeg must not load the game's libraries (CS2's libmpg123 is too old for it) or liboacam */
    snprintf(sh, sizeof sh, "unset LD_PRELOAD LD_LIBRARY_PATH; exec %s", cmd);
    signal(SIGPIPE, SIG_IGN); /* if FFmpeg quits, a write fails instead of killing the game */
    g_cap.pipe = popen(sh, "w"), g_cap.take_id = take;
    memset(g_cap.drawn, 0, sizeof g_cap.drawn);
    fprintf(stderr, "oacam: recording: %s%s\n", cmd, g_cap.pipe ? "" : " (could not start)");
  }
  VkDeviceSize size = (VkDeviceSize)g_sc.extent.width * g_sc.extent.height * 4;
  uint32_t image = one ? pi->pImageIndices[0] : 0;
  /* A frame missing from a take would shift every frame after it, so a frame that can't be copied ends the take. */
  if (g_cap.pipe && !copy_frame(q, pi, image, size))
    fprintf(stderr, "oacam: could not copy the frame, the take ends here\n"), pclose(g_cap.pipe), g_cap.pipe = NULL;
  if (!g_cap.pipe) return n_vkQueuePresentKHR(q, pi);
  VkPresentInfoKHR after = *pi;
  after.waitSemaphoreCount = 1, after.pWaitSemaphores = &g_cap.done[image];
  VkResult r = n_vkQueuePresentKHR(q, &after);
  n_vkWaitForFences(g_dev, 1, &g_cap.fence, VK_TRUE, UINT64_MAX);
  n_vkResetFences(g_dev, 1, &g_cap.fence);
  /* CS2 sometimes presents an image again without drawing it (seen on Mesa Dozen, with the game's "looped for 21
     iterations without a present event"). The take then repeats the last frame: one frame per step of game time,
     without flashing back to an older one. */
  uint64_t h = pixels_hash(g_cap.data, size);
  int again = h == g_cap.drawn[image];
  g_cap.drawn[image] = h;
  if (!again) memcpy(g_cap.last, g_cap.data, size);
  if (fwrite(g_cap.last, 1, size, g_cap.pipe) != size) {
    fprintf(stderr, "oacam: FFmpeg stopped taking frames, the take ends here\n");
    pclose(g_cap.pipe), g_cap.pipe = NULL;
  }
  return r;
}

static PFN_vkVoidFunction VKAPI_CALL cap_GetInstanceProcAddr(VkInstance instance, const char* name);
static PFN_vkVoidFunction VKAPI_CALL cap_GetDeviceProcAddr(VkDevice device, const char* name);

static PFN_vkVoidFunction ours(const char* name) {
  static const struct { const char* name; PFN_vkVoidFunction fn; } fns[] = {
      {"vkGetInstanceProcAddr", (PFN_vkVoidFunction)cap_GetInstanceProcAddr},
      {"vkGetDeviceProcAddr", (PFN_vkVoidFunction)cap_GetDeviceProcAddr},
      {"vkCreateInstance", (PFN_vkVoidFunction)cap_CreateInstance},
      {"vkCreateDevice", (PFN_vkVoidFunction)cap_CreateDevice},
      {"vkGetDeviceQueue", (PFN_vkVoidFunction)cap_GetDeviceQueue},
      {"vkGetDeviceQueue2", (PFN_vkVoidFunction)cap_GetDeviceQueue2},
      {"vkCreateSwapchainKHR", (PFN_vkVoidFunction)cap_CreateSwapchainKHR},
      {"vkGetSwapchainImagesKHR", (PFN_vkVoidFunction)cap_GetSwapchainImagesKHR},
      {"vkQueuePresentKHR", (PFN_vkVoidFunction)cap_QueuePresentKHR}};
  for (size_t i = 0; i < sizeof fns / sizeof *fns; ++i)
    if (!strcmp(name, fns[i].name)) return fns[i].fn;
  return NULL;
}

/* Ours where the next layer has the function too, so the game still sees what the driver lacks as missing. */
static PFN_vkVoidFunction VKAPI_CALL cap_GetInstanceProcAddr(VkInstance instance, const char* name) {
  PFN_vkVoidFunction fn = ours(name);
  if (fn && (!strcmp(name, "vkCreateInstance") || !strcmp(name, "vkGetInstanceProcAddr"))) return fn;
  PFN_vkVoidFunction next = n_gipa ? n_gipa(instance, name) : NULL;
  return fn && next ? fn : next;
}

static PFN_vkVoidFunction VKAPI_CALL cap_GetDeviceProcAddr(VkDevice device, const char* name) {
  PFN_vkVoidFunction fn = ours(name), next = n_gdpa(device, name);
  return fn && next ? fn : next;
}

__attribute__((visibility("default"))) VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* v) {
  if (v->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT || v->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
  v->loaderLayerInterfaceVersion = 2;
  v->pfnGetInstanceProcAddr = cap_GetInstanceProcAddr;
  v->pfnGetDeviceProcAddr = cap_GetDeviceProcAddr;
  v->pfnGetPhysicalDeviceProcAddr = NULL;
  return VK_SUCCESS;
}
