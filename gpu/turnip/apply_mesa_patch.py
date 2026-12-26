#!/usr/bin/env python3
"""Patch /tmp/mesa-y700 cleanly to add the Windows ARM64 Y700A830 Turnip KNL backend + Win32 WSI."""
from pathlib import Path
import shutil

MESA = Path("/tmp/mesa-y700")
SRC_KNL = Path("/mnt/l/Y700_Win11/gpu/turnip/tu_knl_y700.cc")

# Copy tu_knl_y700.cc
shutil.copyfile(SRC_KNL, MESA / "src/freedreno/vulkan/tu_knl_y700.cc")

def patch_file(rel: str, old: str, new: str):
    p = MESA / rel
    txt = p.read_text()
    if new in txt:
        print(f"[skip] already patched: {rel}")
        return
    if old not in txt:
        raise RuntimeError(f"Pattern not found in {rel}:\n{old}")
    p.write_text(txt.replace(old, new, 1))
    print(f"[ok] patched {rel}")

# 1. meson.options: add 'y700' freedreno-kmds choice + tu-y700-abi-dir option
patch_file(
    "meson.options",
    "  choices : ['msm', 'kgsl', 'virtio', 'wsl'],",
    "  choices : ['msm', 'kgsl', 'virtio', 'wsl', 'y700'],",
)
patch_file(
    "meson.options",
    "  description : 'List of kernel-mode drivers to enable for freedreno ' +\n                'gallium and vulkan driver',\n)",
    "  description : 'List of kernel-mode drivers to enable for freedreno ' +\n                'gallium and vulkan driver',\n)\n\noption(\n  'tu-y700-abi-dir',\n  type : 'string',\n  value : '',\n  description : 'Directory holding NativeAdrenoABI.h for Y700A830 backend',\n)",
)

# 2. src/freedreno/vulkan/meson.build: enable Win32 WSI + y700 KMD
patch_file(
    "src/freedreno/vulkan/meson.build",
    "if with_platform_wayland\n  tu_deps += dep_wayland_client\n  tu_wsi = true\nendif",
    "if with_platform_wayland\n  tu_deps += dep_wayland_client\n  tu_wsi = true\nendif\n\nif with_platform_windows\n  tu_wsi = true\nendif",
)
patch_file(
    "src/freedreno/vulkan/meson.build",
    "if freedreno_kmds.contains('kgsl')\n  tu_flags += '-DTU_HAS_KGSL'\n  libtu_files += files('tu_knl_kgsl.cc')\nendif",
    "if freedreno_kmds.contains('kgsl')\n  tu_flags += '-DTU_HAS_KGSL'\n  libtu_files += files('tu_knl_kgsl.cc')\nendif\n\nif freedreno_kmds.contains('y700')\n  tu_flags += '-DTU_HAS_Y700'\n  libtu_files += files('tu_knl_y700.cc')\n  libtu_includes += include_directories(get_option('tu-y700-abi-dir'), is_system : false)\nendif",
)

# 3. src/freedreno/vulkan/tu_device.h: add darwin_retire pointer
patch_file(
    "src/freedreno/vulkan/tu_device.h",
    "   struct vk_device vk;\n   struct tu_instance *instance;",
    "   struct vk_device vk;\n   struct tu_instance *instance;\n   void *darwin_retire;",
)

# 4. src/freedreno/vulkan/tu_knl.h: add handle/token fields & loader decl
patch_file(
    "src/freedreno/vulkan/tu_knl.h",
    "   bool implicit_sync : 1;",
    "#ifdef TU_HAS_Y700\n   uint64_t darwin_handle;\n   uint32_t darwin_token;\n   uint64_t darwin_alloc_size;\n   bool darwin_read_only;\n#endif\n   bool implicit_sync : 1;",
)
patch_file(
    "src/freedreno/vulkan/tu_knl.h",
    "VkResult tu_knl_kgsl_load(struct tu_instance *instance, int fd);",
    "VkResult tu_knl_kgsl_load(struct tu_instance *instance, int fd);\nVkResult tu_knl_y700_load(struct tu_instance *instance);",
)

