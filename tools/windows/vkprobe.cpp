// SPDX-License-Identifier: GPL-2.0
//
// vkprobe: what vulkaninfo says about the Mali under panvk, then a little
// GPU work through it, with no Vulkan loader in between.
//
//   vkprobe.exe [<path to the ICD DLL> | loader] [--emulated] [--as-is]
//               [--window <seconds> [--present fifo|mailbox|immediate] [--resize]]
//               [--again] [--recover <seconds>] [--presentation]
//               [--enumerate] [--devices <n>]
//   vkprobe.exe [<path to the ICD DLL> | loader] --pipeline <file.vkpl or wildcard>
//
// The first argument is the ICD to load (malivk_arm64.dll, or Mesa's
// vulkan_panfrost.dll in CI). The tool asks it for vk_icdGetInstanceProcAddr
// itself, so it runs where no vulkan-1.dll is installed (Windows before 24H2)
// and tests the driver alone. "loader" instead loads vulkan-1.dll, which
// finds the driver the way a real program does (VulkanDriverName in the
// adapter's key, or VK_DRIVER_FILES). Without an argument: malivk_arm64.dll
// next to the tool (malivk_x64.dll, malivk_x86.dll for those builds), else
// "loader".
//
// panvk turns the G52 (Bifrost v7) down unless PAN_I_WANT_A_BROKEN_VULKAN_DRIVER
// is set; the tool sets it in its own environment before the driver is
// loaded. --as-is leaves the environment alone: what any program gets.
//
// It prints, in order:
//   - the instance version, the physical devices, and for the first one its
//     properties, the LUID, some limits, the features DXVK-class programs
//     ask for, memory heaps and types, queue families, a few formats and
//     every device extension;
//   - fences and events before and after GPU work: an unsubmitted fence
//     must read "not ready" and time out at once, a submitted one must
//     signal, a host-set event must read set (these hold on the emulated
//     driver too);
//   - a fill and a copy of a buffer, checked on the CPU;
//   - a render pass that clears a 256x256 image, copied to a buffer and
//     checked: tiled, linear, and with a square drawn on top (the clear
//     needs the fragment queue only, the square the vertex/tiler queue and
//     the tiler heap too). Each image is read twice, in the command buffer
//     that drew it and in one of its own after the fence: only the first
//     wrong is a wait that got lost, both wrong is a draw that never
//     reached memory. A first round without the subpass dependency such a
//     copy needs is printed and not judged;
//   - 32 compute dispatches in 32 submits, each reading what the one before
//     wrote and held back only by a semaphore, checked at the end;
//   - 64 dispatches in one command buffer that use workgroup shared memory
//     and may all overlap (one barrier, in the middle): each workgroup
//     fills its shared memory, reads it back 24 times and says if anybody
//     else wrote into it. Three sizes of shared memory take turns;
//   - with --window <s>: a window, a Win32 surface, a swap chain, and
//     frames cleared to a cycling colour and presented for that long, with
//     the rate. --present picks the mode (FIFO without it); --resize makes
//     the window another size twice a second, and each time a new swap chain
//     from the old one;
//   - with --again: the VkDevice is destroyed, another made on the same
//     VkInstance, and the fill and copy repeated on it, three times;
//   - with --recover <s>: a fill every 20 ms for that long, checked. When the
//     device is lost (restart the display adapter meanwhile), it does what a
//     program should: destroys the VkDevice and makes another on the same
//     VkInstance. Good if the last fill was, on whatever device;
//   - with --enumerate: nothing after the first of these. No VkDevice is
//     made, as in a program that only looks whether there is Vulkan;
//   - with --devices <n>: n VkDevices held at once, a fill and a copy on each,
//     then one more after all of them are gone. The driver has four queues
//     for the whole machine: what goes beyond must be refused with
//     VK_ERROR_TOO_MANY_OBJECTS and leave the others working;
//   - with --presentation: no Vulkan. Whether Windows would let a program
//     present buffers of its own (IPresentationManager) on the default
//     adapter's Direct3D 11 driver, for docs/VULKAN.md.
//
// --emulated: the GPU executes nothing (MALIKM_FAKE): the buffer and image
// contents are printed but not judged. Everything else still is.
//
// --pipeline: no GPU work. Compiles the compute pipelines our build of
// llama.cpp wrote with GGML_VK_DUMP_DIR set (vulkan-apps.yml) and prints the
// time and the driver's statistics for each.
//
// Exit code: 0 all good; 1 a GPU result was wrong; 2 no Vulkan device;
// 3 a fence or event answered wrongly; 4 a Vulkan call failed; 5 the
// window or swap chain could not be made; 100 the driver did not load.
//
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <d3d11.h>
#include <presentation.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

typedef VkResult(VKAPI_PTR *PFN_negotiate)(uint32_t *);

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance inst;
static VkDevice dev;
static PFN_vkGetDeviceProcAddr gdpa;
static int emulated;

