#ifndef SPINE_GPUMEMORY_H_
#define SPINE_GPUMEMORY_H_

#include "cocos2d.h"

#include "renderer/backend/Buffer.h"

#include <cstddef>
#include <vector>

namespace spine {

	/// How many bytes the GPU data that is created here takes. Only used on the main thread.
	class GpuMemory {
	public:
		static size_t getUsedBytes() { return usedBytes; }

	private:
		friend class StaticBuffer;
		friend class DataTexture;
		static size_t usedBytes;
	};

	/// Whether shaders can be compiled at run time with the graphics API that is used now.
	///
	/// Vulkan cannot do that, it only accepts shaders that were built with the game. For others the engine reports an error and skips the draw. It
	/// does not support what skinning and instancing need either.
	/// So two colors use the shader of the engine then, and skinning and instancing fall back to other modes.
	/// This is known after the window was created and does not change.
	bool canCompileShaders();

	/// A vertex or index buffer whose content does not change
	class StaticBuffer {
	public:
		template<class T>
		StaticBuffer(cocos2d::backend::BufferType type, const std::vector<T> &content) : StaticBuffer(type, content.data(), content.size() * sizeof(T)) {}
		StaticBuffer(const StaticBuffer &) = delete;
		~StaticBuffer();

		cocos2d::backend::Buffer *get() const { return _buffer; }

	private:
		StaticBuffer(cocos2d::backend::BufferType type, const void *content, size_t size);

		cocos2d::backend::Buffer *_buffer;
		size_t _size;
	};

	/// An RGBA8888 texture from which shaders read data, without filtering
	class DataTexture {
	public:
		DataTexture(const std::vector<unsigned char> &content, int width, int height);
		DataTexture(const DataTexture &) = delete;
		~DataTexture();

		cocos2d::backend::TextureBackend *get() const { return _texture->getBackendTexture(); }
		int getHeight() const { return _height; }

	private:
		cocos2d::Texture2D *_texture;
		int _height;
		size_t _size;
	};
}

#endif