# 5. src/freedreno/vulkan/tu_knl.cc: call tu_knl_y700_load when TU_HAS_Y700
patch_file(
    "src/freedreno/vulkan/tu_knl.cc",
    "#else\n   return VK_ERROR_INCOMPATIBLE_DRIVER;\n#endif\n}",
    "#elif defined(TU_HAS_Y700)\n   struct tu_instance *instance =\n      container_of(vk_instance, struct tu_instance, vk);\n   return tu_knl_y700_load(instance);\n#else\n   return VK_ERROR_INCOMPATIBLE_DRIVER;\n#endif\n}",
)

# 6. src/freedreno/vulkan/tu_wsi.cc: sw_device = true on Windows (GDI BitBlt from real GPU BOs!)
patch_file(
    "src/freedreno/vulkan/tu_wsi.cc",
    "   const struct wsi_device_options options = { .sw_device = false };",
    "#ifdef _WIN32\n   const struct wsi_device_options options = { .sw_device = true };\n#else\n   const struct wsi_device_options options = { .sw_device = false };\n#endif",
)

# 7. src/freedreno/ir3/ir3_lexer.l: Windows UCRT lacks POSIX getline()
patch_file(
    "src/freedreno/ir3/ir3_lexer.l",
    "static size_t yy_input(char *buf, size_t max_size)",
    """#ifdef _WIN32
static ssize_t y700_getline(char **lineptr, size_t *n, FILE *stream) {
  if (!*lineptr || *n == 0) { *n = 256; *lineptr = malloc(*n); if (!*lineptr) return -1; }
  size_t pos = 0; int c;
  while ((c = fgetc(stream)) != EOF) {
    if (pos + 2 > *n) { size_t nn = *n * 2; char *p = realloc(*lineptr, nn); if (!p) return -1; *lineptr = p; *n = nn; }
    (*lineptr)[pos++] = (char)c;
    if (c == '\\n') break;
  }
  if (pos == 0) return -1;
  (*lineptr)[pos] = '\\0';
  return (ssize_t)pos;
}
#define getline y700_getline
#endif
static size_t yy_input(char *buf, size_t max_size)""",
)

# 8. include/drm-uapi/drm.h: guard <sys/ioccom.h> on Windows
patch_file(
    "include/drm-uapi/drm.h",
    "#if defined(__GNU__)\n#include <sys/ioctl.h>\n#else\n#include <sys/ioccom.h>\n#endif",
    "#if defined(__GNU__)\n#include <sys/ioctl.h>\n#elif !defined(_WIN32)\n#include <sys/ioccom.h>\n#else\n#ifndef _IOC\n#define _IO(x,y) (0)\n#define _IOR(x,y,t) (0)\n#define _IOW(x,y,t) (0)\n#define _IOWR(x,y,t) (0)\n#endif\n#endif",
)

# 9. src/freedreno/vulkan/tu_cs_breadcrumbs.cc: stub UDP breadcrumbs on Windows
p_bc = MESA / "src/freedreno/vulkan/tu_cs_breadcrumbs.cc"
bc_txt = p_bc.read_text()
if "#ifdef _WIN32" not in bc_txt:
    p_bc.write_text(
        "#ifdef _WIN32\n"
        "#include \"tu_cs.h\"\n"
        "#include \"tu_device.h\"\n"
        "void tu_breadcrumbs_init(struct tu_device *device) { device->breadcrumbs_ctx = NULL; }\n"
        "void tu_breadcrumbs_finish(struct tu_device *device) { (void)device; }\n"
        "void tu_cs_emit_sync_breadcrumb(struct tu_cs *cs, uint8_t opcode, uint16_t cnt) { (void)cs; (void)opcode; (void)cnt; }\n"
        "#else\n" + bc_txt + "\n#endif\n"
    )
    print("[ok] patched src/freedreno/vulkan/tu_cs_breadcrumbs.cc")
else:
    print("[skip] already patched: src/freedreno/vulkan/tu_cs_breadcrumbs.cc")