#define IFN(n) static PFN_##n p##n
#define DFN(n) static PFN_##n p##n
IFN(vkCreateInstance);
IFN(vkEnumerateInstanceVersion);
IFN(vkEnumerateInstanceExtensionProperties);
IFN(vkEnumeratePhysicalDevices);
IFN(vkGetPhysicalDeviceProperties);
IFN(vkGetPhysicalDeviceProperties2KHR);
IFN(vkGetPhysicalDeviceFeatures);
IFN(vkGetPhysicalDeviceFeatures2KHR);
IFN(vkGetPhysicalDeviceMemoryProperties);
IFN(vkGetPhysicalDeviceMemoryProperties2KHR);
IFN(vkGetPhysicalDeviceSurfacePresentModesKHR);
IFN(vkGetPhysicalDeviceQueueFamilyProperties);
IFN(vkGetPhysicalDeviceFormatProperties);
IFN(vkEnumerateDeviceExtensionProperties);
IFN(vkCreateDevice);
IFN(vkGetDeviceProcAddr);
IFN(vkCreateWin32SurfaceKHR);
IFN(vkGetPhysicalDeviceSurfaceSupportKHR);
IFN(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
IFN(vkGetPhysicalDeviceSurfaceFormatsKHR);
IFN(vkDestroySurfaceKHR);
IFN(vkDestroyInstance);
DFN(vkGetDeviceQueue);
DFN(vkCreateBuffer);
DFN(vkGetBufferMemoryRequirements);
DFN(vkAllocateMemory);
DFN(vkBindBufferMemory);
DFN(vkMapMemory);
DFN(vkCreateCommandPool);
DFN(vkAllocateCommandBuffers);
DFN(vkBeginCommandBuffer);
DFN(vkEndCommandBuffer);
DFN(vkCmdFillBuffer);
DFN(vkCmdCopyBuffer);
DFN(vkCmdPipelineBarrier);
DFN(vkCmdBeginRenderPass);
DFN(vkCmdEndRenderPass);
DFN(vkCmdCopyImageToBuffer);
DFN(vkCmdClearAttachments);
DFN(vkQueueSubmit);
DFN(vkQueueWaitIdle);
DFN(vkCreateFence);
DFN(vkGetFenceStatus);
DFN(vkWaitForFences);
DFN(vkResetFences);
DFN(vkCreateEvent);
DFN(vkGetEventStatus);
DFN(vkSetEvent);
DFN(vkResetEvent);
DFN(vkCreateImage);
DFN(vkGetImageMemoryRequirements);
DFN(vkBindImageMemory);
DFN(vkCreateImageView);
DFN(vkCreateRenderPass);
DFN(vkCreateFramebuffer);
DFN(vkDestroyFramebuffer);
DFN(vkDestroyImageView);
DFN(vkFreeCommandBuffers);
DFN(vkResetCommandBuffer);
DFN(vkCreateSemaphore);
DFN(vkCreateSwapchainKHR);
DFN(vkGetSwapchainImagesKHR);
DFN(vkAcquireNextImageKHR);
DFN(vkQueuePresentKHR);
DFN(vkDeviceWaitIdle);
DFN(vkCreateShaderModule);
DFN(vkCreateDescriptorSetLayout);
DFN(vkCreatePipelineLayout);
DFN(vkCreateComputePipelines);
DFN(vkCreateDescriptorPool);
DFN(vkAllocateDescriptorSets);
DFN(vkUpdateDescriptorSets);
DFN(vkCmdBindPipeline);
DFN(vkCmdBindDescriptorSets);
DFN(vkCmdPushConstants);
DFN(vkCmdDispatch);
DFN(vkDestroyPipeline);
DFN(vkDestroyShaderModule);
DFN(vkDestroySwapchainKHR);
DFN(vkDestroyDevice);
DFN(vkGetPipelineExecutableStatisticsKHR);

static void
load_instance_fns(VkInstance i)
{
#define L(n) p##n = (PFN_##n)gipa(i, #n)
   L(vkEnumeratePhysicalDevices);
   L(vkGetPhysicalDeviceProperties);
   L(vkGetPhysicalDeviceProperties2KHR);
   L(vkGetPhysicalDeviceFeatures);
   L(vkGetPhysicalDeviceFeatures2KHR);
   L(vkGetPhysicalDeviceMemoryProperties);
   L(vkGetPhysicalDeviceMemoryProperties2KHR);
   L(vkGetPhysicalDeviceSurfacePresentModesKHR);
   L(vkGetPhysicalDeviceQueueFamilyProperties);
   L(vkGetPhysicalDeviceFormatProperties);
   L(vkEnumerateDeviceExtensionProperties);
   L(vkCreateDevice);
   L(vkGetDeviceProcAddr);
   L(vkCreateWin32SurfaceKHR);
   L(vkGetPhysicalDeviceSurfaceSupportKHR);
   L(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
   L(vkGetPhysicalDeviceSurfaceFormatsKHR);
   L(vkDestroySurfaceKHR);
   L(vkDestroyInstance);
#undef L
}

static int
load_device_fns(VkDevice d)
{
   int missing = 0;
#define L(n)                                               \
   do {                                                    \
      p##n = (PFN_##n)pvkGetDeviceProcAddr(d, #n);         \
      if (!p##n) {                                         \
         printf("device function %s: not found\n", #n);    \
         missing++;                                        \
      }                                                    \
   } while (0)
   L(vkGetDeviceQueue);
   L(vkCreateBuffer);
   L(vkGetBufferMemoryRequirements);
   L(vkAllocateMemory);
   L(vkBindBufferMemory);
   L(vkMapMemory);
   L(vkCreateCommandPool);
   L(vkAllocateCommandBuffers);
   L(vkBeginCommandBuffer);
   L(vkEndCommandBuffer);
   L(vkCmdFillBuffer);
   L(vkCmdCopyBuffer);
   L(vkCmdPipelineBarrier);
   L(vkCmdBeginRenderPass);
   L(vkCmdEndRenderPass);
   L(vkCmdCopyImageToBuffer);
   L(vkCmdClearAttachments);
   L(vkQueueSubmit);
   L(vkQueueWaitIdle);
   L(vkCreateFence);
   L(vkGetFenceStatus);
   L(vkWaitForFences);
   L(vkResetFences);
   L(vkCreateEvent);
   L(vkGetEventStatus);
   L(vkSetEvent);
   L(vkResetEvent);
   L(vkCreateImage);
   L(vkGetImageMemoryRequirements);
   L(vkBindImageMemory);
   L(vkCreateImageView);
   L(vkCreateRenderPass);
   L(vkCreateFramebuffer);
   L(vkDestroyFramebuffer);
   L(vkDestroyImageView);
   L(vkFreeCommandBuffers);
   L(vkResetCommandBuffer);
   L(vkCreateShaderModule);
   L(vkCreateDescriptorSetLayout);
   L(vkCreatePipelineLayout);
   L(vkCreateComputePipelines);
   L(vkCreateDescriptorPool);
   L(vkAllocateDescriptorSets);
   L(vkUpdateDescriptorSets);
   L(vkCmdBindPipeline);
   L(vkCmdBindDescriptorSets);
   L(vkCmdPushConstants);
   L(vkCmdDispatch);
   L(vkDestroyPipeline);
   L(vkDestroyShaderModule);
   L(vkCreateSemaphore);
   L(vkDeviceWaitIdle);
   L(vkDestroyDevice);
#undef L
   return missing;
}

static const char *
vkr(VkResult r)
{
   switch (r) {
   case VK_SUCCESS: return "VK_SUCCESS";
   case VK_NOT_READY: return "VK_NOT_READY";
   case VK_TIMEOUT: return "VK_TIMEOUT";
   case VK_EVENT_SET: return "VK_EVENT_SET";
   case VK_EVENT_RESET: return "VK_EVENT_RESET";
   case VK_INCOMPLETE: return "VK_INCOMPLETE";
   case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
   case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
   case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
   case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
   case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
   case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
   case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
   case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
   case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
   case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
   case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
   case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
   default: return "?";
   }
}

#define CHECK(call)                                                        \
   do {                                                                    \
      VkResult r_ = (call);                                                \
      if (r_ != VK_SUCCESS) {                                              \
         printf("FAILED: %s = %d (%s), line %d\n", #call, r_, vkr(r_), __LINE__); \
         fflush(stdout);                                                   \
         exit(4);                                                          \
      }                                                                    \
   } while (0)

static VkPhysicalDeviceMemoryProperties memprops;

static uint32_t
mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < memprops.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (memprops.memoryTypes[i].propertyFlags & want) == want)
         return i;
   return UINT32_MAX;
}

struct hbuf {
   VkBuffer buf;
   VkDeviceMemory mem;
   void *map;
};

static hbuf
host_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
   hbuf b = {};
   VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
   bi.size = size;
   bi.usage = usage;
   CHECK(pvkCreateBuffer(dev, &bi, NULL, &b.buf));
   VkMemoryRequirements req;
   pvkGetBufferMemoryRequirements(dev, b.buf, &req);
   VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
   ai.allocationSize = req.size;
   ai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (ai.memoryTypeIndex == UINT32_MAX) {
      printf("FAILED: no host-visible coherent memory type for a buffer (bits 0x%x)\n",
             req.memoryTypeBits);
      exit(4);
   }
   CHECK(pvkAllocateMemory(dev, &ai, NULL, &b.mem));
   CHECK(pvkBindBufferMemory(dev, b.buf, b.mem, 0));
   CHECK(pvkMapMemory(dev, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map));
   return b;
}

static VkQueue queue;
static VkCommandPool pool;

static VkCommandBuffer
begin_cmd(void)
{
   VkCommandBuffer cb;
   VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
   ai.commandPool = pool;
   ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   ai.commandBufferCount = 1;
   CHECK(pvkAllocateCommandBuffers(dev, &ai, &cb));
   VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
   bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   CHECK(pvkBeginCommandBuffer(cb, &bi));
   return cb;
}

static void
submit_wait(VkCommandBuffer cb, VkFence fence)
{
   CHECK(pvkEndCommandBuffer(cb));
   VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
   si.commandBufferCount = 1;
   si.pCommandBuffers = &cb;
   CHECK(pvkQueueSubmit(queue, 1, &si, fence));
   CHECK(pvkWaitForFences(dev, 1, &fence, VK_TRUE, 10ull * 1000 * 1000 * 1000));
}

static int sync_bad;

static void
expect(const char *what, VkResult got, VkResult want)
{
   printf("  %-44s %s%s\n", what, vkr(got), got == want ? "" : "   <-- wrong");
   if (got != want)
      sync_bad = 1;
}

static void
print_device(VkPhysicalDevice pd)
{
   VkPhysicalDeviceProperties p;
   pvkGetPhysicalDeviceProperties(pd, &p);
   printf("device: %s\n", p.deviceName);
   printf("  apiVersion %u.%u.%u, driverVersion 0x%x, vendor 0x%x, device 0x%x, type %d\n",
          VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion),
          VK_API_VERSION_PATCH(p.apiVersion), p.driverVersion, p.vendorID, p.deviceID,
          p.deviceType);
   if (pvkGetPhysicalDeviceProperties2KHR) {
      VkPhysicalDeviceIDProperties id = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
      VkPhysicalDeviceDriverProperties drv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
      id.pNext = &drv;
      VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
      p2.pNext = &id;
      pvkGetPhysicalDeviceProperties2KHR(pd, &p2);
      printf("  driver: %s, %s; conformance %u.%u.%u.%u\n", drv.driverName, drv.driverInfo,
             drv.conformanceVersion.major, drv.conformanceVersion.minor,
             drv.conformanceVersion.subminor, drv.conformanceVersion.patch);
      printf("  LUID valid %u: %02x%02x%02x%02x-%02x%02x%02x%02x, node mask %u\n",
             id.deviceLUIDValid, id.deviceLUID[7], id.deviceLUID[6], id.deviceLUID[5],
             id.deviceLUID[4], id.deviceLUID[3], id.deviceLUID[2], id.deviceLUID[1],
             id.deviceLUID[0], id.deviceNodeMask);
   }
   const VkPhysicalDeviceLimits &l = p.limits;
   printf("  limits: image2D %u, image3D %u, cube %u, layers %u, texel buffer %u\n",
          l.maxImageDimension2D, l.maxImageDimension3D, l.maxImageDimensionCube,
          l.maxImageArrayLayers, l.maxTexelBufferElements);
   printf("          UBO range %u, SSBO range %u, push constants %u, allocations %u\n",
          l.maxUniformBufferRange, l.maxStorageBufferRange, l.maxPushConstantsSize,
          l.maxMemoryAllocationCount);
   printf("          bound sets %u, samplers/stage %u, vertex attributes %u, color attachments %u\n",
          l.maxBoundDescriptorSets, l.maxPerStageDescriptorSamplers, l.maxVertexInputAttributes,
          l.maxColorAttachments);
   printf("          compute WG %u x %u x %u, invocations %u, shared %u; viewports %u\n",
          l.maxComputeWorkGroupSize[0], l.maxComputeWorkGroupSize[1],
          l.maxComputeWorkGroupSize[2], l.maxComputeWorkGroupInvocations,
          l.maxComputeSharedMemorySize, l.maxViewports);
   printf("          timestampPeriod %.3f, framebuffer samples 0x%x\n", l.timestampPeriod,
          l.framebufferColorSampleCounts);

   VkPhysicalDeviceFeatures f;
   pvkGetPhysicalDeviceFeatures(pd, &f);
   printf("  features: geometryShader %u, tessellationShader %u, multiViewport %u, "
          "shaderClipDistance %u, fillModeNonSolid %u,\n"
          "            depthClamp %u, dualSrcBlend %u, logicOp %u, independentBlend %u, "
          "imageCubeArray %u, BC %u, ETC2 %u, ASTC %u,\n"
          "            pipelineStatisticsQuery %u, occlusionQueryPrecise %u, "
          "fragmentStoresAndAtomics %u, robustBufferAccess %u\n",
          f.geometryShader, f.tessellationShader, f.multiViewport, f.shaderClipDistance,
          f.fillModeNonSolid, f.depthClamp, f.dualSrcBlend, f.logicOp, f.independentBlend,
          f.imageCubeArray, f.textureCompressionBC, f.textureCompressionETC2,
          f.textureCompressionASTC_LDR, f.pipelineStatisticsQuery, f.occlusionQueryPrecise,
          f.fragmentStoresAndAtomics, f.robustBufferAccess);

   pvkGetPhysicalDeviceMemoryProperties(pd, &memprops);
   for (uint32_t i = 0; i < memprops.memoryHeapCount; i++)
      printf("  heap %u: %llu MiB, flags 0x%x\n", i,
             (unsigned long long)(memprops.memoryHeaps[i].size >> 20),
             memprops.memoryHeaps[i].flags);
   for (uint32_t i = 0; i < memprops.memoryTypeCount; i++) {
      VkMemoryPropertyFlags fl = memprops.memoryTypes[i].propertyFlags;
      printf("  memory type %u: heap %u,%s%s%s%s\n", i, memprops.memoryTypes[i].heapIndex,
             fl & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? " DEVICE_LOCAL" : "",
             fl & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? " HOST_VISIBLE" : "",
             fl & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? " HOST_COHERENT" : "",
             fl & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? " HOST_CACHED" : "");
   }
   if (pvkGetPhysicalDeviceMemoryProperties2KHR) {
      VkPhysicalDeviceMemoryBudgetPropertiesEXT mb = {
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
      VkPhysicalDeviceMemoryProperties2 mp2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &mb};
      pvkGetPhysicalDeviceMemoryProperties2KHR(pd, &mp2);
      printf("  memory budget: %llu MiB, used %llu MiB\n", (unsigned long long)(mb.heapBudget[0] >> 20),
             (unsigned long long)(mb.heapUsage[0] >> 20));
   }

   uint32_t nq = 0;
   pvkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
   VkQueueFamilyProperties qf[8];
   if (nq > 8)
      nq = 8;
   pvkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
   for (uint32_t i = 0; i < nq; i++)
      printf("  queue family %u: %u queue(s), flags 0x%x, timestamp bits %u\n", i,
             qf[i].queueCount, qf[i].queueFlags, qf[i].timestampValidBits);

   static const struct { VkFormat f; const char *n; } fmts[] = {
      {VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM"},
      {VK_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM"},
      {VK_FORMAT_B8G8R8A8_SRGB, "B8G8R8A8_SRGB"},
      {VK_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16_SFLOAT"},
      {VK_FORMAT_R32_SFLOAT, "R32_SFLOAT"},
      {VK_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT"},
      {VK_FORMAT_D32_SFLOAT, "D32_SFLOAT"},
      {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, "BC1_RGBA_UNORM"},
      {VK_FORMAT_BC3_UNORM_BLOCK, "BC3_UNORM"},
      {VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, "ETC2_R8G8B8A8_UNORM"},
      {VK_FORMAT_ASTC_4x4_UNORM_BLOCK, "ASTC_4x4_UNORM"},
   };
   for (const auto &x : fmts) {
      VkFormatProperties fp;
      pvkGetPhysicalDeviceFormatProperties(pd, x.f, &fp);
      printf("  format %-22s optimal 0x%05x linear 0x%05x buffer 0x%05x\n", x.n,
             fp.optimalTilingFeatures, fp.linearTilingFeatures, fp.bufferFeatures);
   }

   uint32_t ne = 0;
   pvkEnumerateDeviceExtensionProperties(pd, NULL, &ne, NULL);
   VkExtensionProperties *ext = (VkExtensionProperties *)calloc(ne ? ne : 1, sizeof(*ext));
   pvkEnumerateDeviceExtensionProperties(pd, NULL, &ne, ext);
   printf("  %u device extensions:", ne);
   for (uint32_t i = 0; i < ne; i++)
      printf("%s%s", i % 3 ? "  " : "\n    ", ext[i].extensionName);
   printf("\n");
   free(ext);
}

static int
has_device_ext(VkPhysicalDevice pd, const char *name)
{
   uint32_t ne = 0;
   pvkEnumerateDeviceExtensionProperties(pd, NULL, &ne, NULL);
   VkExtensionProperties *ext = (VkExtensionProperties *)calloc(ne ? ne : 1, sizeof(*ext));
   pvkEnumerateDeviceExtensionProperties(pd, NULL, &ne, ext);
   int found = 0;
   for (uint32_t i = 0; i < ne && !found; i++)
      found = !strcmp(ext[i].extensionName, name);
   free(ext);
   return found;
}

static VkRenderPass
clear_pass(VkFormat fmt, VkImageLayout final_layout, bool copied_after)
{
   VkAttachmentDescription a = {};
   a.format = fmt;
   a.samples = VK_SAMPLE_COUNT_1_BIT;
   a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
   a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
   a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   a.finalLayout = final_layout;
   VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
   VkSubpassDescription sp = {};
   sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
   sp.colorAttachmentCount = 1;
   sp.pColorAttachments = &ref;
   VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
   ci.attachmentCount = 1;
   ci.pAttachments = &a;
   ci.subpassCount = 1;
   ci.pSubpasses = &sp;
   // A copy in the same command buffer has to wait for the pass. Without a
   // dependency the implicit one applies, and its dstStageMask is
   // BOTTOM_OF_PIPE: nothing waits. Queues that run in order hide that (the
   // G52); panvk copies on the G610's compute queue, beside the fragment one.
   VkSubpassDependency sd = {};
   sd.srcSubpass = 0;
   sd.dstSubpass = VK_SUBPASS_EXTERNAL;
   sd.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   sd.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
   sd.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   sd.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   ci.dependencyCount = copied_after ? 1 : 0;
   ci.pDependencies = &sd;
   VkRenderPass rp;
   CHECK(pvkCreateRenderPass(dev, &ci, NULL, &rp));
   return rp;
}

static VkImageView
view_of(VkImage img, VkFormat fmt)
{
   VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
   vi.image = img;
   vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
   vi.format = fmt;
   vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   vi.subresourceRange.levelCount = 1;
   vi.subresourceRange.layerCount = 1;
   VkImageView v;
   CHECK(pvkCreateImageView(dev, &vi, NULL, &v));
   return v;
}

// #version 450
// layout(local_size_x = 64) in;
// layout(set = 0, binding = 0) readonly buffer In { uint a[]; };
// layout(set = 0, binding = 1) writeonly buffer Out { uint b[]; };
// layout(push_constant) uniform Pc { uint k; };
// void main() { uint i = gl_GlobalInvocationID.x; b[i] = a[i] * k + i; }
static const uint32_t compute_spv[] = {
   0x07230203, 0x00010000, 0x0008000b, 0x0000002c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
   0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
   0x0006000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x00060010, 0x00000004,
   0x00000011, 0x00000040, 0x00000001, 0x00000001, 0x00040047, 0x0000000b, 0x0000000b, 0x0000001c,
   0x00040047, 0x00000010, 0x00000006, 0x00000004, 0x00030047, 0x00000011, 0x00000003, 0x00040048,
   0x00000011, 0x00000000, 0x00000019, 0x00050048, 0x00000011, 0x00000000, 0x00000023, 0x00000000,
   0x00030047, 0x00000013, 0x00000019, 0x00040047, 0x00000013, 0x00000021, 0x00000001, 0x00040047,
   0x00000013, 0x00000022, 0x00000000, 0x00040047, 0x00000017, 0x00000006, 0x00000004, 0x00030047,
   0x00000018, 0x00000003, 0x00040048, 0x00000018, 0x00000000, 0x00000018, 0x00050048, 0x00000018,
   0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x0000001a, 0x00000018, 0x00040047, 0x0000001a,
   0x00000021, 0x00000000, 0x00040047, 0x0000001a, 0x00000022, 0x00000000, 0x00030047, 0x0000001f,
   0x00000002, 0x00050048, 0x0000001f, 0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x0000002b,
   0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015,
   0x00000006, 0x00000020, 0x00000000, 0x00040017, 0x00000009, 0x00000006, 0x00000003, 0x00040020,
   0x0000000a, 0x00000001, 0x00000009, 0x0004003b, 0x0000000a, 0x0000000b, 0x00000001, 0x0004002b,
   0x00000006, 0x0000000c, 0x00000000, 0x00040020, 0x0000000d, 0x00000001, 0x00000006, 0x0003001d,
   0x00000010, 0x00000006, 0x0003001e, 0x00000011, 0x00000010, 0x00040020, 0x00000012, 0x00000002,
   0x00000011, 0x0004003b, 0x00000012, 0x00000013, 0x00000002, 0x00040015, 0x00000014, 0x00000020,
   0x00000001, 0x0004002b, 0x00000014, 0x00000015, 0x00000000, 0x0003001d, 0x00000017, 0x00000006,
   0x0003001e, 0x00000018, 0x00000017, 0x00040020, 0x00000019, 0x00000002, 0x00000018, 0x0004003b,
   0x00000019, 0x0000001a, 0x00000002, 0x00040020, 0x0000001c, 0x00000002, 0x00000006, 0x0003001e,
   0x0000001f, 0x00000006, 0x00040020, 0x00000020, 0x00000009, 0x0000001f, 0x0004003b, 0x00000020,
   0x00000021, 0x00000009, 0x00040020, 0x00000022, 0x00000009, 0x00000006, 0x0004002b, 0x00000006,
   0x00000029, 0x00000040, 0x0004002b, 0x00000006, 0x0000002a, 0x00000001, 0x0006002c, 0x00000009,
   0x0000002b, 0x00000029, 0x0000002a, 0x0000002a, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
   0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x0000000d, 0x0000000e, 0x0000000b, 0x0000000c,
   0x0004003d, 0x00000006, 0x0000000f, 0x0000000e, 0x00060041, 0x0000001c, 0x0000001d, 0x0000001a,
   0x00000015, 0x0000000f, 0x0004003d, 0x00000006, 0x0000001e, 0x0000001d, 0x00050041, 0x00000022,
   0x00000023, 0x00000021, 0x00000015, 0x0004003d, 0x00000006, 0x00000024, 0x00000023, 0x00050084,
   0x00000006, 0x00000025, 0x0000001e, 0x00000024, 0x00050080, 0x00000006, 0x00000027, 0x00000025,
   0x0000000f, 0x00060041, 0x0000001c, 0x00000028, 0x00000013, 0x00000015, 0x0000000f, 0x0003003e,
   0x00000028, 0x00000027, 0x000100fd, 0x00010038,
};

// compute_spv over a pair of buffers, forth (set[0]) and back (set[1]).
struct chain {
   hbuf b[2];
   VkShaderModule sm;
   VkPipelineLayout pl;
   VkPipeline pipe;
   VkDescriptorSet set[2];
};

static void
chain_fill(chain *c, uint32_t words)
{
   for (int i = 0; i < 2; i++)
      for (uint32_t w = 0; w < words; w++)
         ((uint32_t *)c->b[i].map)[w] = i ? 0 : w ^ 0x5a5a;
}

static chain
chain_make(uint32_t words)
{
   chain c = {};
   for (int i = 0; i < 2; i++)
      c.b[i] = host_buffer(words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
   chain_fill(&c, words);
   VkDescriptorSetLayoutBinding lb[2] = {};
   for (uint32_t i = 0; i < 2; i++) {
      lb[i].binding = i;
      lb[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      lb[i].descriptorCount = 1;
      lb[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
   }
   VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
   li.bindingCount = 2;
   li.pBindings = lb;
   VkDescriptorSetLayout dsl;
   CHECK(pvkCreateDescriptorSetLayout(dev, &li, NULL, &dsl));
   VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
   VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
   pli.setLayoutCount = 1;
   pli.pSetLayouts = &dsl;
   pli.pushConstantRangeCount = 1;
   pli.pPushConstantRanges = &pr;
   CHECK(pvkCreatePipelineLayout(dev, &pli, NULL, &c.pl));
   VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
   smi.codeSize = sizeof(compute_spv);
   smi.pCode = compute_spv;
   CHECK(pvkCreateShaderModule(dev, &smi, NULL, &c.sm));
   VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
   cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
   cpi.stage.module = c.sm;
   cpi.stage.pName = "main";
   cpi.layout = c.pl;
   CHECK(pvkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, NULL, &c.pipe));
   VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4};
   VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
   dpi.maxSets = 2;
   dpi.poolSizeCount = 1;
   dpi.pPoolSizes = &ps;
   VkDescriptorPool dp;
   CHECK(pvkCreateDescriptorPool(dev, &dpi, NULL, &dp));
   for (int i = 0; i < 2; i++) {
      VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
      dai.descriptorPool = dp;
      dai.descriptorSetCount = 1;
      dai.pSetLayouts = &dsl;
      CHECK(pvkAllocateDescriptorSets(dev, &dai, &c.set[i]));
      VkDescriptorBufferInfo bi[2] = {{c.b[i].buf, 0, VK_WHOLE_SIZE}, {c.b[!i].buf, 0, VK_WHOLE_SIZE}};
      VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      wr.dstSet = c.set[i];
      wr.descriptorCount = 2;
      wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      wr.pBufferInfo = bi;
      pvkUpdateDescriptorSets(dev, 1, &wr, 0, NULL);
   }
   return c;
}

static void
chain_step(const chain *c, VkCommandBuffer cb, uint32_t s, uint32_t words)
{
   const uint32_t k = 3 + 2 * s;
   pvkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipe);
   pvkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->pl, 0, 1, &c->set[s & 1], 0, NULL);
   pvkCmdPushConstants(cb, c->pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &k);
   pvkCmdDispatch(cb, words / 64, 1, 1);
}

static void
chain_barrier(VkCommandBuffer cb, VkPipelineStageFlags to, VkAccessFlags access)
{
   VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
   mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
   mb.dstAccessMask = access;
   pvkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, to, 0, 1, &mb, 0, NULL, 0, NULL);
}

// x = x * k + i, 32 times over a buffer pair. Every step is a submit of its
// own that waits for the step before by a binary semaphore alone, so a wait
// the driver loses shows in the result. 1 if the result is wrong.
static int
compute_test(VkFence fence)
{
   const uint32_t words = 64 * 1024, steps = 32;
   chain c = chain_make(words);
   VkSemaphore sem[32];
   VkSemaphoreCreateInfo semi = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
   for (uint32_t s = 0; s < steps; s++)
      CHECK(pvkCreateSemaphore(dev, &semi, NULL, &sem[s]));

   LARGE_INTEGER freq, t0, t;
   QueryPerformanceFrequency(&freq);
   QueryPerformanceCounter(&t0);
   for (uint32_t s = 0; s < steps; s++) {
      VkCommandBuffer cb = begin_cmd();
      chain_step(&c, cb, s, words);
      if (s == steps - 1)
         chain_barrier(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
      CHECK(pvkEndCommandBuffer(cb));
      const VkPipelineStageFlags ws = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
      si.waitSemaphoreCount = s ? 1 : 0;
      si.pWaitSemaphores = s ? &sem[s - 1] : NULL;
      si.pWaitDstStageMask = &ws;
      si.commandBufferCount = 1;
      si.pCommandBuffers = &cb;
      si.signalSemaphoreCount = 1;
      si.pSignalSemaphores = &sem[s];
      CHECK(pvkQueueSubmit(queue, 1, &si, s == steps - 1 ? fence : VK_NULL_HANDLE));
   }
   CHECK(pvkWaitForFences(dev, 1, &fence, VK_TRUE, 10ull * 1000 * 1000 * 1000));
   CHECK(pvkResetFences(dev, 1, &fence));
   QueryPerformanceCounter(&t);
   pvkDestroyPipeline(dev, c.pipe, NULL);
   pvkDestroyShaderModule(dev, c.sm, NULL);

   const uint32_t *got = (const uint32_t *)c.b[steps & 1].map;
   uint32_t bad = 0, first = UINT32_MAX;
   for (uint32_t w = 0; w < words; w++) {
      uint32_t x = w ^ 0x5a5a;
      for (uint32_t s = 0; s < steps; s++)
         x = x * (3 + 2 * s) + w;
      if (got[w] != x && bad++ == 0)
         first = w;
   }
   printf("compute, %u chained submits: %s (%u of %u words wrong, first %d; %.1f ms)%s\n", steps,
          bad ? "WRONG" : "ok", bad, words, (int)first,
          (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart,
          emulated && bad ? ", not judged: emulated" : "");
   return bad && !emulated;
}

// The same steps as llama.cpp runs a graph with few nodes per submit: one
// recorded command buffer a step, kept and submitted again for the next
// graph, each with a vkQueueSubmit of its own, then an empty submit whose
// fence is polled. Only barriers order the steps. The command buffers stay
// alive, so their number (and that of their buffers) grows from line to
// line. A submit the driver drops leaves its step out of the result. 1 if a
// result is wrong; the lines after the first wrong one are not run.
static int
many_test(VkFence fence)
{
   const uint32_t words = 1024, rounds = 3;
   static const uint32_t counts[] = {8, 32, 64, 100, 150, 200, 300, 400};
   static VkCommandBuffer cbs[400];
   chain c = chain_make(words);
   uint32_t made = 0;

   for (uint32_t n : counts) {
      for (; made < n; made++) {
         VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
         ai.commandPool = pool;
         ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
         ai.commandBufferCount = 1;
         CHECK(pvkAllocateCommandBuffers(dev, &ai, &cbs[made]));
         VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
         CHECK(pvkBeginCommandBuffer(cbs[made], &bi));
         chain_step(&c, cbs[made], made, words);
         chain_barrier(cbs[made], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT);
         CHECK(pvkEndCommandBuffer(cbs[made]));
      }
      for (uint32_t r = 0; r < rounds; r++) {
         chain_fill(&c, words);
         for (uint32_t s = 0; s < n; s++) {
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cbs[s];
            CHECK(pvkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
         }
         CHECK(pvkQueueSubmit(queue, 0, NULL, fence));
         LARGE_INTEGER freq, t0, t;
         QueryPerformanceFrequency(&freq);
         QueryPerformanceCounter(&t0);
         VkResult st;
         do {
            st = pvkGetFenceStatus(dev, fence);
            QueryPerformanceCounter(&t);
         } while (st == VK_NOT_READY && t.QuadPart - t0.QuadPart < 10 * freq.QuadPart);
         CHECK(st);
         const uint32_t *got = (const uint32_t *)c.b[0].map;     // n is even
         uint32_t bad = 0;
         for (uint32_t w = 0; w < words; w++) {
            uint32_t x = w ^ 0x5a5a;
            for (uint32_t s = 0; s < n; s++)
               x = x * (3 + 2 * s) + w;
            bad += got[w] != x;
         }
         // The status of the device, which polling the fence does not ask for.
         CHECK(pvkWaitForFences(dev, 1, &fence, VK_TRUE, 0));
         CHECK(pvkResetFences(dev, 1, &fence));
         if (bad) {
            printf("many submits: WRONG (%u small submits, round %u: %u of %u words wrong)%s\n", n,
                   r + 1, bad, words, emulated ? ", not judged: emulated" : "");
            if (!emulated)
               return 1;
         }
      }
      if (!emulated)
         printf("many submits: ok (%u small submits, %u times)\n", n, rounds);
   }
   return 0;
}

// #version 450
// layout(local_size_x = 64) in;
// layout(constant_id = 0) const uint N = 1024;
// layout(set = 0, binding = 0) writeonly buffer Out { uint b[]; };
// layout(push_constant) uniform Pc { uint tag; uint base; };
// shared uint s[N];
// void main() {
//    uint me = gl_LocalInvocationIndex, mine = tag + (gl_WorkGroupID.x << 16), bad = 0;
//    for (uint r = 0; r < 24; r++) {
//       for (uint i = me; i < N; i += 64)
//          s[i] = mine + r + i;
//       barrier();
//       for (uint i = (me + 1 + r) % 64; i < N; i += 64)
//          bad += uint(s[i] != mine + r + i);
//       barrier();
//    }
//    b[base + gl_GlobalInvocationID.x] = bad == 0 ? mine + me : 0xbad00000 + bad;
// }
static const uint32_t shared_spv[] = {
   0x07230203, 0x00010000, 0x0008000b, 0x0000007c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
   0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
   0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000a, 0x00000017, 0x00000068,
   0x00060010, 0x00000004, 0x00000011, 0x00000040, 0x00000001, 0x00000001, 0x00030003, 0x00000002,
   0x000001c2, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00030005, 0x00000008, 0x0000656d,
   0x00080005, 0x0000000a, 0x4c5f6c67, 0x6c61636f, 0x6f766e49, 0x69746163, 0x6e496e6f, 0x00786564,
   0x00040005, 0x0000000c, 0x656e696d, 0x00000000, 0x00030005, 0x0000000d, 0x00006350, 0x00040006,
   0x0000000d, 0x00000000, 0x00676174, 0x00050006, 0x0000000d, 0x00000001, 0x65736162, 0x00000000,
   0x00030005, 0x0000000f, 0x00000000, 0x00060005, 0x00000017, 0x575f6c67, 0x476b726f, 0x70756f72,
   0x00004449, 0x00030005, 0x0000001e, 0x00646162, 0x00030005, 0x0000001f, 0x00000072, 0x00030005,
   0x00000029, 0x00000069, 0x00030005, 0x00000031, 0x0000004e, 0x00030005, 0x00000035, 0x00000073,
   0x00030005, 0x00000043, 0x00000069, 0x00030005, 0x00000063, 0x0074754f, 0x00040006, 0x00000063,
   0x00000000, 0x00000062, 0x00030005, 0x00000065, 0x00000000, 0x00080005, 0x00000068, 0x475f6c67,
   0x61626f6c, 0x766e496c, 0x7461636f, 0x496e6f69, 0x00000044, 0x00040047, 0x0000000a, 0x0000000b,
   0x0000001d, 0x00030047, 0x0000000d, 0x00000002, 0x00050048, 0x0000000d, 0x00000000, 0x00000023,
   0x00000000, 0x00050048, 0x0000000d, 0x00000001, 0x00000023, 0x00000004, 0x00040047, 0x00000017,
   0x0000000b, 0x0000001a, 0x00040047, 0x00000031, 0x00000001, 0x00000000, 0x00040047, 0x00000062,
   0x00000006, 0x00000004, 0x00030047, 0x00000063, 0x00000003, 0x00040048, 0x00000063, 0x00000000,
   0x00000019, 0x00050048, 0x00000063, 0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000065,
   0x00000019, 0x00040047, 0x00000065, 0x00000021, 0x00000000, 0x00040047, 0x00000065, 0x00000022,
   0x00000000, 0x00040047, 0x00000068, 0x0000000b, 0x0000001c, 0x00040047, 0x0000007b, 0x0000000b,
   0x00000019, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006,
   0x00000020, 0x00000000, 0x00040020, 0x00000007, 0x00000007, 0x00000006, 0x00040020, 0x00000009,
   0x00000001, 0x00000006, 0x0004003b, 0x00000009, 0x0000000a, 0x00000001, 0x0004001e, 0x0000000d,
   0x00000006, 0x00000006, 0x00040020, 0x0000000e, 0x00000009, 0x0000000d, 0x0004003b, 0x0000000e,
   0x0000000f, 0x00000009, 0x00040015, 0x00000010, 0x00000020, 0x00000001, 0x0004002b, 0x00000010,
   0x00000011, 0x00000000, 0x00040020, 0x00000012, 0x00000009, 0x00000006, 0x00040017, 0x00000015,
   0x00000006, 0x00000003, 0x00040020, 0x00000016, 0x00000001, 0x00000015, 0x0004003b, 0x00000016,
   0x00000017, 0x00000001, 0x0004002b, 0x00000006, 0x00000018, 0x00000000, 0x0004002b, 0x00000010,
   0x0000001b, 0x00000010, 0x0004002b, 0x00000006, 0x00000026, 0x00000018, 0x00020014, 0x00000027,
   0x00040032, 0x00000006, 0x00000031, 0x00000400, 0x0004001c, 0x00000033, 0x00000006, 0x00000031,
   0x00040020, 0x00000034, 0x00000004, 0x00000033, 0x0004003b, 0x00000034, 0x00000035, 0x00000004,
   0x00040020, 0x0000003c, 0x00000004, 0x00000006, 0x0004002b, 0x00000006, 0x0000003e, 0x00000040,
   0x0004002b, 0x00000006, 0x00000041, 0x00000002, 0x0004002b, 0x00000006, 0x00000042, 0x00000108,
   0x0004002b, 0x00000006, 0x00000045, 0x00000001, 0x0004002b, 0x00000010, 0x00000060, 0x00000001,
   0x0003001d, 0x00000062, 0x00000006, 0x0003001e, 0x00000063, 0x00000062, 0x00040020, 0x00000064,
   0x00000002, 0x00000063, 0x0004003b, 0x00000064, 0x00000065, 0x00000002, 0x0004003b, 0x00000016,
   0x00000068, 0x00000001, 0x0004002b, 0x00000006, 0x00000075, 0xbad00000, 0x00040020, 0x00000079,
   0x00000002, 0x00000006, 0x0006002c, 0x00000015, 0x0000007b, 0x0000003e, 0x00000045, 0x00000045,
   0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003b,
   0x00000007, 0x00000008, 0x00000007, 0x0004003b, 0x00000007, 0x0000000c, 0x00000007, 0x0004003b,
   0x00000007, 0x0000001e, 0x00000007, 0x0004003b, 0x00000007, 0x0000001f, 0x00000007, 0x0004003b,
   0x00000007, 0x00000029, 0x00000007, 0x0004003b, 0x00000007, 0x00000043, 0x00000007, 0x0004003b,
   0x00000007, 0x0000006e, 0x00000007, 0x0004003d, 0x00000006, 0x0000000b, 0x0000000a, 0x0003003e,
   0x00000008, 0x0000000b, 0x00050041, 0x00000012, 0x00000013, 0x0000000f, 0x00000011, 0x0004003d,
   0x00000006, 0x00000014, 0x00000013, 0x00050041, 0x00000009, 0x00000019, 0x00000017, 0x00000018,
   0x0004003d, 0x00000006, 0x0000001a, 0x00000019, 0x000500c4, 0x00000006, 0x0000001c, 0x0000001a,
   0x0000001b, 0x00050080, 0x00000006, 0x0000001d, 0x00000014, 0x0000001c, 0x0003003e, 0x0000000c,
   0x0000001d, 0x0003003e, 0x0000001e, 0x00000018, 0x0003003e, 0x0000001f, 0x00000018, 0x000200f9,
   0x00000020, 0x000200f8, 0x00000020, 0x000400f6, 0x00000022, 0x00000023, 0x00000000, 0x000200f9,
   0x00000024, 0x000200f8, 0x00000024, 0x0004003d, 0x00000006, 0x00000025, 0x0000001f, 0x000500b0,
   0x00000027, 0x00000028, 0x00000025, 0x00000026, 0x000400fa, 0x00000028, 0x00000021, 0x00000022,
   0x000200f8, 0x00000021, 0x0004003d, 0x00000006, 0x0000002a, 0x00000008, 0x0003003e, 0x00000029,
   0x0000002a, 0x000200f9, 0x0000002b, 0x000200f8, 0x0000002b, 0x000400f6, 0x0000002d, 0x0000002e,
   0x00000000, 0x000200f9, 0x0000002f, 0x000200f8, 0x0000002f, 0x0004003d, 0x00000006, 0x00000030,
   0x00000029, 0x000500b0, 0x00000027, 0x00000032, 0x00000030, 0x00000031, 0x000400fa, 0x00000032,
   0x0000002c, 0x0000002d, 0x000200f8, 0x0000002c, 0x0004003d, 0x00000006, 0x00000036, 0x00000029,
   0x0004003d, 0x00000006, 0x00000037, 0x0000000c, 0x0004003d, 0x00000006, 0x00000038, 0x0000001f,
   0x00050080, 0x00000006, 0x00000039, 0x00000037, 0x00000038, 0x0004003d, 0x00000006, 0x0000003a,
   0x00000029, 0x00050080, 0x00000006, 0x0000003b, 0x00000039, 0x0000003a, 0x00050041, 0x0000003c,
   0x0000003d, 0x00000035, 0x00000036, 0x0003003e, 0x0000003d, 0x0000003b, 0x000200f9, 0x0000002e,
   0x000200f8, 0x0000002e, 0x0004003d, 0x00000006, 0x0000003f, 0x00000029, 0x00050080, 0x00000006,
   0x00000040, 0x0000003f, 0x0000003e, 0x0003003e, 0x00000029, 0x00000040, 0x000200f9, 0x0000002b,
   0x000200f8, 0x0000002d, 0x000400e0, 0x00000041, 0x00000041, 0x00000042, 0x0004003d, 0x00000006,
   0x00000044, 0x00000008, 0x00050080, 0x00000006, 0x00000046, 0x00000044, 0x00000045, 0x0004003d,
   0x00000006, 0x00000047, 0x0000001f, 0x00050080, 0x00000006, 0x00000048, 0x00000046, 0x00000047,
   0x00050089, 0x00000006, 0x00000049, 0x00000048, 0x0000003e, 0x0003003e, 0x00000043, 0x00000049,
   0x000200f9, 0x0000004a, 0x000200f8, 0x0000004a, 0x000400f6, 0x0000004c, 0x0000004d, 0x00000000,
   0x000200f9, 0x0000004e, 0x000200f8, 0x0000004e, 0x0004003d, 0x00000006, 0x0000004f, 0x00000043,
   0x000500b0, 0x00000027, 0x00000050, 0x0000004f, 0x00000031, 0x000400fa, 0x00000050, 0x0000004b,
   0x0000004c, 0x000200f8, 0x0000004b, 0x0004003d, 0x00000006, 0x00000051, 0x00000043, 0x00050041,
   0x0000003c, 0x00000052, 0x00000035, 0x00000051, 0x0004003d, 0x00000006, 0x00000053, 0x00000052,
   0x0004003d, 0x00000006, 0x00000054, 0x0000000c, 0x0004003d, 0x00000006, 0x00000055, 0x0000001f,
   0x00050080, 0x00000006, 0x00000056, 0x00000054, 0x00000055, 0x0004003d, 0x00000006, 0x00000057,
   0x00000043, 0x00050080, 0x00000006, 0x00000058, 0x00000056, 0x00000057, 0x000500ab, 0x00000027,
   0x00000059, 0x00000053, 0x00000058, 0x000600a9, 0x00000006, 0x0000005a, 0x00000059, 0x00000045,
   0x00000018, 0x0004003d, 0x00000006, 0x0000005b, 0x0000001e, 0x00050080, 0x00000006, 0x0000005c,
   0x0000005b, 0x0000005a, 0x0003003e, 0x0000001e, 0x0000005c, 0x000200f9, 0x0000004d, 0x000200f8,
   0x0000004d, 0x0004003d, 0x00000006, 0x0000005d, 0x00000043, 0x00050080, 0x00000006, 0x0000005e,
   0x0000005d, 0x0000003e, 0x0003003e, 0x00000043, 0x0000005e, 0x000200f9, 0x0000004a, 0x000200f8,
   0x0000004c, 0x000400e0, 0x00000041, 0x00000041, 0x00000042, 0x000200f9, 0x00000023, 0x000200f8,
   0x00000023, 0x0004003d, 0x00000006, 0x0000005f, 0x0000001f, 0x00050080, 0x00000006, 0x00000061,
   0x0000005f, 0x00000060, 0x0003003e, 0x0000001f, 0x00000061, 0x000200f9, 0x00000020, 0x000200f8,
   0x00000022, 0x00050041, 0x00000012, 0x00000066, 0x0000000f, 0x00000060, 0x0004003d, 0x00000006,
   0x00000067, 0x00000066, 0x00050041, 0x00000009, 0x00000069, 0x00000068, 0x00000018, 0x0004003d,
   0x00000006, 0x0000006a, 0x00000069, 0x00050080, 0x00000006, 0x0000006b, 0x00000067, 0x0000006a,
   0x0004003d, 0x00000006, 0x0000006c, 0x0000001e, 0x000500aa, 0x00000027, 0x0000006d, 0x0000006c,
   0x00000018, 0x000300f7, 0x00000070, 0x00000000, 0x000400fa, 0x0000006d, 0x0000006f, 0x00000074,
   0x000200f8, 0x0000006f, 0x0004003d, 0x00000006, 0x00000071, 0x0000000c, 0x0004003d, 0x00000006,
   0x00000072, 0x00000008, 0x00050080, 0x00000006, 0x00000073, 0x00000071, 0x00000072, 0x0003003e,
   0x0000006e, 0x00000073, 0x000200f9, 0x00000070, 0x000200f8, 0x00000074, 0x0004003d, 0x00000006,
   0x00000076, 0x0000001e, 0x00050080, 0x00000006, 0x00000077, 0x00000075, 0x00000076, 0x0003003e,
   0x0000006e, 0x00000077, 0x000200f9, 0x00000070, 0x000200f8, 0x00000070, 0x0004003d, 0x00000006,
   0x00000078, 0x0000006e, 0x00060041, 0x00000079, 0x0000007a, 0x00000065, 0x00000011, 0x0000006b,
   0x0003003e, 0x0000007a, 0x00000078, 0x000100fd, 0x00010038,
};

// 64 dispatches with shared memory and nothing between them but one barrier
// after the first 27. 1 if one of them found foreign data in its memory.
static int
shared_test(VkFence fence)
{
   const uint32_t dispatches = 64, groups = 64, per = groups * 64;
   const uint32_t sizes[3] = {1024, 4096, 256};
   hbuf out = host_buffer(dispatches * per * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
   memset(out.map, 0, dispatches * per * 4);
   VkDescriptorSetLayoutBinding lb = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                      VK_SHADER_STAGE_COMPUTE_BIT, NULL};
   VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
   li.bindingCount = 1;
   li.pBindings = &lb;
   VkDescriptorSetLayout dsl;
   CHECK(pvkCreateDescriptorSetLayout(dev, &li, NULL, &dsl));
   VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
   VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
   pli.setLayoutCount = 1;
   pli.pSetLayouts = &dsl;
   pli.pushConstantRangeCount = 1;
   pli.pPushConstantRanges = &pr;
   VkPipelineLayout pl;
   CHECK(pvkCreatePipelineLayout(dev, &pli, NULL, &pl));
   VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
   smi.codeSize = sizeof(shared_spv);
   smi.pCode = shared_spv;
   VkShaderModule sm;
   CHECK(pvkCreateShaderModule(dev, &smi, NULL, &sm));
   VkPipeline pipe[3];
   for (int i = 0; i < 3; i++) {
      VkSpecializationMapEntry me = {0, 0, 4};
      VkSpecializationInfo spec = {1, &me, 4, &sizes[i]};
      VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
      cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      cpi.stage.module = sm;
      cpi.stage.pName = "main";
      cpi.stage.pSpecializationInfo = &spec;
      cpi.layout = pl;
      CHECK(pvkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, NULL, &pipe[i]));
   }
   VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
   VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
   dpi.maxSets = 1;
   dpi.poolSizeCount = 1;
   dpi.pPoolSizes = &ps;
   VkDescriptorPool dp;
   CHECK(pvkCreateDescriptorPool(dev, &dpi, NULL, &dp));
   VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
   dai.descriptorPool = dp;
   dai.descriptorSetCount = 1;
   dai.pSetLayouts = &dsl;
   VkDescriptorSet set;
   CHECK(pvkAllocateDescriptorSets(dev, &dai, &set));
   VkDescriptorBufferInfo bi = {out.buf, 0, VK_WHOLE_SIZE};
   VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
   wr.dstSet = set;
   wr.descriptorCount = 1;
   wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   wr.pBufferInfo = &bi;
   pvkUpdateDescriptorSets(dev, 1, &wr, 0, NULL);

   VkCommandBuffer cb = begin_cmd();
   pvkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
   VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
   mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
   for (uint32_t d = 0; d < dispatches; d++) {
      const uint32_t pc[2] = {d << 24, d * per};
      pvkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe[d % 3]);
      pvkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), pc);
      pvkCmdDispatch(cb, groups, 1, 1);
      if (d == 26) {
         mb.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
         pvkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
      }
   }
   mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   pvkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &mb, 0, NULL, 0, NULL);
   submit_wait(cb, fence);
   CHECK(pvkResetFences(dev, 1, &fence));

   const uint32_t *got = (const uint32_t *)out.map;
   uint32_t bad = 0, first = 0;
   for (uint32_t i = 0; i < dispatches * per; i++) {
      const uint32_t want = ((i / per) << 24) + ((i % per / 64) << 16) + i % 64;
      if (got[i] != want && bad++ == 0)
         first = i;
   }
   printf("shared memory, %u overlapping dispatches: %s (%u of %u invocations wrong", dispatches,
          bad ? "WRONG" : "ok", bad, dispatches * per);
   if (bad)
      printf(", first: dispatch %u, workgroup %u, 0x%08x", first / per, first % per / 64, got[first]);
   printf(")%s\n", emulated && bad ? ", not judged: emulated" : "");
   for (int i = 0; i < 3; i++)
      pvkDestroyPipeline(dev, pipe[i], NULL);
   pvkDestroyShaderModule(dev, sm, NULL);
   return bad && !emulated;
}

