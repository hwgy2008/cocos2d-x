set(COCOS_RENDERER_HEADER
    renderer/CCCallbackCommand.h
    renderer/CCCustomCommand.h
    renderer/CCGroupCommand.h
    renderer/CCMaterial.h
    renderer/CCMeshCommand.h
    renderer/CCPass.h
    renderer/CCPipelineDescriptor.h
    renderer/CCQuadCommand.h
    renderer/CCRenderCommand.h
    renderer/CCRenderCommandPool.h
    renderer/CCRenderState.h
    renderer/CCRenderer.h
    renderer/CCTechnique.h
    renderer/CCTexture2D.h
    renderer/CCTextureAtlas.h
    renderer/CCTextureCache.h
    renderer/CCTextureCube.h
    renderer/CCTextureUtils.h
    renderer/CCTrianglesBatcher.h
    renderer/CCTrianglesCommand.h
    renderer/ccShaders.h

    renderer/backend/Backend.h
    renderer/backend/Buffer.h
    renderer/backend/CommandBuffer.h
    renderer/backend/DepthStencilState.h
    renderer/backend/Device.h
    renderer/backend/Program.h
    renderer/backend/ProgramCache.h
    renderer/backend/Macros.h
    renderer/backend/RenderPassDescriptor.h
    renderer/backend/Texture.h
    renderer/backend/Types.h
    renderer/backend/VertexLayout.h
    renderer/backend/ProgramState.h
    renderer/backend/DeviceInfo.h
    renderer/backend/DeviceResource.h
    renderer/backend/Handle.h
    renderer/backend/SmallVector.h
    renderer/backend/NativeRenderContext.h
    renderer/backend/SurfaceHost.h
    renderer/backend/stream/Commands.h
    renderer/backend/stream/FramePacket.h
    renderer/backend/thread/FrameScheduler.h
    renderer/backend/thread/PerformanceHint.h
    renderer/backend/executor/CommandRules.h
    renderer/backend/executor/CommonExecutor.h
    renderer/backend/executor/ErrorLog.h
    renderer/backend/executor/PassPlanner.h
    renderer/backend/executor/RenderExecutor.h
    renderer/backend/shader/ShaderPrecision.h
    )

set(COCOS_RENDERER_SRC
    renderer/CCCallbackCommand.cpp
    renderer/CCCustomCommand.cpp
    renderer/CCGroupCommand.cpp
    renderer/CCMaterial.cpp
    renderer/CCMeshCommand.cpp
    renderer/CCPass.cpp
    renderer/CCQuadCommand.cpp
    renderer/CCRenderCommand.cpp
    renderer/CCRenderState.cpp
    renderer/CCRenderer.cpp
    renderer/CCTechnique.cpp
    renderer/CCTexture2D.cpp
    renderer/CCTextureAtlas.cpp
    renderer/CCTextureCache.cpp
    renderer/CCTextureCube.cpp
    renderer/CCTextureUtils.cpp
    renderer/CCTrianglesBatcher.cpp
    renderer/CCTrianglesCommand.cpp
    renderer/ccShaders.cpp

    renderer/backend/Buffer.cpp
    renderer/backend/CommandBuffer.cpp
    renderer/backend/DepthStencilState.cpp
    renderer/backend/Device.cpp
    renderer/backend/Texture.cpp
    renderer/backend/Types.cpp
    renderer/backend/VertexLayout.cpp
    renderer/backend/ProgramCache.cpp
    renderer/backend/Program.cpp
    renderer/backend/ProgramState.cpp
    renderer/backend/RenderPassDescriptor.cpp
    renderer/backend/stream/FramePacket.cpp
    renderer/backend/thread/FrameScheduler.cpp
    renderer/backend/thread/PerformanceHint.cpp
    renderer/backend/executor/CommandRules.cpp
    renderer/backend/executor/PassPlanner.cpp
    renderer/backend/executor/RenderExecutor.cpp
    )

if(ANDROID OR WINDOWS OR LINUX) 

list(APPEND COCOS_RENDERER_HEADER
    renderer/backend/opengl/GLExecutor.h
    renderer/backend/opengl/NativeRenderContextGL.h
    renderer/backend/opengl/UtilsGL.h
)

list(APPEND COCOS_RENDERER_SRC
    renderer/backend/opengl/GLExecutor.cpp
    renderer/backend/opengl/UtilsGL.cpp
)

if(CC_ENABLE_VULKAN)

cocos_build_engine_shaders(COCOS_VULKAN_GENERATED_SRC COCOS_VULKAN_GENERATED_FOLDER)

list(APPEND COCOS_RENDERER_HEADER
    renderer/backend/executor/SamplerRules.h
    renderer/backend/shader/ShaderLibrary.h
    renderer/backend/shader/ShaderPackage.h
    renderer/backend/vulkan/RangeAllocator.h
    renderer/backend/vulkan/VKContext.h
    renderer/backend/vulkan/VKConversions.h
    renderer/backend/vulkan/VKDescriptors.h
    renderer/backend/vulkan/VKExecutor.h
    renderer/backend/vulkan/VKFrames.h
    renderer/backend/vulkan/VKLoader.h
    renderer/backend/vulkan/VKMemory.h
    renderer/backend/vulkan/VKPipelines.h
    renderer/backend/vulkan/VKSwapchain.h
)

list(APPEND COCOS_RENDERER_SRC
    ${COCOS_VULKAN_GENERATED_SRC}
    renderer/backend/shader/ShaderLibrary.cpp
    renderer/backend/shader/ShaderPackage.cpp
    renderer/backend/vulkan/RangeAllocator.cpp
    renderer/backend/vulkan/VKContext.cpp
    renderer/backend/vulkan/VKConversions.cpp
    renderer/backend/vulkan/VKDescriptors.cpp
    renderer/backend/vulkan/VKExecutor.cpp
    renderer/backend/vulkan/VKExecutorFactory.cpp
    renderer/backend/vulkan/VKFrames.cpp
    renderer/backend/vulkan/VKLoader.cpp
    renderer/backend/vulkan/VKMemory.cpp
    renderer/backend/vulkan/VKPipelines.cpp
    renderer/backend/vulkan/VKSwapchain.cpp
)

endif()

else()

list(APPEND COCOS_RENDERER_HEADER
    renderer/backend/metal/MTLExecutor.h
    renderer/backend/metal/MetalWindow.h
    renderer/backend/metal/NativeRenderContextMTL.h
)

list(APPEND COCOS_RENDERER_SRC
    renderer/backend/metal/MTLExecutor.mm
    renderer/backend/metal/MetalWindow.mm
)

endif()