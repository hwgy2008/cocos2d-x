// Offscreen controls for vertex texture reads. Compare native and translated shaders with
// the same geometry and RGBA8 input, independently of the engine's command and resource caches.
#import <Metal/Metal.h>

#include "glsl_optimizer.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

namespace {

const char* SHADER = R"(
#include <metal_stdlib>
using namespace metal;
struct Output
{
    float4 position [[position]];
    Varying v_color;
};
#ifdef ATTRIBUTES
struct Input
{
    float4 position [[attribute(0)]];
    float2 uv [[attribute(1)]];
};
vertex Output vs(Input v [[stage_in]], constant float4x4& matrix [[buffer(1)]],
                 texture2d<Texel> tex [[texture(0)]], sampler smp [[sampler(0)]])
{
    Output out;
    out.position = matrix * v.position;
    float2 uv = v.uv;
#else
vertex Output vs(uint i [[vertex_id]], texture2d<Texel> tex [[texture(0)]], sampler smp [[sampler(0)]])
{
    float2 uv = float2(i == 1 ? 1.0 : 0.0, i == 2 ? 1.0 : 0.0);
    Output out;
    out.position = float4(uv * 4.0 - 1.0, 0.0, 1.0);
#endif
    out.v_color = Varying(tex.sample(smp, uv, level(0.0)));
    return out;
}
#ifdef PAIRED
fragment float4 fs(Output in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(0)]])
{
    return float4(in.v_color.rg, tex.sample(smp, float2(0.5)).b, in.v_color.a);
}
#else
fragment float4 fs(Output in [[stage_in]])
{
    return float4(in.v_color);
}
#endif
)";

id<MTLLibrary> compile(id<MTLDevice> device, const std::string& source)
{
    NSError* error = nil;
    auto library = [device newLibraryWithSource:[NSString stringWithUTF8String:source.c_str()] options:nil error:&error];
    if (!library)
        std::fprintf(stderr, "Metal control: library unavailable: %s\n", error ? error.localizedDescription.UTF8String : "no device");
    return library;
}