// A pipeline as llama-dump-pipelines.patch writes it: this header, the
// specialization constants, the SPIR-V.
struct vkpl_head {
   uint32_t magic, version, specs, subgroup_size, stage_flags, bindings, push_size, spirv_size;
   char entry[32];
};

static int
compile_file(const char *file, const char *name)
{
   FILE *f = fopen(file, "rb");
   vkpl_head h;
   if (!f || fread(&h, sizeof(h), 1, f) != 1 || h.magic != 0x4c504b56u || h.version != 1 ||
       h.specs > 256 || h.bindings > 64 || h.push_size > 4096 || h.spirv_size > 64u << 20) {
      printf("pipeline %s: not a pipeline file\n", name);
      if (f)
         fclose(f);
      return 1;
   }
   h.entry[sizeof(h.entry) - 1] = 0;
   uint32_t *data = (uint32_t *)calloc(1, h.specs * 4 + h.spirv_size + 4);
   if (!data || fread(data, 1, h.specs * 4 + h.spirv_size, f) != h.specs * 4 + h.spirv_size) {
      printf("pipeline %s: too short\n", name);
      fclose(f);
      return 1;
   }
   fclose(f);

   VkDescriptorSetLayoutBinding lb[64] = {};
   for (uint32_t i = 0; i < h.bindings; i++)
      lb[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
   VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
   li.bindingCount = h.bindings;
   li.pBindings = lb;
   VkDescriptorSetLayout dsl;
   CHECK(pvkCreateDescriptorSetLayout(dev, &li, NULL, &dsl));
   VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, h.push_size};
   VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
   pli.setLayoutCount = 1;
   pli.pSetLayouts = &dsl;
   pli.pushConstantRangeCount = h.push_size ? 1 : 0;
   pli.pPushConstantRanges = &pr;
   VkPipelineLayout pl;
   CHECK(pvkCreatePipelineLayout(dev, &pli, NULL, &pl));
   VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
   smi.codeSize = h.spirv_size;
   smi.pCode = data + h.specs;
   VkShaderModule sm;
   CHECK(pvkCreateShaderModule(dev, &smi, NULL, &sm));
   VkSpecializationMapEntry me[256];
   for (uint32_t i = 0; i < h.specs; i++)
      me[i] = {i, i * 4, 4};
   VkSpecializationInfo spec = {h.specs, me, h.specs * 4, data};
   VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rs = {
      VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, NULL, h.subgroup_size};
   VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
   cpi.flags = pvkGetPipelineExecutableStatisticsKHR ? VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR : 0;
   cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   cpi.stage.pNext = h.subgroup_size ? &rs : NULL;
   cpi.stage.flags = h.stage_flags;
   cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
   cpi.stage.module = sm;
   cpi.stage.pName = h.entry;
   cpi.stage.pSpecializationInfo = &spec;
   cpi.layout = pl;

   printf("pipeline %s:", name);
   LARGE_INTEGER freq, t0, t;
   QueryPerformanceFrequency(&freq);
   QueryPerformanceCounter(&t0);
   VkPipeline pipe;
   VkResult r = pvkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, NULL, &pipe);
   QueryPerformanceCounter(&t);
   printf(" %s, %.0f ms", vkr(r), (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart);
   if (r == VK_SUCCESS && pvkGetPipelineExecutableStatisticsKHR) {
      VkPipelineExecutableInfoKHR ei = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
      ei.pipeline = pipe;
      uint32_t n = 32;
      VkPipelineExecutableStatisticKHR st[32];
      for (uint32_t i = 0; i < n; i++)
         st[i] = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
      pvkGetPipelineExecutableStatisticsKHR(dev, &ei, &n, st);
      for (uint32_t i = 0; i < n; i++) {
         if (st[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR)
            printf(", %s %.2f", st[i].name, st[i].value.f64);
         else
            printf(", %s %llu", st[i].name, (unsigned long long)st[i].value.u64);
      }
   }
   printf("\n");
   if (r == VK_SUCCESS)
      pvkDestroyPipeline(dev, pipe, NULL);
   pvkDestroyShaderModule(dev, sm, NULL);
   free(data);
   return r != VK_SUCCESS;
}

static int
compile_files(const char *pattern)
{
   char file[MAX_PATH];
   size_t dir = 0;
   for (size_t i = 0; pattern[i]; i++)
      if (pattern[i] == '\\' || pattern[i] == '/')
         dir = i + 1;
   WIN32_FIND_DATAA fd;
   HANDLE h = FindFirstFileA(pattern, &fd);
   if (h == INVALID_HANDLE_VALUE) {
      printf("pipeline: no file %s\n", pattern);
      return 1;
   }
   int bad = 0;
   do {
      snprintf(file, sizeof(file), "%.*s%s", (int)dir, pattern, fd.cFileName);
      bad |= compile_file(file, fd.cFileName);
   } while (FindNextFileA(h, &fd));
   FindClose(h);
   return bad;
}

static void
copy_image(VkCommandBuffer cb, VkImage img, const hbuf *rb, uint32_t size)
{
   VkBufferImageCopy bic = {};
   bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   bic.imageSubresource.layerCount = 1;
   bic.imageExtent = {size, size, 1};
   pvkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb->buf, 1, &bic);
   VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
   mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   pvkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &mb, 0, NULL, 0, NULL);
}

