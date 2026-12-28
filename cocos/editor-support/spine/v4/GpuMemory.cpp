#include <spine/v4/GpuMemory.h>

#include "renderer/backend/Device.h"
#include "renderer/backend/ProgramState.h"

USING_NS_CC;

namespace spine {

	size_t GpuMemory::usedBytes = 0;

	bool canCompileShaders() {
#ifdef CC_USE_VULKAN
		return Renderer::getActiveRenderBackend() != RenderBackend::VULKAN;
#else
		return true;
#endif
	}

	StaticBuffer::StaticBuffer(backend::BufferType type, const void *content, size_t size) : _buffer(backend::Device::getInstance()->newBuffer(size, type, backend::BufferUsage::STATIC)), _size(size) {
		// By default the engine keeps a copy in memory to restore it with a new graphics context. Whoever uses this creates it again in that case, so
		// the copy is not needed.
		_buffer->usingDefaultStoredData(false);
		_buffer->updateData(const_cast<void *>(content), size);
		GpuMemory::usedBytes += _size;
	}

	StaticBuffer::~StaticBuffer() {
		_buffer->release();
		GpuMemory::usedBytes -= _size;
	}

	DataTexture::DataTexture(const std::vector<unsigned char> &content, int width, int height) : _texture(new Texture2D()), _height(height), _size(content.size()) {
		_texture->initWithData(content.data(), content.size(), backend::PixelFormat::RGBA8888, width, height, Size(static_cast<float>(width), static_cast<float>(height)));
		_texture->setAliasTexParameters();
		GpuMemory::usedBytes += _size;
	}

	DataTexture::~DataTexture() {
		_texture->release();
		GpuMemory::usedBytes -= _size;
	}
}

