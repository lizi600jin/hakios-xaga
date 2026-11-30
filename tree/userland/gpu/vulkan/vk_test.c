/*
 * vk_test -- the smallest thing that proves PanVK runs on HakiosMali610 without Metal in the way:
 * create a device, clear a 64x64 image to a known colour, copy it to host memory and check the
 * pixels that come back.
 *
 * It talks to PanVK's dylib directly (vkGetInstanceProcAddr is exported; there is no Vulkan loader
 * on the device) and to the kernel through userland/darwin-drm, so it is also the first test of the
 * Panthor ioctl path, the BO mmap path and the kernel syncobj path.
 *
 *   vk_test            # prints one line per step, exits 0 when the gradient-free clear is right
 *   vk_test --keep     # leaves the image and the buffer in place for a later readback
 *
 * Expected line on success:
 *   vk_test: PASS clear=20,40,60,ff readback=20,40,60,ff (64x64, ~N ms)
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <vulkan/vulkan.h>

#define WIDTH 64u
#define HEIGHT 64u
#define CLEAR_R 0x20u
#define CLEAR_G 0x40u
#define CLEAR_B 0x60u
#define CLEAR_A 0xffu

#define CHECK_VK(expr)                                                        \
   do {                                                                       \
      VkResult _r = (expr);                                                   \
      if (_r != VK_SUCCESS) {                                                 \
         fprintf(stderr, "vk_test: %s failed: %d (%s:%d)\n", #expr, (int)_r,  \
                 __FILE__, __LINE__);                                         \
         return 1;                                                            \
      }                                                                       \
   } while (0)

#define LOG(...) fprintf(stdout, "vk_test: " __VA_ARGS__)

static VkInstance g_instance;
static PFN_vkGetInstanceProcAddr p_get_instance_proc_addr;

static PFN_vkVoidFunction get_proc(const char *name)
{
   PFN_vkVoidFunction f = p_get_instance_proc_addr(g_instance, name);
   if (f == NULL && g_instance == VK_NULL_HANDLE)
      f = p_get_instance_proc_addr(VK_NULL_HANDLE, name);
   if (f == NULL)
      fprintf(stderr, "vk_test: no %s\n", name);
   return f;
}

#define LOAD(name)                            \
   PFN_##name p_##name = (PFN_##name)get_proc(#name); \
   if (p_##name == NULL)                      \
      return 1

static uint64_t now_ms(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

/* One device memory type that is both host visible and device local, else host visible only. */
static uint32_t pick_memory_type(VkPhysicalDeviceMemoryProperties *mp, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
      if ((mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
      if (mp->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
         return i;
   return 0;
}

static uint32_t find_memory_type(VkPhysicalDeviceMemoryProperties *mp, uint32_t bits,
                                 VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
      if ((bits & (1u << i)) != 0 && (mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   return UINT32_MAX;
}

int main(int argc, char **argv)
{
   const uint64_t began = now_ms();
   const char *icd_path = (argc > 1 && argv[1][0] != '-') ? argv[1] : "/private/var/hakios/libvulkan_panfrost.dylib";

   void *dl = dlopen(icd_path, RTLD_NOW | RTLD_LOCAL);
   if (!dl) {
      dl = dlopen("./libvulkan_panfrost.dylib", RTLD_NOW | RTLD_LOCAL);
   }
   if (!dl) {
      fprintf(stderr, "vk_test: dlopen(%s) failed: %s\n", icd_path, dlerror());
      return 1;
   }
   p_get_instance_proc_addr = (PFN_vkGetInstanceProcAddr)dlsym(dl, "vk_icdGetInstanceProcAddr");
   if (!p_get_instance_proc_addr)
      p_get_instance_proc_addr = (PFN_vkGetInstanceProcAddr)dlsym(dl, "vkGetInstanceProcAddr");
   if (!p_get_instance_proc_addr) {
      fprintf(stderr, "vk_test: neither vk_icdGetInstanceProcAddr nor vkGetInstanceProcAddr found in %s\n", icd_path);
      return 1;
   }
   LOG("loaded ICD %s\n", icd_path);
   LOAD(vkCreateInstance);
   LOAD(vkEnumerateInstanceExtensionProperties);

   /* ---- instance: no surface, no window system ---- */
   {
      uint32_t n = 0;
      p_vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
      VkExtensionProperties *ext = calloc(n ? n : 1, sizeof *ext);
      p_vkEnumerateInstanceExtensionProperties(NULL, &n, ext);
      int portability = 0;
      for (uint32_t i = 0; i < n; i++)
         if (strcmp(ext[i].extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0)
            portability = 1;
      free(ext);
      const char *exts[] = {VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME};
      VkInstanceCreateInfo ci = {0};
      ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
      ci.flags = portability ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0;
      ci.enabledExtensionCount = portability ? 1u : 0u;
      ci.ppEnabledExtensionNames = portability ? exts : NULL;
      CHECK_VK(p_vkCreateInstance(&ci, NULL, &g_instance));
      LOG("instance ok (portability_enumeration=%d)\n", portability);
   }

   LOAD(vkEnumeratePhysicalDevices);
   LOAD(vkGetPhysicalDeviceProperties);
   LOAD(vkGetPhysicalDeviceMemoryProperties);
   LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
   LOAD(vkCreateDevice);
   LOAD(vkGetDeviceProcAddr);

   VkPhysicalDevice phys = VK_NULL_HANDLE;
   {
      uint32_t n = 0;
      CHECK_VK(p_vkEnumeratePhysicalDevices(g_instance, &n, NULL));
      if (n == 0) {
         fprintf(stderr, "vk_test: no physical device (is HakiosMali610 loaded and boot-arg mali_probe set?)\n");
         return 1;
      }
      VkPhysicalDevice *devs = calloc(n, sizeof *devs);
      CHECK_VK(p_vkEnumeratePhysicalDevices(g_instance, &n, devs));
      phys = devs[0];
      free(devs);
      VkPhysicalDeviceProperties props;
      p_vkGetPhysicalDeviceProperties(phys, &props);
      LOG("device: %s (api %u.%u.%u, driver 0x%08x)\n", props.deviceName, props.apiVersion >> 22,
          (props.apiVersion >> 12) & 0x3ff, props.apiVersion & 0xfff, props.driverVersion);
   }

   /* ---- device and queue ---- */
   VkPhysicalDeviceMemoryProperties mem;
   p_vkGetPhysicalDeviceMemoryProperties(phys, &mem);
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {0};
   qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
   qci.queueFamilyIndex = 0;
   qci.queueCount = 1;
   qci.pQueuePriorities = &prio;
   VkDeviceCreateInfo dci = {0};
   dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
   dci.queueCreateInfoCount = 1;
   dci.pQueueCreateInfos = &qci;
   VkDevice dev = VK_NULL_HANDLE;
   CHECK_VK(p_vkCreateDevice(phys, &dci, NULL, &dev));
   LOG("device created\n");

   /* device-level entry points come from vkGetDeviceProcAddr */
   PFN_vkGetDeviceProcAddr p_gdpa = (PFN_vkGetDeviceProcAddr)p_get_instance_proc_addr(g_instance, "vkGetDeviceProcAddr");
   PFN_vkCreateImage d_create_image = (PFN_vkCreateImage)p_gdpa(dev, "vkCreateImage");
   PFN_vkGetImageMemoryRequirements d_image_reqs = (PFN_vkGetImageMemoryRequirements)p_gdpa(dev, "vkGetImageMemoryRequirements");
   PFN_vkAllocateMemory d_alloc = (PFN_vkAllocateMemory)p_gdpa(dev, "vkAllocateMemory");
   PFN_vkBindImageMemory d_bind_image = (PFN_vkBindImageMemory)p_gdpa(dev, "vkBindImageMemory");
   PFN_vkCreateBuffer d_create_buffer = (PFN_vkCreateBuffer)p_gdpa(dev, "vkCreateBuffer");
   PFN_vkGetBufferMemoryRequirements d_buffer_reqs = (PFN_vkGetBufferMemoryRequirements)p_gdpa(dev, "vkGetBufferMemoryRequirements");
   PFN_vkBindBufferMemory d_bind_buffer = (PFN_vkBindBufferMemory)p_gdpa(dev, "vkBindBufferMemory");
   PFN_vkMapMemory d_map = (PFN_vkMapMemory)p_gdpa(dev, "vkMapMemory");
   PFN_vkUnmapMemory d_unmap = (PFN_vkUnmapMemory)p_gdpa(dev, "vkUnmapMemory");
   PFN_vkCreateRenderPass d_create_rp = (PFN_vkCreateRenderPass)p_gdpa(dev, "vkCreateRenderPass");
   PFN_vkCreateFramebuffer d_create_fb = (PFN_vkCreateFramebuffer)p_gdpa(dev, "vkCreateFramebuffer");
   PFN_vkCreateImageView d_create_view = (PFN_vkCreateImageView)p_gdpa(dev, "vkCreateImageView");
   PFN_vkCreateCommandPool d_create_pool = (PFN_vkCreateCommandPool)p_gdpa(dev, "vkCreateCommandPool");
   PFN_vkAllocateCommandBuffers d_alloc_cmds = (PFN_vkAllocateCommandBuffers)p_gdpa(dev, "vkAllocateCommandBuffers");
   PFN_vkBeginCommandBuffer d_begin = (PFN_vkBeginCommandBuffer)p_gdpa(dev, "vkBeginCommandBuffer");
   PFN_vkCmdBeginRenderPass d_begin_rp = (PFN_vkCmdBeginRenderPass)p_gdpa(dev, "vkCmdBeginRenderPass");
   PFN_vkCmdEndRenderPass d_end_rp = (PFN_vkCmdEndRenderPass)p_gdpa(dev, "vkCmdEndRenderPass");
   PFN_vkCmdPipelineBarrier d_barrier = (PFN_vkCmdPipelineBarrier)p_gdpa(dev, "vkCmdPipelineBarrier");
   PFN_vkCmdCopyImageToBuffer d_copy = (PFN_vkCmdCopyImageToBuffer)p_gdpa(dev, "vkCmdCopyImageToBuffer");
   PFN_vkEndCommandBuffer d_end = (PFN_vkEndCommandBuffer)p_gdpa(dev, "vkEndCommandBuffer");
   PFN_vkCreateFence d_create_fence = (PFN_vkCreateFence)p_gdpa(dev, "vkCreateFence");
   PFN_vkQueueSubmit d_submit = (PFN_vkQueueSubmit)p_gdpa(dev, "vkQueueSubmit");
   PFN_vkWaitForFences d_wait = (PFN_vkWaitForFences)p_gdpa(dev, "vkWaitForFences");
   PFN_vkQueueWaitIdle d_idle = (PFN_vkQueueWaitIdle)p_gdpa(dev, "vkQueueWaitIdle");
   PFN_vkGetDeviceQueue d_get_queue = (PFN_vkGetDeviceQueue)p_gdpa(dev, "vkGetDeviceQueue");
   if (!d_create_fb || !d_create_image || !d_alloc || !d_bind_image || !d_create_buffer || !d_bind_buffer || !d_map ||
       !d_create_rp || !d_create_view || !d_create_pool || !d_alloc_cmds || !d_begin || !d_begin_rp ||
       !d_end_rp || !d_copy || !d_end || !d_create_fence || !d_submit || !d_wait || !d_get_queue) {
      fprintf(stderr, "vk_test: device entry points missing\n");
      return 1;
   }

   VkQueue queue = VK_NULL_HANDLE;
   d_get_queue(dev, 0, 0, &queue);
   VkCommandPoolCreateInfo pci = {0};
   pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pci.queueFamilyIndex = 0;
   VkCommandPool pool;
   CHECK_VK(d_create_pool(dev, &pci, NULL, &pool));

   /* ---- image ---- */
   VkImageCreateInfo ici = {0};
   ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   ici.imageType = VK_IMAGE_TYPE_2D;
   ici.format = VK_FORMAT_B8G8R8A8_UNORM;
   ici.extent.width = WIDTH;
   ici.extent.height = HEIGHT;
   ici.extent.depth = 1;
   ici.mipLevels = 1;
   ici.arrayLayers = 1;
   ici.samples = VK_SAMPLE_COUNT_1_BIT;
   ici.tiling = VK_IMAGE_TILING_OPTIMAL;
   ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   VkImage image;
   CHECK_VK(d_create_image(dev, &ici, NULL, &image));
   VkMemoryRequirements ireqs;
   d_image_reqs(dev, image, &ireqs);
   VkMemoryAllocateInfo mai = {0};
   mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   mai.allocationSize = ireqs.size;
   mai.memoryTypeIndex = find_memory_type(&mem, ireqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (mai.memoryTypeIndex == UINT32_MAX)
      mai.memoryTypeIndex = pick_memory_type(&mem, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   VkDeviceMemory image_mem;
   CHECK_VK(d_alloc(dev, &mai, NULL, &image_mem));
   CHECK_VK(d_bind_image(dev, image, image_mem, 0));
   LOG("image %ux%u bound (%llu bytes, type %u)\n", WIDTH, HEIGHT, (unsigned long long)ireqs.size,
       mai.memoryTypeIndex);

   VkImageViewCreateInfo vci = {0};
   vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   vci.image = image;
   vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
   vci.format = ici.format;
   vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   vci.subresourceRange.levelCount = 1;
   vci.subresourceRange.layerCount = 1;
   VkImageView view;
   CHECK_VK(d_create_view(dev, &vci, NULL, &view));

   /* ---- render pass: one clear, then the image is ready to be copied ---- */
   VkAttachmentDescription att = {0};
   att.format = ici.format;
   att.samples = VK_SAMPLE_COUNT_1_BIT;
   att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
   att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
   att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
   VkSubpassDescription sub = {0};
   sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
   sub.colorAttachmentCount = 1;
   sub.pColorAttachments = &ref;
   VkRenderPassCreateInfo rpci = {0};
   rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   rpci.attachmentCount = 1;
   rpci.pAttachments = &att;
   rpci.subpassCount = 1;
   rpci.pSubpasses = &sub;
   VkRenderPass rp;
   CHECK_VK(d_create_rp(dev, &rpci, NULL, &rp));

   VkFramebufferCreateInfo fbci = {0};
   fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   fbci.renderPass = rp;
   fbci.attachmentCount = 1;
   fbci.pAttachments = &view;
   fbci.width = WIDTH;
   fbci.height = HEIGHT;
   fbci.layers = 1;
   VkFramebuffer fb;
   CHECK_VK(d_create_fb(dev, &fbci, NULL, &fb));

   /* ---- buffer to copy into ---- */
   VkBufferCreateInfo bci = {0};
   bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   bci.size = (uint64_t)WIDTH * HEIGHT * 4u;
   bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   VkBuffer buffer;
   CHECK_VK(d_create_buffer(dev, &bci, NULL, &buffer));
   VkMemoryRequirements breqs;
   d_buffer_reqs(dev, buffer, &breqs);
   mai.allocationSize = breqs.size;
   mai.memoryTypeIndex = find_memory_type(&mem, breqs.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (mai.memoryTypeIndex == UINT32_MAX) {
      fprintf(stderr, "vk_test: no host-visible coherent memory type for the readback buffer\n");
      return 1;
   }
   VkDeviceMemory readback;
   CHECK_VK(d_alloc(dev, &mai, NULL, &readback));
   CHECK_VK(d_bind_buffer(dev, buffer, readback, 0));

   /* ---- record: clear + copy ---- */
   VkCommandBufferAllocateInfo cbai = {0};
   cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cbai.commandPool = pool;
   cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cbai.commandBufferCount = 1;
   VkCommandBuffer cmd;
   CHECK_VK(d_alloc_cmds(dev, &cbai, &cmd));
   VkCommandBufferBeginInfo cbbi = {0};
   cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   CHECK_VK(d_begin(cmd, &cbbi));

   VkClearValue clear;
   memset(&clear, 0, sizeof clear);
   clear.color.float32[0] = (float)CLEAR_R / 255.0f;
   clear.color.float32[1] = (float)CLEAR_G / 255.0f;
   clear.color.float32[2] = (float)CLEAR_B / 255.0f;
   clear.color.float32[3] = (float)CLEAR_A / 255.0f;
   VkRenderPassBeginInfo rbi = {0};
   rbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rbi.renderPass = rp;
   rbi.framebuffer = fb;
   rbi.renderArea.extent.width = WIDTH;
   rbi.renderArea.extent.height = HEIGHT;
   rbi.clearValueCount = 1;
   rbi.pClearValues = &clear;
   d_begin_rp(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
   d_end_rp(cmd);

   if (d_barrier) {
      VkImageMemoryBarrier imb = {0};
      imb.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      imb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      imb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      imb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      imb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      imb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      imb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      imb.image = image;
      imb.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      imb.subresourceRange.levelCount = 1;
      imb.subresourceRange.layerCount = 1;
      d_barrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, NULL, 0, NULL, 1, &imb);
   }

   VkBufferImageCopy region = {0};
   region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width = WIDTH;
   region.imageExtent.height = HEIGHT;
   region.imageExtent.depth = 1;
   d_copy(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);

   CHECK_VK(d_end(cmd));

   VkFenceCreateInfo fci = {0};
   fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   VkFence fence;
   CHECK_VK(d_create_fence(dev, &fci, NULL, &fence));
   VkSubmitInfo si = {0};
   si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   si.commandBufferCount = 1;
   si.pCommandBuffers = &cmd;
   CHECK_VK(d_submit(queue, 1, &si, fence));
   CHECK_VK(d_wait(dev, 1, &fence, VK_TRUE, 5000000000ull /* 5 s */));
   LOG("clear+copy submitted and retired\n");

   /* ---- read back and check ---- */
   void *mapped = NULL;
   CHECK_VK(d_map(dev, readback, 0, bci.size, 0, &mapped));
   const uint8_t *px = mapped;
   const uint8_t b = px[0], g = px[1], r = px[2], a = px[3];
   const uint8_t b2 = px[(WIDTH * HEIGHT - 1) * 4 + 0];
   const uint8_t g2 = px[(WIDTH * HEIGHT - 1) * 4 + 1];
   const uint8_t r2 = px[(WIDTH * HEIGHT - 1) * 4 + 2];
   d_unmap(dev, readback);
   d_idle(queue);

   const int ok = r == CLEAR_R && g == CLEAR_G && b == CLEAR_B && a == CLEAR_A &&
                  r2 == CLEAR_R && g2 == CLEAR_G && b2 == CLEAR_B;
   LOG("%s clear=%02x,%02x,%02x,%02x readback(0,0)=%02x,%02x,%02x,%02x readback(last)=%02x,%02x,%02x (%ux%u, %llu ms)\n",
       ok ? "PASS" : "FAIL", CLEAR_R, CLEAR_G, CLEAR_B, CLEAR_A, r, g, b, a, r2, g2, b2, WIDTH, HEIGHT,
       (unsigned long long)(now_ms() - began));
   return ok ? 0 : 2;
}
