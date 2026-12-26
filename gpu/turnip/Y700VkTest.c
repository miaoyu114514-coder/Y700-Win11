/* SPDX-License-Identifier: MIT
 * Y700VkTest.exe — Live Vulkan 1.4 Hardware Verification on Qualcomm Adreno 830 (Mesa Turnip Windows ARM64)
 * Tests:
 *   1. Turnip ICD enumeration + Vulkan 1.4 Physical Device properties & extensions
 *   2. vkCmdFillBuffer GPU transfer test (0xCAFEBABE)
 *   3. Full 3D Graphics Pipeline (SPIR-V Vertex+Fragment shaders -> NIR -> Adreno 830 IR3 -> Rasterizer -> GMEM -> Readback + BMP!)
 */
#define WIN32_LEAN_AND_MEAN
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "tri_vert_spv.h"
#include "tri_frag_spv.h"

#define CHECK_VK(call) do { \
    VkResult _r = (call); \
    if (_r != VK_SUCCESS) { \
        printf("FAIL: %s -> VkResult %d\n", #call, (int)_r); \
        return 1; \
    } \
} while (0)

static void save_bmp(const char *path, int w, int h, const uint8_t *bgra) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t imgSize = (uint32_t)(w * h * 4);
    uint32_t fileSize = 54 + imgSize;
    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &fileSize, 4);
    uint32_t off = 54; memcpy(hdr + 10, &off, 4);
    uint32_t dib = 40; memcpy(hdr + 14, &dib, 4);
    int32_t ww = w, hh = -h; memcpy(hdr + 18, &ww, 4); memcpy(hdr + 22, &hh, 4);
    uint16_t planes = 1, bpp = 32; memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    memcpy(hdr + 34, &imgSize, 4);
    fwrite(hdr, 1, 54, f);
    fwrite(bgra, 1, imgSize, f);
    fclose(f);
}

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags req) {
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & req) == req)
            return i;
    }
    return 0;
}