# 10. src/freedreno/vulkan/tu_knl.cc: guard <sys/mman.h>, mmap/munmap, and POSIX major/minor/O_CLOEXEC on Windows
patch_file(
    "src/freedreno/vulkan/tu_knl.cc",
    "#include <sys/mman.h>",
    "#ifndef _WIN32\n#include <sys/mman.h>\n#else\n#ifndef O_CLOEXEC\n#define O_CLOEXEC 0\n#endif\n#ifndef major\n#define major(x) (0)\n#define minor(x) (0)\n#endif\n#endif",
)
patch_file(
    "src/freedreno/vulkan/tu_knl.cc",
    "   if (reserve) {\n      void *map = mmap(bo->map, bo->size, PROT_NONE,\n                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);\n      if (map == MAP_FAILED)\n         return vk_errorf(dev, VK_ERROR_MEMORY_MAP_FAILED,\n                          \"Failed to replace mapping with reserved memory\");\n   } else {\n      munmap(bo->map, bo->size);\n   }",
    "#ifndef _WIN32\n   if (reserve) {\n      void *map = mmap(bo->map, bo->size, PROT_NONE,\n                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);\n      if (map == MAP_FAILED)\n         return vk_errorf(dev, VK_ERROR_MEMORY_MAP_FAILED,\n                          \"Failed to replace mapping with reserved memory\");\n   } else {\n      munmap(bo->map, bo->size);\n   }\n#else\n   (void)reserve;\n#endif",
)

# 11. src/freedreno/vulkan/tu_device.cc: makedev stub on Windows
patch_file(
    "src/freedreno/vulkan/tu_device.cc",
    "      makedev(device->local_major, device->local_minor));",
    "#ifdef _WIN32\n      0);\n#else\n      makedev(device->local_major, device->local_minor));\n#endif",
)

# 12. Windows DLL module definition (.def) exporting the Khronos Vulkan ICD entrypoints
(MESA / "src/freedreno/vulkan/vulkan_freedreno.def").write_text(
    "EXPORTS\n"
    "vk_icdGetInstanceProcAddr\n"
    "vk_icdGetPhysicalDeviceProcAddr\n"
    "vk_icdNegotiateLoaderICDInterfaceVersion\n"
)
patch_file(
    "src/freedreno/vulkan/meson.build",
    "  gnu_symbol_visibility : 'hidden',",
    "  vs_module_defs : 'vulkan_freedreno.def',\n  gnu_symbol_visibility : 'hidden',",
)

# 13. src/util/cache_ops_aarch64.c: Windows ARM64 EL0 traps MRS CTR_EL0 (0xC000001D)
patch_file(
    "src/util/cache_ops_aarch64.c",
    "static uint32_t\nget_ctr_el0(void)\n{\n   uint32_t ctr_el0;\n   __asm(\"mrs\\t%x0, ctr_el0\" : \"=r\"(ctr_el0));\n   return ctr_el0;\n}",
    "static uint32_t\nget_ctr_el0(void)\n{\n#if defined(_WIN32)\n   return (4u << 24) | (4u << 16);\n#else\n   uint32_t ctr_el0;\n   __asm(\"mrs\\t%x0, ctr_el0\" : \"=r\"(ctr_el0));\n   return ctr_el0;\n#endif\n}",
)

# 14. src/freedreno/vulkan/tu_wsi.h: enable TU_USE_WSI_PLATFORM on Windows
patch_file(
    "src/freedreno/vulkan/tu_wsi.h",
    "    defined(VK_USE_PLATFORM_DISPLAY_KHR)",
    "    defined(VK_USE_PLATFORM_DISPLAY_KHR) || \\\n    defined(VK_USE_PLATFORM_WIN32_KHR)",
)

# 15. src/freedreno/vulkan/tu_device.cc: advertise VK_KHR_win32_surface
patch_file(
    "src/freedreno/vulkan/tu_device.cc",
    "#ifdef VK_USE_PLATFORM_WAYLAND_KHR\n   .KHR_wayland_surface                 = true,\n#endif",
    "#ifdef VK_USE_PLATFORM_WAYLAND_KHR\n   .KHR_wayland_surface                 = true,\n#endif\n#ifdef VK_USE_PLATFORM_WIN32_KHR\n   .KHR_win32_surface                   = true,\n#endif",
)

print("All Mesa Y700 patches applied cleanly!")