// A render pass that clears an image, and with square draws a green one in
// its middle (vkCmdClearAttachments inside a pass is a real draw in panvk),
// read back through a buffer. 1 if a judged result is wrong.
static int
clear_test(const char *what, VkImageTiling tiling, bool dependency, bool square, VkFence fence)
{
   const uint32_t size = 256, lo = 64, hi = 192;
   const VkFormat f = VK_FORMAT_R8G8B8A8_UNORM;
   VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
   ii.imageType = VK_IMAGE_TYPE_2D;
   ii.format = f;
   ii.extent = {size, size, 1};
   ii.mipLevels = 1;
   ii.arrayLayers = 1;
   ii.samples = VK_SAMPLE_COUNT_1_BIT;
   ii.tiling = tiling;
   ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   VkImage img;
   CHECK(pvkCreateImage(dev, &ii, NULL, &img));
   VkMemoryRequirements req;
   pvkGetImageMemoryRequirements(dev, img, &req);
   VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
   ai.allocationSize = req.size;
   ai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   VkDeviceMemory im;
   CHECK(pvkAllocateMemory(dev, &ai, NULL, &im));
   CHECK(pvkBindImageMemory(dev, img, im, 0));
   VkRenderPass rp = clear_pass(f, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dependency);
   VkImageView v = view_of(img, f);
   VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
   fi.renderPass = rp;
   fi.attachmentCount = 1;
   fi.pAttachments = &v;
   fi.width = size;
   fi.height = size;
   fi.layers = 1;
   VkFramebuffer fb;
   CHECK(pvkCreateFramebuffer(dev, &fi, NULL, &fb));
   hbuf rb[2];
   for (int i = 0; i < 2; i++) {
      rb[i] = host_buffer((VkDeviceSize)size * size * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
      memset(rb[i].map, 0x55, (size_t)size * size * 4);
   }

   VkCommandBuffer cb = begin_cmd();
   VkClearValue cv;
   cv.color.float32[0] = 1.0f;
   cv.color.float32[1] = 0.5f;
   cv.color.float32[2] = 0.0f;
   cv.color.float32[3] = 1.0f;
   VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
   rbi.renderPass = rp;
   rbi.framebuffer = fb;
   rbi.renderArea.extent = {size, size};
   rbi.clearValueCount = 1;
   rbi.pClearValues = &cv;
   pvkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
   if (square) {
      VkClearAttachment ca = {};
      ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      ca.clearValue.color.float32[1] = 1.0f;
      ca.clearValue.color.float32[3] = 1.0f;
      VkClearRect cr = {};
      cr.rect.offset = {(int32_t)lo, (int32_t)lo};
      cr.rect.extent = {hi - lo, hi - lo};
      cr.layerCount = 1;
      pvkCmdClearAttachments(cb, 1, &ca, 1, &cr);
   }
   pvkCmdEndRenderPass(cb);
   copy_image(cb, img, &rb[0], size);
   submit_wait(cb, fence);
   CHECK(pvkResetFences(dev, 1, &fence));

   cb = begin_cmd();
   copy_image(cb, img, &rb[1], size);
   submit_wait(cb, fence);
   CHECK(pvkResetFences(dev, 1, &fence));

   const uint32_t want = 0xff0080ffu;   // R 255, G 128, B 0, A 255, little-endian RGBA
   const uint32_t green = 0xff00ff00u;
   uint32_t bad[2] = {}, bad_square[2] = {};
   for (int k = 0; k < 2; k++) {
      const uint32_t *px = (const uint32_t *)rb[k].map;
      for (uint32_t i = 0; i < size * size; i++) {
         uint32_t x = i % size, y = i / size, p = px[i], g = (p >> 8) & 0xff;
         if (square && x >= lo && x < hi && y >= lo && y < hi)
            bad_square[k] += p != green;
         else if ((p & 0xff) != 0xff || (g != 0x7f && g != 0x80) || ((p >> 16) & 0xff) || (p >> 24) != 0xff)
            bad[k]++;
      }
   }
   const bool judged = dependency && !emulated;
   const int wrong = bad[0] || bad[1] || bad_square[0] || bad_square[1];
   const char *note = !wrong || judged ? "" : emulated ? ", not judged: emulated" : ", not judged";
   for (int k = 0; k < 2; k++) {
      const uint32_t *px = (const uint32_t *)rb[k].map;
      printf("%s, %s: %s (%u of %u pixels wrong; pixel 0 = 0x%08x, want about 0x%08x", what,
             k ? "read again after the fence" : "copied in the same command buffer",
             bad[k] || bad_square[k] ? "WRONG" : "ok", bad[k] + bad_square[k], size * size, px[0],
             want);
      if (square)
         printf("; %u of them in the square, its middle = 0x%08x, want 0x%08x", bad_square[k],
                px[size / 2 * size + size / 2], green);
      printf(")%s\n", note);
   }
   return wrong && judged;
}

static LRESULT CALLBACK
wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
   if (m == WM_CLOSE) {
      PostQuitMessage(0);
      return 0;
   }
   return DefWindowProcA(h, m, w, l);
}

