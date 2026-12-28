#ifndef SPINE_INSTANCEDBATCH_H_
#define SPINE_INSTANCEDBATCH_H_

#include "cocos2d.h"

#include <spine/CommandPool.h>
#include <spine/playback/CachedAnimation.h>
#include <spine/playback/DrawListBuilder.h>

#include <memory>
#include <vector>

namespace spine {

	/// Instancing on the GPU: merges adjacent nodes that play the same cached animation into one draw call. Only used on the main thread.
	///
	/// Does not need instanced drawing of the engine: the vertices of the skeleton are in GPU memory several times, each with an index.
	/// The shader uses the index to get the transform, the color and the time of the instance. Then it reads the positions of two times from a texture
	/// and interpolates them.
	///
	/// Merging must not change the draw order. The command is submitted with the first node. Later ones are only added to it if they certainly come
	/// right after the last one
	/// with no other draw in between.
	class InstancedBatch : public FrameResource {
	public:
		static InstancedBatch *getInstance();

		/// Whether the device supports textures in the vertex shader.
		bool isSupported() const { return _isSupported; }

		/// The texture and all meshes of this animation do not take more than limit bytes of GPU memory. If they do, existing ones are released.
		bool fits(const playback::CachedAnimation &cached, size_t limit) const;

		/// Called whenever a node with instancing is visited, even if it is not visible. parentTransform is the argument of visit.
		void beginVisit(cocos2d::Node &node, const cocos2d::Mat4 &parentTransform);
		/// Draws the node that is being visited. It is added to the last command if it comes right after the last node, otherwise a new command is
		/// submitted.
		/// If canMerge is false, it is not merged with its neighbors. Returns false and submits nothing if the texture does not fit.
		bool add(cocos2d::Renderer *renderer, cocos2d::Node &node, bool canMerge, const playback::CachedAnimation &cached, const playback::CachedAnimation::Moment &moment, const playback::DrawInput &input, cocos2d::Texture2D *texture, const cocos2d::BlendFunc &blend, const cocos2d::Mat4 &transform, uint32_t flags);
		/// The node that is being visited has submitted another command, so later ones must not be added to earlier commands.
		void close() { _open = Open(); }

	private:
		class Command;
		struct FrameTexture;
		struct Mesh;

		/// The command to which more nodes can be added, and the conditions for that
		struct Open {
			Command *command = nullptr;
			const playback::CachedAnimation *cached = nullptr;
			int partList = 0;
			cocos2d::Texture2D *texture = nullptr;
			cocos2d::BlendFunc blend;
			float globalOrder = 0;
		};

		/// The node that was visited last
		struct Position {
			cocos2d::Node *node = nullptr;
			cocos2d::Node *parent = nullptr;
			ssize_t index = -1;
			const cocos2d::Camera *camera = nullptr;
		};

		InstancedBatch();
		~InstancedBatch() override;

		void releaseIdle() override;
		void onEngineReset() override;
		/// The position of node in its parent. Searches from from on and then from the beginning.
		static ssize_t findIndex(const cocos2d::Vector<cocos2d::Node *> &children, const cocos2d::Node *node, ssize_t from);
		Command &nextCommand();
		std::shared_ptr<FrameTexture> getFrameTexture(const playback::CachedAnimation &cached);
		std::shared_ptr<Mesh> getMesh(const playback::CachedAnimation::PartList &parts);

		bool _isSupported;
		Open _open;
		Position _position;
		CommandPool<Command> _commands;
		cocos2d::backend::ProgramState *_prototype = nullptr;
		std::vector<std::weak_ptr<Mesh>> _meshes;
	};
}

#endif