static LONG CALLBACK crash_handler(PEXCEPTION_POINTERS ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == 0x406D1388) return EXCEPTION_CONTINUE_SEARCH;
    PVOID addr = ep->ExceptionRecord->ExceptionAddress;
    HMODULE mod = NULL;
    char modName[260] = "unknown";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &mod)) {
        GetModuleFileNameA(mod, modName, sizeof(modName));
    }
    uint32_t insn = 0;
    if (addr) insn = *(volatile uint32_t *)addr;
    printf("\n[CRASH] Exception=0x%08lX at %p (mod=%s +0x%llX) insn=0x%08X\n",
           code, addr, modName, (unsigned long long)((uintptr_t)addr - (uintptr_t)mod), insn);
    fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    AddVectoredExceptionHandler(1, crash_handler);
    printf("=== 1. Loading Windows ARM64 Mesa Turnip (vulkan_freedreno.dll) ===\n");
    HMODULE dll = LoadLibraryW(L"C:\\Y700Gpu\\vulkan_freedreno.dll");
    if (!dll) dll = LoadLibraryW(L"vulkan_freedreno.dll");
    if (!dll) {
        printf("LoadLibrary(vulkan_freedreno.dll) failed: err=%lu\n", GetLastError());
        return 1;
    }

    PFN_vkGetInstanceProcAddr pGipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(dll, "vk_icdGetInstanceProcAddr");
    if (!pGipa) { printf("Missing vk_icdGetInstanceProcAddr\n"); return 1; }

    #define LOAD_GLOBAL(fn) PFN_##fn p_##fn = (PFN_##fn)pGipa(VK_NULL_HANDLE, #fn)
    LOAD_GLOBAL(vkCreateInstance);
    LOAD_GLOBAL(vkEnumerateInstanceExtensionProperties);

    uint32_t extCount = 0;
    p_vkEnumerateInstanceExtensionProperties(NULL, &extCount, NULL);
    VkExtensionProperties *exts = (VkExtensionProperties *)calloc(extCount ? extCount : 1, sizeof(*exts));
    if (extCount) p_vkEnumerateInstanceExtensionProperties(NULL, &extCount, exts);
    int hasWin32Surf = 0;
    for (uint32_t i = 0; i < extCount; i++) {
        if (strcmp(exts[i].extensionName, "VK_KHR_win32_surface") == 0) hasWin32Surf = 1;
    }
    printf("Instance extensions: %u (VK_KHR_win32_surface=%s)\n", extCount, hasWin32Surf ? "YES" : "NO");
    free(exts);

    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Y700VkTest", .apiVersion = VK_API_VERSION_1_4 };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance inst = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateInstance(&ici, NULL, &inst));

    #define LOAD_INST(fn) PFN_##fn p_##fn = (PFN_##fn)pGipa(inst, #fn)
    LOAD_INST(vkEnumeratePhysicalDevices);
    LOAD_INST(vkGetPhysicalDeviceProperties);
    LOAD_INST(vkGetPhysicalDeviceMemoryProperties);
    LOAD_INST(vkEnumerateDeviceExtensionProperties);
    LOAD_INST(vkCreateDevice);
    LOAD_INST(vkGetDeviceQueue);
    LOAD_INST(vkCreateBuffer);
    LOAD_INST(vkGetBufferMemoryRequirements);
    LOAD_INST(vkCreateImage);
    LOAD_INST(vkGetImageMemoryRequirements);
    LOAD_INST(vkBindImageMemory);
    LOAD_INST(vkCreateImageView);
    LOAD_INST(vkAllocateMemory);
    LOAD_INST(vkBindBufferMemory);
    LOAD_INST(vkMapMemory);
    LOAD_INST(vkCreateShaderModule);
    LOAD_INST(vkCreateRenderPass);
    LOAD_INST(vkCreateFramebuffer);
    LOAD_INST(vkCreatePipelineLayout);
    LOAD_INST(vkCreateGraphicsPipelines);
    LOAD_INST(vkCreateCommandPool);
    LOAD_INST(vkAllocateCommandBuffers);
    LOAD_INST(vkBeginCommandBuffer);
    LOAD_INST(vkCmdFillBuffer);
    LOAD_INST(vkCmdBeginRenderPass);
    LOAD_INST(vkCmdBindPipeline);
    LOAD_INST(vkCmdDraw);
    LOAD_INST(vkCmdEndRenderPass);
    LOAD_INST(vkCmdPipelineBarrier);
    LOAD_INST(vkCmdCopyImageToBuffer);
    LOAD_INST(vkEndCommandBuffer);
    LOAD_INST(vkQueueSubmit);
    LOAD_INST(vkQueueWaitIdle);
    LOAD_INST(vkDestroyDevice);
    LOAD_INST(vkDestroyInstance);

    uint32_t gpuCount = 0;
    CHECK_VK(p_vkEnumeratePhysicalDevices(inst, &gpuCount, NULL));
    printf("vkEnumeratePhysicalDevices -> count=%u\n", gpuCount);
    if (gpuCount == 0) return 2;

    VkPhysicalDevice phys = VK_NULL_HANDLE;
    uint32_t one = 1;
    CHECK_VK(p_vkEnumeratePhysicalDevices(inst, &one, &phys));

    VkPhysicalDeviceProperties props = {0};
    p_vkGetPhysicalDeviceProperties(phys, &props);
    printf("GPU[0]: '%s' vendor=0x%04x device=0x%04x API=%u.%u.%u driver=0x%x\n",
           props.deviceName, props.vendorID, props.deviceID,
           VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
           VK_API_VERSION_PATCH(props.apiVersion), props.driverVersion);

    uint32_t devExtCount = 0;
    p_vkEnumerateDeviceExtensionProperties(phys, NULL, &devExtCount, NULL);
    VkExtensionProperties *dexts = (VkExtensionProperties *)calloc(devExtCount ? devExtCount : 1, sizeof(*dexts));
    if (devExtCount) p_vkEnumerateDeviceExtensionProperties(phys, NULL, &devExtCount, dexts);
    int hasSwapchain = 0;
    for (uint32_t i = 0; i < devExtCount; i++) {
        if (strcmp(dexts[i].extensionName, "VK_KHR_swapchain") == 0) hasSwapchain = 1;
    }
    printf("Device extensions: %u (VK_KHR_swapchain=%s)\n", devExtCount, hasSwapchain ? "YES" : "NO");
    free(dexts);

    VkPhysicalDeviceMemoryProperties memProps = {0};
    p_vkGetPhysicalDeviceMemoryProperties(phys, &memProps);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &prio };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci };
    VkDevice dev = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateDevice(phys, &dci, NULL, &dev));
    VkQueue queue = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(dev, 0, 0, &queue);

    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0 };
    VkCommandPool pool = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateCommandPool(dev, &cpci, NULL, &pool));

    /* ---- Test 2: vkCmdFillBuffer ---- */
    printf("\n=== 2. Vulkan Transfer Test (vkCmdFillBuffer) ===\n");
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4096, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkBuffer fillBuf = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateBuffer(dev, &bci, NULL, &fillBuf));
    VkMemoryRequirements req = {0};
    p_vkGetBufferMemoryRequirements(dev, fillBuf, &req);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = find_mem_type(&memProps, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) };
    VkDeviceMemory fillMem = VK_NULL_HANDLE;
    CHECK_VK(p_vkAllocateMemory(dev, &mai, NULL, &fillMem));
    CHECK_VK(p_vkBindBufferMemory(dev, fillBuf, fillMem, 0));
    void *fillPtr = NULL;
    CHECK_VK(p_vkMapMemory(dev, fillMem, 0, 4096, 0, &fillPtr));
    memset(fillPtr, 0x11, 4096);

    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    CHECK_VK(p_vkAllocateCommandBuffers(dev, &cbai, &cmd));
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CHECK_VK(p_vkBeginCommandBuffer(cmd, &cbbi));
    p_vkCmdFillBuffer(cmd, fillBuf, 0, 256, 0xCAFEBABEu);
    CHECK_VK(p_vkEndCommandBuffer(cmd));
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    CHECK_VK(p_vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    CHECK_VK(p_vkQueueWaitIdle(queue));
    uint32_t *fw = (uint32_t *)fillPtr;
    printf("vkCmdFillBuffer readback: [0..3]=0x%08X 0x%08X 0x%08X 0x%08X -> %s\n",
           fw[0], fw[1], fw[2], fw[3], fw[0] == 0xCAFEBABEu ? "PASS!!" : "FAIL");
    if (fw[0] != 0xCAFEBABEu) return 3;

    /* ---- Test 3: Full 3D Graphics Pipeline (SPIR-V -> NIR -> Adreno 830 IR3 -> RenderPass -> Readback) ---- */
    printf("\n=== 3. Full 3D Graphics Pipeline Test (256x256 Shaded RGB Triangle on Adreno 830) ===\n");
    const uint32_t W = 256, H = 256;
    VkImageCreateInfo imgInfo = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_B8G8R8A8_UNORM, .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImage img = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateImage(dev, &imgInfo, NULL, &img));
    VkMemoryRequirements ireq = {0};
    p_vkGetImageMemoryRequirements(dev, img, &ireq);
    VkMemoryAllocateInfo imai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = ireq.size,
                                  .memoryTypeIndex = find_mem_type(&memProps, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory imgMem = VK_NULL_HANDLE;
    CHECK_VK(p_vkAllocateMemory(dev, &imai, NULL, &imgMem));
    CHECK_VK(p_vkBindImageMemory(dev, img, imgMem, 0));

    VkImageViewCreateInfo ivci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_B8G8R8A8_UNORM, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkImageView iv = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateImageView(dev, &ivci, NULL, &iv));

    VkAttachmentDescription att = {
        .format = VK_FORMAT_B8G8R8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
    };
    VkAttachmentReference ref = { .attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref };
    VkRenderPassCreateInfo rpci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &att, .subpassCount = 1, .pSubpasses = &sp };
    VkRenderPass rp = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateRenderPass(dev, &rpci, NULL, &rp));

    VkFramebufferCreateInfo fbci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 1, .pAttachments = &iv, .width = W, .height = H, .layers = 1 };
    VkFramebuffer fb = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateFramebuffer(dev, &fbci, NULL, &fb));

    VkShaderModuleCreateInfo vsci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(tri_vert_spv), .pCode = tri_vert_spv };
    VkShaderModuleCreateInfo fsci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(tri_frag_spv), .pCode = tri_frag_spv };
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateShaderModule(dev, &vsci, NULL, &vs));
    CHECK_VK(p_vkCreateShaderModule(dev, &fsci, NULL, &fs));

    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main" }
    };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, (float)W, (float)H, 0.0f, 1.0f };
    VkRect2D sc = { {0, 0}, {W, H} };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState cba = { .colorWriteMask = 0xF };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba };
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout pl = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreatePipelineLayout(dev, &plci, NULL, &pl));

    VkGraphicsPipelineCreateInfo gpci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps,
        .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb,
        .layout = pl, .renderPass = rp, .subpass = 0
    };
    VkPipeline pipe = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe));
    printf("Compiled SPIR-V -> NIR -> Adreno 830 IR3 graphics pipeline OK!\n");

    VkBufferCreateInfo rbci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = W * H * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkBuffer rbBuf = VK_NULL_HANDLE;
    CHECK_VK(p_vkCreateBuffer(dev, &rbci, NULL, &rbBuf));
    VkMemoryRequirements rbreq = {0};
    p_vkGetBufferMemoryRequirements(dev, rbBuf, &rbreq);
    VkMemoryAllocateInfo rbmai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rbreq.size,
                                   .memoryTypeIndex = find_mem_type(&memProps, rbreq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) };
    VkDeviceMemory rbMem = VK_NULL_HANDLE;
    CHECK_VK(p_vkAllocateMemory(dev, &rbmai, NULL, &rbMem));
    CHECK_VK(p_vkBindBufferMemory(dev, rbBuf, rbMem, 0));
    uint8_t *rbPtr = NULL;
    CHECK_VK(p_vkMapMemory(dev, rbMem, 0, W * H * 4, 0, (void **)&rbPtr));
    memset(rbPtr, 0, W * H * 4);

    VkCommandBuffer cmd2 = VK_NULL_HANDLE;
    CHECK_VK(p_vkAllocateCommandBuffers(dev, &cbai, &cmd2));
    CHECK_VK(p_vkBeginCommandBuffer(cmd2, &cbbi));
    VkClearValue clearVal = { .color = { .float32 = { 0.0625f, 0.125f, 0.25f, 1.0f } } }; /* BGRA ~(64,32,16,255) */
    VkRenderPassBeginInfo rpbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb,
                                   .renderArea = { {0, 0}, {W, H} }, .clearValueCount = 1, .pClearValues = &clearVal };
    p_vkCmdBeginRenderPass(cmd2, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    p_vkCmdBindPipeline(cmd2, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    p_vkCmdDraw(cmd2, 3, 1, 0, 0);
    p_vkCmdEndRenderPass(cmd2);

    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
    p_vkCmdCopyImageToBuffer(cmd2, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbBuf, 1, &region);
    CHECK_VK(p_vkEndCommandBuffer(cmd2));

    VkSubmitInfo si2 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd2 };
    CHECK_VK(p_vkQueueSubmit(queue, 1, &si2, VK_NULL_HANDLE));
    CHECK_VK(p_vkQueueWaitIdle(queue));

    uint32_t *px = (uint32_t *)rbPtr;
    uint32_t corner = px[4 * W + 4];
    uint32_t center = px[(H / 2) * W + (W / 2)];
    uint32_t topTip = px[(H / 4) * W + (W / 2)];
    printf("Rendered pixels (BGRA): corner(4,4)=0x%08X  center(128,128)=0x%08X  top(64,128)=0x%08X\n",
           corner, center, topTip);
    save_bmp("C:\\Y700Gpu\\adreno830_triangle.bmp", W, H, rbPtr);
    printf("Saved rendered BMP -> C:\\Y700Gpu\\adreno830_triangle.bmp\n");

    int pass3d = (corner != 0 && center != 0 && center != corner && topTip != corner);
    printf("3D Hardware RenderPass Verdict: %s\n", pass3d ? "PASS!! (Real Adreno 830 3D Shader Rasterization!)" : "FAIL");

    p_vkDestroyDevice(dev, NULL);
    p_vkDestroyInstance(inst, NULL);
    FreeLibrary(dll);
    return pass3d ? 0 : 4;
}