// A swap chain and what draws to each of its images. old: replaced by it.
struct window_chain {
   VkSwapchainKHR sc;
   VkExtent2D ext;
   uint32_t ni;
   VkImageView views[8];
   VkFramebuffer fbs[8];
   VkCommandBuffer cbs[8];
};

static void
window_chain_free(window_chain *c)
{
   for (uint32_t i = 0; i < c->ni; i++) {
      pvkDestroyFramebuffer(dev, c->fbs[i], NULL);
      pvkDestroyImageView(dev, c->views[i], NULL);
   }
   pvkFreeCommandBuffers(dev, pool, c->ni, c->cbs);
   pvkDestroySwapchainKHR(dev, c->sc, NULL);
}

static VkResult
window_chain_make(VkPhysicalDevice pd, VkSurfaceKHR surf, VkSurfaceFormatKHR fmt, VkPresentModeKHR mode,
           VkRenderPass rp, VkSwapchainKHR old, window_chain *c)
{
   VkSurfaceCapabilitiesKHR caps;
   memset(c, 0, sizeof *c);
   CHECK(pvkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surf, &caps));
   c->ext = caps.currentExtent;
   if (c->ext.width == UINT32_MAX)
      c->ext = {640, 480};
   VkSwapchainCreateInfoKHR sci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
   sci.surface = surf;
   sci.minImageCount = mode == VK_PRESENT_MODE_FIFO_KHR ? 2 : 3;
   if (sci.minImageCount < caps.minImageCount)
      sci.minImageCount = caps.minImageCount;
   if (caps.maxImageCount && sci.minImageCount > caps.maxImageCount)
      sci.minImageCount = caps.maxImageCount;
   sci.imageFormat = fmt.format;
   sci.imageColorSpace = fmt.colorSpace;
   sci.imageExtent = c->ext;
   sci.imageArrayLayers = 1;
   sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
   sci.preTransform = caps.currentTransform;
   sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
   sci.presentMode = mode;
   sci.clipped = VK_TRUE;
   sci.oldSwapchain = old;
   VkResult r = pvkCreateSwapchainKHR(dev, &sci, NULL, &c->sc);
   if (r != VK_SUCCESS)
      return r;
   CHECK(pvkGetSwapchainImagesKHR(dev, c->sc, &c->ni, NULL));
   VkImage imgs[8];
   if (c->ni > 8)
      c->ni = 8;
   CHECK(pvkGetSwapchainImagesKHR(dev, c->sc, &c->ni, imgs));
   for (uint32_t i = 0; i < c->ni; i++) {
      c->views[i] = view_of(imgs[i], fmt.format);
      VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
      fi.renderPass = rp;
      fi.attachmentCount = 1;
      fi.pAttachments = &c->views[i];
      fi.width = c->ext.width;
      fi.height = c->ext.height;
      fi.layers = 1;
      CHECK(pvkCreateFramebuffer(dev, &fi, NULL, &c->fbs[i]));
   }
   VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
   cai.commandPool = pool;
   cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cai.commandBufferCount = c->ni;
   CHECK(pvkAllocateCommandBuffers(dev, &cai, c->cbs));
   return VK_SUCCESS;
}

