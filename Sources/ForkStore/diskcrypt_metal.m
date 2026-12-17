/* The GPU key search on Metal (macOS); see diskcrypt_gpu.h.  The kernel below
 * must stay in step with mdb_plausible and the RC4 in diskimage.c/diskcrypt.c:
 * the key is the little-endian counter, the keystream RC4 keyed by the five
 * bytes, and the plausibility fields are the same. */

#include "diskcrypt_gpu.h"

#ifdef __APPLE__
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <string.h>

#if !__has_feature(objc_arc)
#error "diskcrypt_metal.m needs ARC"
#endif

static const char *kernel_source =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "static inline uint be16(thread const uchar *p) { return ((uint)p[0] << 8) | p[1]; }\n"
    "static inline uint be32(thread const uchar *p) {\n"
    "  return ((uint)p[0] << 24) | ((uint)p[1] << 16) | ((uint)p[2] << 8) | p[3];\n"
    "}\n"
    "static inline bool plausible(thread const uchar *m) {\n"
    "  uint sig = be16(m);\n"
    "  if (sig == 0x4244u) {\n"
    "    uint vbm = be16(m + 0x0E), alb = be32(m + 0x14), nm = be16(m + 0x12);\n"
    "    return vbm == 3u && alb != 0u && (alb % 512u) == 0u && alb <= 0x01000000u && nm != 0u;\n"
    "  }\n"
    "  if (sig == 0xD2D7u) {\n"
    "    uint dst = be16(m + 0x0E), alb = be32(m + 0x14), nm = be16(m + 0x12);\n"
    "    return dst >= 1u && dst <= 64u && alb != 0u && (alb % 512u) == 0u && alb <= 0x01000000u && nm != 0u;\n"
    "  }\n"
    "  if (sig == 0x482Bu || sig == 0x4858u) {\n"
    "    uint ver = be16(m + 0x02), bs = be32(m + 0x28);\n"
    "    return (ver == 4u || ver == 5u) && bs >= 512u && bs <= 0x00100000u && (bs & (bs - 1u)) == 0u;\n"
    "  }\n"
    "  return false;\n"
    "}\n"
    "kernel void keysearch(device const uchar *cipher [[buffer(0)]],\n"
    "                      constant uint &probe_len [[buffer(1)]],\n"
    "                      constant uint &skip [[buffer(2)]],\n"
    "                      constant ulong &start [[buffer(3)]],\n"
    "                      constant ulong &count [[buffer(4)]],\n"
    "                      device atomic_uint *found_count [[buffer(5)]],\n"
    "                      device uchar *found_keys [[buffer(6)]],\n"
    "                      constant uint &max_out [[buffer(7)]],\n"
    "                      uint gid [[thread_position_in_grid]]) {\n"
    "  if ((ulong)gid >= count) return;\n"
    "  ulong c = start + (ulong)gid;\n"
    "  uchar key[5];\n"
    "  for (int i = 0; i < 5; i++) key[i] = (uchar)(c >> (8 * i));\n"
    "  uchar S[256];\n"
    "  for (int i = 0; i < 256; i++) S[i] = (uchar)i;\n"
    "  uchar j = 0;\n"
    "  for (int i = 0; i < 256; i++) { j = (uchar)(j + S[i] + key[i % 5]); uchar t = S[i]; S[i] = S[j]; S[j] = t; }\n"
    "  uchar a = 0, b = 0;\n"
    "  for (uint k = 0; k < skip; k++) { a = (uchar)(a + 1); b = (uchar)(b + S[a]); uchar t = S[a]; S[a] = S[b]; S[b] = t; }\n"
    "  uchar mdb[0x30];\n"
    "  for (uint k = 0; k < probe_len; k++) {\n"
    "    a = (uchar)(a + 1); b = (uchar)(b + S[a]); uchar t = S[a]; S[a] = S[b]; S[b] = t;\n"
    "    mdb[k] = cipher[k] ^ S[(uchar)(S[a] + S[b])];\n"
    "  }\n"
    "  if (plausible(mdb)) {\n"
    "    uint idx = atomic_fetch_add_explicit(found_count, 1u, memory_order_relaxed);\n"
    "    if (idx < max_out) for (int i = 0; i < 5; i++) found_keys[idx * 5 + i] = key[i];\n"
    "  }\n"
    "}\n";

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static id<MTLComputePipelineState> pipeline;
static bool tried_setup;

static void setup(void)
{
    if (tried_setup)
        return;
    tried_setup = true;
    @autoreleasepool {
        device = MTLCreateSystemDefaultDevice();
        if (!device)
            return;
        NSError *err = nil;
        id<MTLLibrary> lib = [device newLibraryWithSource:[NSString stringWithUTF8String:kernel_source]
                                                  options:nil
                                                    error:&err];
        if (!lib) {
            device = nil;
            return;
        }
        id<MTLFunction> fn = [lib newFunctionWithName:@"keysearch"];
        pipeline = [device newComputePipelineStateWithFunction:fn error:&err];
        if (!pipeline) {
            device = nil;
            return;
        }
        queue = [device newCommandQueue];
    }
}

bool diskcrypt_gpu_available(void)
{
    setup();
    return device != nil && pipeline != nil && queue != nil;
}

int diskcrypt_gpu_search(const uint8_t *probe, uint32_t probe_len, uint32_t skip, uint64_t start, uint64_t count,
                         uint8_t *out_keys, int max_out)
{
    if (!diskcrypt_gpu_available() || probe_len > DISKCRYPT_GPU_PROBE_LEN || count == 0 || max_out <= 0)
        return -1;
    @autoreleasepool {
        id<MTLBuffer> cipher = [device newBufferWithBytes:probe length:probe_len options:MTLResourceStorageModeShared];
        id<MTLBuffer> keys = [device newBufferWithLength:(NSUInteger)max_out * 5 options:MTLResourceStorageModeShared];
        id<MTLBuffer> fc = [device newBufferWithLength:sizeof(uint32_t) options:MTLResourceStorageModeShared];
        if (!cipher || !keys || !fc)
            return -1;
        *(uint32_t *)fc.contents = 0;

        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setComputePipelineState:pipeline];
        [enc setBuffer:cipher offset:0 atIndex:0];
        uint32_t pl = probe_len, sk = skip, mo = (uint32_t)max_out;
        uint64_t st = start, cn = count;
        [enc setBytes:&pl length:sizeof pl atIndex:1];
        [enc setBytes:&sk length:sizeof sk atIndex:2];
        [enc setBytes:&st length:sizeof st atIndex:3];
        [enc setBytes:&cn length:sizeof cn atIndex:4];
        [enc setBuffer:fc offset:0 atIndex:5];
        [enc setBuffer:keys offset:0 atIndex:6];
        [enc setBytes:&mo length:sizeof mo atIndex:7];

        /* RC4's 256-byte per-thread S array spills to thread memory, so a
         * small threadgroup keeps occupancy up (tuned on an M1). */
        NSUInteger tg = pipeline.threadExecutionWidth;
        if (tg < 1)
            tg = 32;
        MTLSize grid = MTLSizeMake((NSUInteger)count, 1, 1);
        MTLSize group = MTLSizeMake(tg, 1, 1);
        [enc dispatchThreads:grid threadsPerThreadgroup:group];
        [enc endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        if (cmd.status != MTLCommandBufferStatusCompleted)
            return -1;

        uint32_t found = *(uint32_t *)fc.contents;
        if (found > (uint32_t)max_out)
            found = (uint32_t)max_out;
        memcpy(out_keys, keys.contents, (size_t)found * 5);
        return (int)found;
    }
}

#endif /* __APPLE__ */
