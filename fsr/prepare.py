"""Copies the parts of AMD's FidelityFX SDK 1.1.4 (MIT) the console build needs into tree/, with the Windows-only bits replaced.
SPDX-License-Identifier: GPL-3.0-or-later   usage: prepare.py FFX_SDK_DIR TREE_DIR"""
import os, re, shutil, sys
sdk, tree = sys.argv[1:3]
shutil.rmtree(tree, ignore_errors=True)
def cp(src, dst, edit=lambda t: t):
    os.makedirs(os.path.dirname(f'{tree}/{dst}'), exist_ok=True)
    t = open(f'{sdk}/{src}', encoding='utf-8', errors='replace').read().replace('\ufeff', '')
    open(f'{tree}/{dst}', 'w').write(edit(t).replace('FidelityFx/', 'FidelityFX/'))
def once(a, b):
    def f(t):
        assert a in t, a
        return t.replace(a, b)
    return f
# a wide character is 4 bytes here, not 2: the private parts that hold names need more room
def host(t):
    t = re.sub(r'(#define FFX_(?:FSR3UPSCALER|FRAMEINTERPOLATION|OPTICALFLOW)_CONTEXT_SIZE\s+)\(([^\n]+)\)', r'\1((\2) * 2)', t)
    t = t.replace('    uint32_t data[FFX_', '    alignas(64) uint32_t data[FFX_')      # structs are placed on top of it
    t = t.replace('''    {                                               \\
        return (y);  ''', '''    {                                               \\
        return (decltype(y))ffx_failed(__FILE__, __LINE__, #x, (int)(y));  ''')
    return t.replace('__declspec(dllexport)', '')
for top, dst in (('sdk/include/FidelityFX/host', 'include/FidelityFX/host'), ('sdk/include/FidelityFX/gpu', 'include/FidelityFX/gpu'), ('ffx-api/include/ffx_api', 'include/ffx_api')):
    for d, _, fs in os.walk(f'{sdk}/{top}'):
        for f in fs:
            if f.endswith(('.h', '.hpp')):
                r = os.path.relpath(f'{d}/{f}', f'{sdk}/{top}')
                cp(f'{top}/{r}', f'{dst}/{r}', host)
S = 'sdk/src'
def backend(t):
    t = t.replace('#include <codecvt>  // this is deprecated so it\'s just a fallback solution', '#include "compat.h"')
    a = t.index('#else\nvoid ConvertUTF8ToUTF16'); b = t.index('#endif  // _WIN32', a)
    t = t[:a] + '''#else
void ConvertUTF8ToUTF16(const char* in, wchar_t* out, size_t n) { ffx_widen(out, n, in); }
void ConvertUTF16ToUTF8(const wchar_t* in, char* out, size_t n) { ffx_narrow(out, n, in); }
''' + t[b:]
    # the arrays in the scratch block at 64-byte steps (AMD: 4), as their contents need
    t = t.replace(', sizeof(uint32_t));', ', 64);').replace('(uint8_t*)((BackendContext_VK*)(backendContext + 1))', '(uint8_t*)FFX_ALIGN_UP((uintptr_t)(backendContext + 1), 64)')
    t = t.replace('return FFX_ALIGN_UP(sizeof(BackendContext_VK) +', 'return FFX_ALIGN_UP(64 + sizeof(BackendContext_VK) +')
    # The memory type with everything asked for and the least besides: AMD's own takes the last one with any of it, refuses shared
    # memory for images, and may land in uncached memory.
    a = t.index('uint32_t findMemoryTypeIndex(VkPhysicalDevice physicalDevice, VkMemoryRequirements memRequirements, VkMemoryPropertyFlags requestedProperties, VkMemoryPropertyFlags& outProperties)\n{')
    b = t.index('\n}', a)
    t = t[:t.index('{', a)] + '''{
    VkPhysicalDeviceMemoryProperties m;
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &m);
    uint32_t best = UINT32_MAX;
    int bestExtra = 99;
    for (uint32_t i = 0; i < m.memoryTypeCount; i++) {
        const VkMemoryPropertyFlags f = m.memoryTypes[i].propertyFlags;
        if (!(memRequirements.memoryTypeBits >> i & 1) || (f & requestedProperties) != requestedProperties) continue;
        if ((requestedProperties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && !(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) continue;
        const int extra = __builtin_popcount(f & ~(requestedProperties | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) + (f >= VK_MEMORY_PROPERTY_PROTECTED_BIT ? 50 : 0);
        if (extra < bestExtra) { best = i; bestExtra = extra; outProperties = f; }
    }
    return best;''' + t[b:]
    # say where it went wrong (the console has no debugger)
    t = re.sub(r'return (FFX_ERROR_(?:BACKEND_API_ERROR|OUT_OF_MEMORY));', r'return (FfxErrorCode)ffx_failed(__FILE__, __LINE__, "driver call", (int)\1);', t)
    return t
cp(f'{S}/backends/vk/ffx_vk.cpp', 'src/ffx_vk.cpp', backend)
cp(f'{S}/backends/shared/ffx_shader_blobs.cpp', 'src/ffx_shader_blobs.cpp')
cp(f'{S}/backends/shared/ffx_shader_blobs.h', 'src/ffx_shader_blobs.h')
for e in ('fsr3upscaler', 'opticalflow', 'frameinterpolation'):
    for x in ('cpp', 'h'):
        cp(f'{S}/backends/shared/blob_accessors/ffx_{e}_shaderblobs.{x}', f'src/blob_accessors/ffx_{e}_shaderblobs.{x}')
    for f in os.listdir(f'{sdk}/{S}/components/{e}'):
        if f.endswith(('.cpp', '.h')):
            cp(f'{S}/components/{e}/{f}', f'src/{e}/{f}', lambda t: re.sub(r'std::wstring pipelineName = (L"OF ") \+ std::to_wstring\(level\) \+ L" (\w+)";', r'const wchar_t* pipelineName = L"OF \2";', t).replace('pipelineName.c_str()', 'pipelineName'))
for f in os.listdir(f'{sdk}/{S}/shared'):
    cp(f'{S}/shared/{f}', f'src/{f}')
for f in ('backends.cpp', 'backends.h', 'ffx_api.cpp', 'ffx_provider.h', 'ffx_provider_external.h', 'ffx_provider_fsr3upscale.cpp', 'ffx_provider_fsr3upscale.h', 'ffx_provider_framegeneration.cpp', 'ffx_provider_framegeneration.h', 'validation.cpp', 'validation.h'):
    cp(f'ffx-api/src/{f}', f'src/api/{f}', lambda t: re.sub(r'swprintf\(Name, 255, L"%s%d", ([^;]+), i\);', r'ffx_numbered(Name, 256, \1, i);', t.replace('    if (FFX_OK != (_expr)) return FFX_API_RETURN_ERROR_RUNTIME_ERROR', '    if (int _e = (int)(_expr)) return ffx_failed(__FILE__, __LINE__, #_expr, _e), FFX_API_RETURN_ERROR_RUNTIME_ERROR').replace('return FFX_API_RETURN_ERROR;', 'return ffx_failed(__FILE__, __LINE__, "description", 1), FFX_API_RETURN_ERROR;').replace('ui64', 'ull').replace('return malloc(sz);', 'return aligned_alloc(64, (sz + 63) & ~(size_t)63);')))
shutil.copy(f'{sdk}/LICENSE.txt', f'{tree}/LICENSE.txt')