static int
window_test(VkPhysicalDevice pd, uint32_t qfi, double seconds, VkPresentModeKHR mode, bool resize)
{
   WNDCLASSA wc = {};
   wc.lpfnWndProc = wndproc;
   wc.hInstance = GetModuleHandleA(NULL);
   wc.lpszClassName = "vkprobe";
   wc.hCursor = LoadCursor(NULL, IDC_ARROW);
   RegisterClassA(&wc);
   HWND hwnd = CreateWindowA("vkprobe", "vkprobe (panvk on the Mali)",
                             WS_OVERLAPPEDWINDOW | WS_VISIBLE, 64, 64, 656, 519, NULL, NULL,
                             wc.hInstance, NULL);
   if (!hwnd) {
      printf("window: CreateWindow failed (%lu)\n", GetLastError());
      return 5;
   }
   if (!pvkCreateWin32SurfaceKHR) {
      printf("window: vkCreateWin32SurfaceKHR not exposed\n");
      return 5;
   }
   VkWin32SurfaceCreateInfoKHR si = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
   si.hinstance = wc.hInstance;
   si.hwnd = hwnd;
   VkSurfaceKHR surf;
   CHECK(pvkCreateWin32SurfaceKHR(inst, &si, NULL, &surf));
   VkBool32 ok = VK_FALSE;
   CHECK(pvkGetPhysicalDeviceSurfaceSupportKHR(pd, qfi, surf, &ok));
   VkSurfaceCapabilitiesKHR caps;
   CHECK(pvkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surf, &caps));
   uint32_t nf = 0;
   CHECK(pvkGetPhysicalDeviceSurfaceFormatsKHR(pd, surf, &nf, NULL));
   VkSurfaceFormatKHR sf[32];
   if (nf > 32)
      nf = 32;
   CHECK(pvkGetPhysicalDeviceSurfaceFormatsKHR(pd, surf, &nf, sf));
   printf("window: surface supported %u, %u formats (first %d), extent %ux%u, images %u..%u\n",
          ok, nf, nf ? sf[0].format : -1, caps.currentExtent.width, caps.currentExtent.height,
          caps.minImageCount, caps.maxImageCount);
   if (!ok || !nf)
      return 5;
   VkSurfaceFormatKHR fmt = sf[0];
   for (uint32_t i = 0; i < nf; i++)
      if (sf[i].format == VK_FORMAT_B8G8R8A8_UNORM)
         fmt = sf[i];

   uint32_t nm = 8;
   VkPresentModeKHR modes[8];
   VkResult mr = pvkGetPhysicalDeviceSurfacePresentModesKHR(pd, surf, &nm, modes);
   if (mr != VK_INCOMPLETE)
      CHECK(mr);
   printf("window: present modes");
   bool has_mode = false;
   for (uint32_t i = 0; i < nm; i++) {
      printf(" %d", modes[i]);
      has_mode |= modes[i] == mode;
   }
   printf(", asked for %d\n", mode);
   if (!has_mode) {
      // The CPU swap chain has no MAILBOX.
      mode = VK_PRESENT_MODE_FIFO_KHR;
      printf("window: not offered, FIFO instead\n");
   }

   VkRenderPass rp = clear_pass(fmt.format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, false);
   window_chain ch, next;
   CHECK(window_chain_make(pd, surf, fmt, mode, rp, VK_NULL_HANDLE, &ch));
   printf("window: swap chain %ux%u, %u images, format %d\n", ch.ext.width, ch.ext.height, ch.ni,
          fmt.format);
   VkSemaphoreCreateInfo semi = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
   VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
   VkSemaphore acq[2], done[2];
   VkFence inflight[2];
   for (int i = 0; i < 2; i++) {
      CHECK(pvkCreateSemaphore(dev, &semi, NULL, &acq[i]));
      CHECK(pvkCreateSemaphore(dev, &semi, NULL, &done[i]));
      CHECK(pvkCreateFence(dev, &fci, NULL, &inflight[i]));
   }

   LARGE_INTEGER freq, t0, t;
   QueryPerformanceFrequency(&freq);
   QueryPerformanceCounter(&t0);
   unsigned frames = 0, chains = 1;
   int quit = 0;
   for (;;) {
      MSG msg;
      while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
         if (msg.message == WM_QUIT)
            quit = 1;
         TranslateMessage(&msg);
         DispatchMessageA(&msg);
      }
      QueryPerformanceCounter(&t);
      double el = (double)(t.QuadPart - t0.QuadPart) / freq.QuadPart;
      if (quit || el >= seconds) {
         printf("window: %u frames in %.2f s, %.1f a second, %u swap chain(s)\n", frames, el,
                frames / el, chains);
         break;
      }
      if (resize && el * 2 >= chains) {
         static const int w[] = {656, 900, 333, 1100}, h[] = {519, 700, 300, 640};
         SetWindowPos(hwnd, NULL, 0, 0, w[chains % 4], h[chains % 4], SWP_NOMOVE | SWP_NOZORDER);
         // As most programs do it: the new one from the old one, then idle,
         // then the old one goes.
         CHECK(window_chain_make(pd, surf, fmt, mode, rp, ch.sc, &next));
         CHECK(pvkDeviceWaitIdle(dev));
         window_chain_free(&ch);
         ch = next;
         chains++;
      }
      unsigned s = frames & 1;
      CHECK(pvkWaitForFences(dev, 1, &inflight[s], VK_TRUE, 10ull * 1000 * 1000 * 1000));
      uint32_t idx;
      VkResult r = pvkAcquireNextImageKHR(dev, ch.sc, 10ull * 1000 * 1000 * 1000, acq[s],
                                          VK_NULL_HANDLE, &idx);
      if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
         printf("window: vkAcquireNextImageKHR %s after %u frames\n", vkr(r), frames);
         return r == VK_ERROR_OUT_OF_DATE_KHR ? 0 : 4;
      }
      CHECK(pvkResetFences(dev, 1, &inflight[s]));
      VkCommandBuffer cb = ch.cbs[idx];
      CHECK(pvkResetCommandBuffer(cb, 0));
      VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      CHECK(pvkBeginCommandBuffer(cb, &bi));
      float ph = (float)(frames % 120) / 120.0f;
      VkClearValue cv;
      cv.color.float32[0] = ph;
      cv.color.float32[1] = 1.0f - ph;
      cv.color.float32[2] = 0.5f;
      cv.color.float32[3] = 1.0f;
      VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
      rbi.renderPass = rp;
      rbi.framebuffer = ch.fbs[idx];
      rbi.renderArea.extent = ch.ext;
      rbi.clearValueCount = 1;
      rbi.pClearValues = &cv;
      pvkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
      pvkCmdEndRenderPass(cb);
      CHECK(pvkEndCommandBuffer(cb));
      VkPipelineStageFlags ws = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
      sub.waitSemaphoreCount = 1;
      sub.pWaitSemaphores = &acq[s];
      sub.pWaitDstStageMask = &ws;
      sub.commandBufferCount = 1;
      sub.pCommandBuffers = &cb;
      sub.signalSemaphoreCount = 1;
      sub.pSignalSemaphores = &done[s];
      CHECK(pvkQueueSubmit(queue, 1, &sub, inflight[s]));
      VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
      pi.waitSemaphoreCount = 1;
      pi.pWaitSemaphores = &done[s];
      pi.swapchainCount = 1;
      pi.pSwapchains = &ch.sc;
      pi.pImageIndices = &idx;
      r = pvkQueuePresentKHR(queue, &pi);
      if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
         printf("window: vkQueuePresentKHR %s after %u frames\n", vkr(r), frames);
         return r == VK_ERROR_OUT_OF_DATE_KHR ? 0 : 4;
      }
      frames++;
   }
   CHECK(pvkDeviceWaitIdle(dev));
   window_chain_free(&ch);
   pvkDestroySurfaceKHR(inst, surf, NULL);
   DestroyWindow(hwnd);
   return frames ? 0 : 5;
}