// Use only the regression's own inputs. Verify the layout against reflection before binding it.
id<MTLFunction> translatedFunction(id<MTLDevice> device, glslopt_ctx* context, bool vertex, int& position, bool& halfOutput)
{
    std::ifstream file(vertex ? "../Resources/Shaders/regression_VertexTexture.vert" : "../Resources/Shaders/regression_VertexTexture.frag");
    std::string source = vertex ? "" : "#define METAL\n";
    source.append(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    if (!file)
        return nil;
    auto shader = glslopt_optimize(context, vertex ? kGlslOptShaderVertex : kGlslOptShaderFragment, source.c_str(), 0);
    id<MTLFunction> function = nil;
    if (shader && glslopt_get_status(shader))
    {
        const char* code = glslopt_get_output(shader);
        const char* original = glslopt_get_raw_output(shader);
        const bool halfColor = std::strstr(code, "half4 v_color") != nullptr;
        if (vertex)
            halfOutput = halfColor;
        const int inputs = glslopt_shader_get_input_count(shader);
        const int bytes = glslopt_shader_get_uniform_total_size(shader);
        const int textures = glslopt_shader_get_texture_count(shader);
        int slot = -1, uv = -1;
        if (vertex && inputs == 2 && textures == 1)
        {
            const char* name = nullptr;
            glslopt_basic_type type;
            glslopt_precision precision;
            int size, columns, count, location;
            glslopt_shader_get_texture_desc(shader, 0, &name, &type, &precision, &size, &columns, &count, &slot);
            for (int i = 0; i < inputs; ++i)
            {
                glslopt_shader_get_input_desc(shader, i, &name, &type, &precision, &size, &columns, &count, &location);
                if (name && !std::strcmp(name, "a_position"))
                    position = location;
                if (name && !std::strcmp(name, "a_texCoord"))
                    uv = location;
            }
        }
        std::printf("Metal control: %s inputs=%d uniforms=%d textures=%d slot=%d position=%d uv=%d halfColor=%d rawFloatColor=%d floatColor=%d\n",
                    vertex ? "vertex" : "fragment", inputs, bytes, textures, slot, position, uv, halfColor,
                    original && std::strstr(original, "float4 v_color"), std::strstr(code, "float4 v_color") != nullptr);
        if (!vertex || (bytes == 64 && slot == 0 && (position == 0 || position == 1) && uv == 1 - position))
            function = [compile(device, code) newFunctionWithName:vertex ? @"xlatMtlMain1" : @"xlatMtlMain2"];
    }
    if (shader)
        glslopt_shader_delete(shader);
    return function;
}

int testVertexSampling(const std::string& variant, const std::string& input, const std::string& drawMode)
{
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    const bool matchOutput = variant == "matched";
    const bool translateVertex = variant == "translated" || variant == "translated-vertex" || matchOutput;
    const bool translateFragment = variant == "translated" || variant == "translated-fragment";
    const bool attributes = translateVertex || translateFragment || variant == "attributes";
    const bool paired = drawMode == "paired";
    const bool nearest = input == "nearest";
    const bool xy = input == "xy";
    auto pipeline = [MTLRenderPipelineDescriptor new];
    int position = 0;
    bool halfOutput = false;
    if (translateVertex || translateFragment)
    {
        auto context = glslopt_initialize(kGlslTargetMetal);
        if (!context)
        {
            std::fprintf(stderr, "Metal control: could not initialize the shader translator\n");
            return 1;
        }
        if (translateVertex)
        {
            position = -1;
            pipeline.vertexFunction = translatedFunction(device, context, true, position, halfOutput);
        }
        if (translateFragment)
            pipeline.fragmentFunction = translatedFunction(device, context, false, position, halfOutput);
        glslopt_cleanup(context);
    }
    if (!translateVertex || !translateFragment)
    {
        std::string source = variant == "half" ? "#define Texel half\n" : "#define Texel float\n";
        // Only the receiving field changes. Keep the translated producer and the sampled data intact.
        source += matchOutput && halfOutput ? "#define Varying half4\n" : "#define Varying float4\n";
        if (paired)
            source += "#define PAIRED\n";
        if (attributes)
            source += "#define ATTRIBUTES\n";
        auto library = compile(device, source + SHADER);
        if (!translateVertex)
            pipeline.vertexFunction = [library newFunctionWithName:@"vs"];
        if (!translateFragment)
            pipeline.fragmentFunction = [library newFunctionWithName:@"fs"];
    }
    if (!pipeline.vertexFunction || !pipeline.fragmentFunction)
    {
        std::fprintf(stderr, "Metal control: missing shader function or unexpected layout\n");
        return 1;
    }
    const NSUInteger components = xy ? 2 : 4;
    if (attributes)
    {
        auto layout = [MTLVertexDescriptor vertexDescriptor];
        layout.attributes[position].format = xy ? MTLVertexFormatFloat2 : MTLVertexFormatFloat4;
        layout.attributes[1 - position].format = MTLVertexFormatFloat2;
        layout.attributes[1 - position].offset = components * sizeof(float);
        layout.layouts[0].stride = (components + 2) * sizeof(float);
        pipeline.vertexDescriptor = layout;
    }
    NSError* error = nil;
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
    if (attributes)
    {
        const float matrix[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        [draw setVertexBytes:matrix length:sizeof(matrix) atIndex:1];
        const float corners[][6] = {{-1, -1, 0, 1, 0, 0}, {1, -1, 0, 1, 1, 0}, {-1, 1, 0, 1, 0, 1}, {1, 1, 0, 1, 1, 1}};
        const uint16_t indices[] = {0, 1, 2, 2, 1, 3};
        const bool indexed = drawMode == "indexed";
        const NSUInteger count = indexed ? 4 : 6;
        const auto stride = components + 2;
        auto vertices = [device newBufferWithLength:count * stride * sizeof(float) options:MTLResourceStorageModeShared];
        if (!vertices)
        {
            std::fprintf(stderr, "Metal control: vertex allocation failed\n");
            [draw endEncoding];
            return 1;
        }
        for (NSUInteger i = 0; i < count; ++i)
        {
            const auto* src = corners[indexed ? i : indices[i]];
            auto* dst = static_cast<float*>(vertices.contents) + i * stride;
            std::memcpy(dst, src, components * sizeof(float));
            std::memcpy(dst + components, src + 4, 2 * sizeof(float));
        }
        [draw setVertexBuffer:vertices offset:0 atIndex:0];
        if (indexed)
        {
            auto elements = [device newBufferWithLength:sizeof(indices) options:MTLResourceStorageModeShared];
            if (!elements)
            {
                std::fprintf(stderr, "Metal control: index allocation failed\n");
                [draw endEncoding];
                return 1;
            }
            std::memcpy(elements.contents, indices, sizeof(indices));
            [draw drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:6 indexType:MTLIndexTypeUInt16 indexBuffer:elements indexBufferOffset:0];
        }
        else
            [draw drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    }
    else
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
        return testVertexSampling(argv[1], argv[2], argv[3]);
    }
}
