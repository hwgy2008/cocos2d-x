// Offscreen control for vertex texture reads. Each invocation draws one triangle without the
// engine or a shader translator and checks a pixel against the same RGBA8 input as the regression.
#import <Metal/Metal.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {

const char* SHADER = R"(
#include <metal_stdlib>
using namespace metal;
struct Output
{
    float4 position [[position]];
    float4 color;
};
vertex Output vs(uint i [[vertex_id]], texture2d<Texel> tex [[texture(0)]], sampler smp [[sampler(0)]])
{
    float2 uv = float2(i == 1 ? 1.0 : 0.0, i == 2 ? 1.0 : 0.0);
    Output out;
    out.position = float4(uv * 4.0 - 1.0, 0.0, 1.0);
    out.color = float4(tex.sample(smp, uv, level(0.0)));
    return out;
}
#ifdef PAIRED
fragment float4 fs(Output in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(0)]])
{
    return float4(in.color.rg, tex.sample(smp, float2(0.5)).b, in.color.a);
}
#else
fragment float4 fs(Output in [[stage_in]])
{
    return in.color;
}
#endif
)";

int testVertexSampling(bool useHalf, bool nearest, bool paired)
{
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    std::string source = useHalf ? "#define Texel half\n" : "#define Texel float\n";
    if (paired)
        source += "#define PAIRED\n";
    source += SHADER;
    NSError* error = nil;
    auto library = [device newLibraryWithSource:[NSString stringWithUTF8String:source.c_str()] options:nil error:&error];
    if (!library)
    {
        std::fprintf(stderr, "Metal control: library unavailable: %s\n", error ? error.localizedDescription.UTF8String : "no device");
        return 1;
    }
    auto pipeline = [MTLRenderPipelineDescriptor new];
    pipeline.vertexFunction = [library newFunctionWithName:@"vs"];
    pipeline.fragmentFunction = [library newFunctionWithName:@"fs"];
    pipeline.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    auto state = [device newRenderPipelineStateWithDescriptor:pipeline error:&error];
    if (!state)
    {
        std::fprintf(stderr, "Metal control: pipeline unavailable: %s\n", error ? error.localizedDescription.UTF8String : "missing function");
        return 1;
    }

    auto descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
    descriptor.usage = MTLTextureUsageShaderRead;
    auto image = [device newTextureWithDescriptor:descriptor];
    descriptor.storageMode = MTLStorageModePrivate;
    descriptor.usage = MTLTextureUsageRenderTarget;
    auto target = [device newTextureWithDescriptor:descriptor];
    auto filter = [MTLSamplerDescriptor new];
    filter.minFilter = filter.magFilter = nearest ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
    auto sampler = [device newSamplerStateWithDescriptor:filter];
    auto result = [device newBufferWithLength:256 options:MTLResourceStorageModeShared];
    auto commands = [queue commandBuffer];
    if (!image || !target || !sampler || !result || !commands)
    {
        std::fprintf(stderr, "Metal control: could not allocate draw resources\n");
        return 1;
    }
    const unsigned char color[] = {250, 120, 20, 255};
    unsigned char pixels[4 * 4][4];
    for (auto& pixel : pixels)
        std::memcpy(pixel, color, sizeof(color));
    [image replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:pixels bytesPerRow:4 * sizeof(color)];
    auto pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    auto draw = [commands renderCommandEncoderWithDescriptor:pass];
    [draw setRenderPipelineState:state];
    [draw setVertexTexture:image atIndex:0];
    [draw setVertexSamplerState:sampler atIndex:0];
    if (paired)
    {
        [draw setFragmentTexture:image atIndex:0];
        [draw setFragmentSamplerState:sampler atIndex:0];
    }
    [draw drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [draw endEncoding];
    auto blit = [commands blitCommandEncoder];
    [blit copyFromTexture:target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(1, 1, 0)
               sourceSize:MTLSizeMake(1, 1, 1) toBuffer:result destinationOffset:0 destinationBytesPerRow:256 destinationBytesPerImage:256];
    [blit endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    if (commands.status != MTLCommandBufferStatusCompleted)
    {
        std::fprintf(stderr, "Metal control: %s\n", commands.error ? commands.error.localizedDescription.UTF8String : "incomplete draw");
        return 1;
    }
    const auto pixel = static_cast<const unsigned char*>(result.contents);
    std::printf("Metal control: RGBA %u %u %u %u\n", pixel[0], pixel[1], pixel[2], pixel[3]);
    return std::memcmp(pixel, color, sizeof(color)) == 0 ? 0 : 1;
}

} // namespace

int main(int argc, const char* argv[])
{
    @autoreleasepool
    {
        if (argc != 4)
            return 2;
        return testVertexSampling(!std::strcmp(argv[1], "half"), !std::strcmp(argv[2], "nearest"), !std::strcmp(argv[3], "paired"));
    }
}