// A fill and a copy, checked on the CPU, and the fence around them. 1: wrong.
static int
fill_copy(VkFence fence)
{
   const VkDeviceSize n = 64 * 1024;
   hbuf src = host_buffer(n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
   hbuf dst = host_buffer(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   for (uint32_t i = 0; i < n / 4; i++) {
      ((uint32_t *)src.map)[i] = 0x01000000u + i;
      ((uint32_t *)dst.map)[i] = 0;
   }
   VkCommandBuffer cb = begin_cmd();
   pvkCmdFillBuffer(cb, dst.buf, 0, n / 2, 0xdeadbeefu);
   VkBufferCopy bc = {n / 2, n / 2, n / 2};
   pvkCmdCopyBuffer(cb, src.buf, dst.buf, 1, &bc);
   VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
   mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   pvkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &mb, 0, NULL, 0, NULL);
   submit_wait(cb, fence);
   expect("submitted fence, after vkWaitForFences", pvkGetFenceStatus(dev, fence), VK_SUCCESS);
   CHECK(pvkResetFences(dev, 1, &fence));
   expect("submitted fence, after vkResetFences", pvkGetFenceStatus(dev, fence), VK_NOT_READY);
   {
      const uint32_t *d = (const uint32_t *)dst.map;
      uint32_t bad = 0, first = UINT32_MAX;
      for (uint32_t i = 0; i < n / 4; i++) {
         uint32_t want = i < n / 8 ? 0xdeadbeefu : 0x01000000u + i;
         if (d[i] != want) {
            bad++;
            if (first == UINT32_MAX)
               first = i;
         }
      }
      printf("fill+copy: %s (%u of %u words wrong; word 0 = 0x%08x, word %u = 0x%08x)%s\n",
             bad ? "WRONG" : "ok", bad, (unsigned)(n / 4), d[0], (unsigned)(n / 8),
             d[n / 8], emulated && bad ? ", not judged: emulated" : "");
      return bad && !emulated;
   }
}

// One fill on a device that may be lost at any call. value: what to fill with.
struct refill {
   VkBuffer buf;
   uint32_t *map;
   VkFence fence;
   VkCommandBuffer cb;
};

#define TRY(call)                                                          \
   do {                                                                    \
      VkResult r_ = (call);                                                \
      if (r_ != VK_SUCCESS)                                                \
         return r_;                                                        \
   } while (0)

static VkResult
refill_make(refill *f)
{
   memset(f, 0, sizeof *f);
   VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
   bi.size = 4096;
   bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   TRY(pvkCreateBuffer(dev, &bi, NULL, &f->buf));
   VkMemoryRequirements req;
   pvkGetBufferMemoryRequirements(dev, f->buf, &req);
   VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
   ai.allocationSize = req.size;
   ai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   VkDeviceMemory mem;
   TRY(pvkAllocateMemory(dev, &ai, NULL, &mem));
   TRY(pvkBindBufferMemory(dev, f->buf, mem, 0));
   TRY(pvkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&f->map));
   VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   TRY(pvkCreateFence(dev, &fi, NULL, &f->fence));
   VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
   ca.commandPool = pool;
   ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   ca.commandBufferCount = 1;
   return pvkAllocateCommandBuffers(dev, &ca, &f->cb);
}

static VkResult
refill_run(refill *f, uint32_t value)
{
   TRY(pvkResetCommandBuffer(f->cb, 0));
   VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
   TRY(pvkBeginCommandBuffer(f->cb, &bi));
   pvkCmdFillBuffer(f->cb, f->buf, 0, VK_WHOLE_SIZE, value);
   VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
   mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   pvkCmdPipelineBarrier(f->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &mb, 0, NULL, 0, NULL);
   TRY(pvkEndCommandBuffer(f->cb));
   TRY(pvkResetFences(dev, 1, &f->fence));
   VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
   si.commandBufferCount = 1;
   si.pCommandBuffers = &f->cb;
   TRY(pvkQueueSubmit(queue, 1, &si, f->fence));
   TRY(pvkWaitForFences(dev, 1, &f->fence, VK_TRUE, 10ull * 1000 * 1000 * 1000));
   if (!emulated && (f->map[0] != value || f->map[1023] != value)) {
      printf("recover: a fill with 0x%08x that came back 0x%08x\n", value, f->map[0]);
      return VK_ERROR_UNKNOWN;
   }
   return VK_SUCCESS;
}

static int
recover_test(VkPhysicalDevice pd, const VkDeviceCreateInfo *dci, const VkCommandPoolCreateInfo *pci,
             uint32_t qfi, double seconds)
{
   const ULONGLONG end = GetTickCount64() + (ULONGLONG)(seconds * 1000);
   uint32_t fills = 0, lost = 0, wrong = 0;
   refill f;
   VkResult r = refill_make(&f);

   while (GetTickCount64() < end) {
      if (r == VK_SUCCESS)
         r = refill_run(&f, 0x5a000000u + fills);
      if (r == VK_SUCCESS) {
         fills++;
         Sleep(20);
         continue;
      }
      if (r == VK_ERROR_UNKNOWN) {
         wrong++;
         r = VK_SUCCESS;
         continue;
      }
      const ULONGLONG t0 = GetTickCount64();
      printf("recover: %s after %u fills; another VkDevice\n", vkr(r), fills);
      if (dev)
         pvkDestroyDevice(dev, NULL);
      dev = VK_NULL_HANDLE;
      lost++;
      r = pvkCreateDevice(pd, dci, NULL, &dev);
      if (r != VK_SUCCESS) {
         printf("recover: vkCreateDevice %s after %llu ms\n", vkr(r), GetTickCount64() - t0);
         dev = VK_NULL_HANDLE;
         Sleep(500);
         continue;
      }
      if (load_device_fns(dev))
         return 4;
      pvkGetDeviceQueue(dev, qfi, 0, &queue);
      r = pvkCreateCommandPool(dev, pci, NULL, &pool);
      if (r == VK_SUCCESS)
         r = refill_make(&f);
      printf("recover: a new device after %llu ms: %s\n", GetTickCount64() - t0, vkr(r));
   }
   printf("recover: %u fills, %u wrong, %u time(s) without a device, at the end %s\n", fills, wrong,
          lost, r == VK_SUCCESS ? "ok" : vkr(r));
   return r != VK_SUCCESS || wrong || !fills;
}

// n VkDevices at once. The driver has four queues with G610Vulkan, for
// everybody: fewer than four here means another program has some.
#define DEVICES_MAX 16
#define QUEUES_MAX  4

static int
devices_test(VkPhysicalDevice pd, const VkDeviceCreateInfo *dci, const VkCommandPoolCreateInfo *pci,
             uint32_t qfi, int n)
{
   VkDevice held[DEVICES_MAX] = {dev};
   int made = 1, refused = 0, bad = 0;

   n = n > DEVICES_MAX ? DEVICES_MAX : n;
   for (int round = 0; round < 2; round++) {
      for (int i = round ? 0 : 1; i < (round ? 1 : n); i++) {
         VkDevice d = VK_NULL_HANDLE;
         VkResult r = pvkCreateDevice(pd, dci, NULL, &d);
         printf("devices: %s %d: %s\n", round ? "after all are gone, number" : "number", i + 1, vkr(r));
         if (r == VK_SUCCESS)
            held[made++] = d;
         else if (r == VK_ERROR_TOO_MANY_OBJECTS && !round)
            refused++;
         else
            bad = 1;
      }
      for (int i = 0; i < made; i++) {
         refill f;
         dev = held[i];
         if (load_device_fns(dev))
            return 4;
         pvkGetDeviceQueue(dev, qfi, 0, &queue);
         VkResult r = pvkCreateCommandPool(dev, pci, NULL, &pool);
         if (r == VK_SUCCESS)
            r = refill_make(&f);
         if (r == VK_SUCCESS)
            r = refill_run(&f, 0x5a000000u + (uint32_t)i);
         printf("devices: a fill on %d of %d: %s\n", i + 1, made, r == VK_SUCCESS ? "ok" : vkr(r));
         bad |= r != VK_SUCCESS;
      }
      printf("devices: %d at once, %d refused\n", made, refused);
      if (made > QUEUES_MAX || (!round && made + refused != n))
         bad = 1;
      for (int i = 0; i < made; i++) {
         dev = held[i];
         if (load_device_fns(dev))
            return 4;
         pvkDeviceWaitIdle(dev);
         pvkDestroyDevice(dev, NULL);
      }
      made = 0;
   }
   printf("devices: %s\n", bad ? "WRONG" : "ok");
   return bad ? 4 : 0;
}

static int
presentation_probe(void)
{
   typedef HRESULT(WINAPI *PFN_factory)(IUnknown *, REFIID, void **);
   HMODULE d3d11 = LoadLibraryA("d3d11.dll"), dcomp = LoadLibraryA("dcomp.dll");
   PFN_D3D11_CREATE_DEVICE create =
      d3d11 ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(d3d11, "D3D11CreateDevice") : NULL;
   PFN_factory make = dcomp ? (PFN_factory)(void *)GetProcAddress(dcomp, "CreatePresentationFactory") : NULL;
   if (!create || !make) {
      printf("presentation: this Windows has no CreatePresentationFactory\n");
      return 0;
   }
   ID3D11Device *d = NULL;
   HRESULT hr = create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d, NULL, NULL);
   if (FAILED(hr)) {
      printf("presentation: no Direct3D 11 device (0x%08lx)\n", (unsigned long)hr);
      return 0;
   }
   IPresentationFactory *f = NULL;
   hr = make(d, __uuidof(IPresentationFactory), (void **)&f);
   printf("presentation: factory 0x%08lx, supported %d, with independent flip %d\n", (unsigned long)hr,
          f ? (int)f->IsPresentationSupported() : -1,
          f ? (int)f->IsPresentationSupportedWithIndependentFlip() : -1);
   if (f)
      f->Release();
   d->Release();
   return 0;
}

// A crash says where: the module and offset of the faulting address.
static LONG WINAPI
crash_filter(EXCEPTION_POINTERS *e)
{
   void *pc = e->ExceptionRecord->ExceptionAddress;
   HMODULE mod = NULL;
   char name[MAX_PATH] = "?";
   GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                      GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)pc, &mod);
   if (mod)
      GetModuleFileNameA(mod, name, sizeof name);
   printf("CRASH: exception 0x%08lx at %p = %s+0x%llx", e->ExceptionRecord->ExceptionCode, pc,
          name, (unsigned long long)((char *)pc - (char *)mod));
   if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
      printf(", %s 0x%llx", e->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
             (unsigned long long)e->ExceptionRecord->ExceptionInformation[1]);
   printf("\n");
   fflush(stdout);
   return EXCEPTION_CONTINUE_SEARCH;
}

int
main(int argc, char **argv)
{
   SetUnhandledExceptionFilter(crash_filter);
   const char *icd = NULL;
   const char *pipelines = NULL;
   double window_s = 0;
   double recover_s = 0;
   bool enumerate = false;
   int devices = 0;
   bool resize = false, as_is = false, again = false;
   VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
   for (int i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "--emulated"))
         emulated = 1;
      else if (!strcmp(argv[i], "--window") && i + 1 < argc)
         window_s = atof(argv[++i]);
      else if (!strcmp(argv[i], "--pipeline") && i + 1 < argc)
         pipelines = argv[++i];
      else if (!strcmp(argv[i], "--present") && i + 1 < argc) {
         i++;
         mode = !strcmp(argv[i], "mailbox") ? VK_PRESENT_MODE_MAILBOX_KHR
                : !strcmp(argv[i], "immediate") ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                                : VK_PRESENT_MODE_FIFO_KHR;
      } else if (!strcmp(argv[i], "--resize"))
         resize = true;
      else if (!strcmp(argv[i], "--as-is"))
         as_is = true;
      else if (!strcmp(argv[i], "--again"))
         again = true;
      else if (!strcmp(argv[i], "--recover") && i + 1 < argc)
         recover_s = atof(argv[++i]);
      else if (!strcmp(argv[i], "--enumerate"))
         enumerate = true;
      else if (!strcmp(argv[i], "--devices") && i + 1 < argc)
         devices = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--presentation"))
         return presentation_probe();
      else
         icd = argv[i];
   }
   setvbuf(stdout, NULL, _IONBF, 0);
   if (!as_is && !getenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER"))
      _putenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1");

#if defined(_M_X64)
   static const char beside[] = "malivk_x64.dll";
#elif defined(_M_IX86)
   static const char beside[] = "malivk_x86.dll";
#else
   static const char beside[] = "malivk_arm64.dll";
#endif
   char self[MAX_PATH], path[MAX_PATH];
   GetModuleFileNameA(NULL, self, sizeof self);
   if (!icd) {
      strcpy(path, self);
      char *slash = strrchr(path, '\\');
      strcpy(slash ? slash + 1 : path, beside);
      icd = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? path : "loader";
   }

   HMODULE m;
   if (!strcmp(icd, "loader")) {
      m = LoadLibraryA("vulkan-1.dll");
      if (!m) {
         printf("vulkan-1.dll did not load (%lu)\n", GetLastError());
         return 100;
      }
      char where[MAX_PATH] = "?";
      GetModuleFileNameA(m, where, sizeof where);
      printf("the loader is %s\n", where);
      gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(m, "vkGetInstanceProcAddr");
      printf("through the Vulkan loader\n");
   } else {
      m = LoadLibraryA(icd);
      if (!m) {
         printf("%s did not load (%lu)\n", icd, GetLastError());
         return 100;
      }
      PFN_negotiate neg = (PFN_negotiate)(void *)GetProcAddress(m, "vk_icdNegotiateLoaderICDInterfaceVersion");
      gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(m, "vk_icdGetInstanceProcAddr");
      uint32_t ver = 7;
      if (neg)
         neg(&ver);
      printf("ICD %s: loader interface version %u, enumerate-adapters %s\n", icd, ver,
             gipa && gipa(NULL, "vk_icdEnumerateAdapterPhysicalDevices") ? "yes" : "no");
   }
   if (!gipa) {
      printf("no vkGetInstanceProcAddr\n");
      return 100;
   }

   pvkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   pvkEnumerateInstanceVersion = (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
   pvkEnumerateInstanceExtensionProperties = (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
   uint32_t iv = VK_API_VERSION_1_0;
   if (pvkEnumerateInstanceVersion)
      pvkEnumerateInstanceVersion(&iv);
   printf("instance version %u.%u.%u\n", VK_API_VERSION_MAJOR(iv), VK_API_VERSION_MINOR(iv),
          VK_API_VERSION_PATCH(iv));
   uint32_t nie = 0;
   pvkEnumerateInstanceExtensionProperties(NULL, &nie, NULL);
   VkExtensionProperties *ie = (VkExtensionProperties *)calloc(nie ? nie : 1, sizeof(*ie));
   pvkEnumerateInstanceExtensionProperties(NULL, &nie, ie);
   printf("%u instance extensions:", nie);
   int have_win32 = 0;
   for (uint32_t i = 0; i < nie; i++) {
      printf(" %s", ie[i].extensionName);
      have_win32 |= !strcmp(ie[i].extensionName, VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
   }
   printf("\n");

   const char *iext[3] = {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
   uint32_t niext = 1;
   if (have_win32) {
      iext[niext++] = VK_KHR_SURFACE_EXTENSION_NAME;
      iext[niext++] = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
   }
   VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
   app.pApplicationName = "vkprobe";
   app.apiVersion = pipelines ? VK_API_VERSION_1_3 : VK_API_VERSION_1_0;
   VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
   ici.pApplicationInfo = &app;
   ici.enabledExtensionCount = niext;
   ici.ppEnabledExtensionNames = iext;
   CHECK(pvkCreateInstance(&ici, NULL, &inst));
   load_instance_fns(inst);

   uint32_t npd = 0;
   CHECK(pvkEnumeratePhysicalDevices(inst, &npd, NULL));
   printf("%u physical device(s)\n", npd);
   if (!npd)
      return 2;
   VkPhysicalDevice pds[4];
   if (npd > 4)
      npd = 4;
   CHECK(pvkEnumeratePhysicalDevices(inst, &npd, pds));
   VkPhysicalDevice pd = pds[0];
   print_device(pd);
   if (enumerate) {
      pvkDestroyInstance(inst, NULL);
      printf("result: %u device(s), none opened\n", npd);
      return 0;
   }

   uint32_t nq = 0, qfi = UINT32_MAX;
   pvkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
   VkQueueFamilyProperties qf[8];
   if (nq > 8)
      nq = 8;
   pvkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
   for (uint32_t i = 0; i < nq && qfi == UINT32_MAX; i++)
      if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
         qfi = i;
   if (qfi == UINT32_MAX) {
      printf("no graphics queue\n");
      return 4;
   }
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
   qci.queueFamilyIndex = qfi;
   qci.queueCount = 1;
   qci.pQueuePriorities = &prio;
   const char *dext[2] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
   int swapchain = have_win32 && has_device_ext(pd, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
   VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
   dci.queueCreateInfoCount = 1;
   dci.pQueueCreateInfos = &qci;
   dci.enabledExtensionCount = swapchain ? 1 : 0;
   dci.ppEnabledExtensionNames = dext;
   // A shader may use whatever the device has: every feature on.
   VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR fe = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
   VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &fe};
   VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
   VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
   VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
   const bool stats = pipelines && has_device_ext(pd, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
   if (pipelines && pvkGetPhysicalDeviceFeatures2KHR) {
      pvkGetPhysicalDeviceFeatures2KHR(pd, &f2);
      f2.features.robustBufferAccess = VK_FALSE;
      dci.pNext = &f2;
      if (stats)
         dext[dci.enabledExtensionCount++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
   }
   CHECK(pvkCreateDevice(pd, &dci, NULL, &dev));
   if (load_device_fns(dev))
      return 4;
   if (swapchain) {
#define L(n) p##n = (PFN_##n)pvkGetDeviceProcAddr(dev, #n)
      L(vkCreateSwapchainKHR);
      L(vkGetSwapchainImagesKHR);
      L(vkAcquireNextImageKHR);
      L(vkQueuePresentKHR);
      L(vkDestroySwapchainKHR);
#undef L
   }
   pvkGetDeviceQueue(dev, qfi, 0, &queue);
   VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
   pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pci.queueFamilyIndex = qfi;
   CHECK(pvkCreateCommandPool(dev, &pci, NULL, &pool));
   printf("device created, queue family %u\n", qfi);
   if (pipelines) {
      if (stats)
         pvkGetPipelineExecutableStatisticsKHR = (PFN_vkGetPipelineExecutableStatisticsKHR)
            pvkGetDeviceProcAddr(dev, "vkGetPipelineExecutableStatisticsKHR");
      return compile_files(pipelines);
   }

   if (recover_s > 0)
      return recover_test(pd, &dci, &pci, qfi, recover_s);

   if (devices > 1)
      return devices_test(pd, &dci, &pci, qfi, devices);

   // Fences and events: what the shim's syncobj state has to get right.
   printf("synchronisation:\n");
   VkFence fence;
   VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   CHECK(pvkCreateFence(dev, &fci, NULL, &fence));
   expect("new fence, vkGetFenceStatus", pvkGetFenceStatus(dev, fence), VK_NOT_READY);
   expect("new fence, vkWaitForFences(timeout 0)", pvkWaitForFences(dev, 1, &fence, VK_TRUE, 0),
          VK_TIMEOUT);
   expect("new fence, vkWaitForFences(timeout 20 ms)",
          pvkWaitForFences(dev, 1, &fence, VK_TRUE, 20ull * 1000 * 1000), VK_TIMEOUT);
   VkFence sfence;
   fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
   CHECK(pvkCreateFence(dev, &fci, NULL, &sfence));
   expect("fence created signalled, vkGetFenceStatus", pvkGetFenceStatus(dev, sfence), VK_SUCCESS);
   CHECK(pvkResetFences(dev, 1, &sfence));
   expect("after vkResetFences", pvkGetFenceStatus(dev, sfence), VK_NOT_READY);
   VkEvent ev;
   VkEventCreateInfo eci = {VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
   CHECK(pvkCreateEvent(dev, &eci, NULL, &ev));
   expect("new event", pvkGetEventStatus(dev, ev), VK_EVENT_RESET);
   CHECK(pvkSetEvent(dev, ev));
   expect("after vkSetEvent", pvkGetEventStatus(dev, ev), VK_EVENT_SET);
   CHECK(pvkResetEvent(dev, ev));
   expect("after vkResetEvent", pvkGetEventStatus(dev, ev), VK_EVENT_RESET);

   int gpu_bad = fill_copy(fence);

   // Not judged: what the copy sees without a dependency is undefined.
   clear_test("clear, no dependency", VK_IMAGE_TILING_OPTIMAL, false, false, fence);
   gpu_bad |= clear_test("clear 256x256", VK_IMAGE_TILING_OPTIMAL, true, false, fence);
   gpu_bad |= clear_test("clear, linear", VK_IMAGE_TILING_LINEAR, true, false, fence);
   gpu_bad |= clear_test("clear + square", VK_IMAGE_TILING_OPTIMAL, true, true, fence);

   gpu_bad |= compute_test(fence);
   gpu_bad |= many_test(fence);
   gpu_bad |= shared_test(fence);

   int win = 0;
   if (window_s > 0) {
      if (!swapchain) {
         printf("window: no VK_KHR_win32_surface or VK_KHR_swapchain\n");
         win = 5;
      } else {
         win = window_test(pd, qfi, window_s, mode, resize);
      }
   }

   for (int i = 0; again && i < 3; i++) {
      CHECK(pvkDeviceWaitIdle(dev));
      pvkDestroyDevice(dev, NULL);
      CHECK(pvkCreateDevice(pd, &dci, NULL, &dev));
      if (load_device_fns(dev))
         return 4;
      pvkGetDeviceQueue(dev, qfi, 0, &queue);
      CHECK(pvkCreateCommandPool(dev, &pci, NULL, &pool));
      fci.flags = 0;
      CHECK(pvkCreateFence(dev, &fci, NULL, &fence));
      printf("another VkDevice: ");
      gpu_bad |= fill_copy(fence);
   }

   CHECK(pvkDeviceWaitIdle(dev));
   pvkDestroyDevice(dev, NULL);
   pvkDestroyInstance(inst, NULL);
   printf("result: sync %s, gpu %s, window %s\n", sync_bad ? "WRONG" : "ok",
          gpu_bad ? "WRONG" : emulated ? "not judged" : "ok",
          window_s > 0 ? (win ? "FAILED" : "ok") : "not run");
   if (sync_bad)
      return 3;
   if (win)
      return win;
   return gpu_bad ? 1 : 0;
}
