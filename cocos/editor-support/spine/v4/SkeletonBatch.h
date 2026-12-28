/******************************************************************************
 * Spine Runtimes License Agreement
 * Last updated April 5, 2025. Replaces all prior versions.
 *
 * Copyright (c) 2013-2025, Esoteric Software LLC
 *
 * Integration of the Spine Runtimes into software or otherwise creating
 * derivative works of the Spine Runtimes is permitted under the terms and
 * conditions of Section 2 of the Spine Editor License Agreement:
 * http://esotericsoftware.com/spine-editor-license
 *
 * Otherwise, it is permitted to integrate the Spine Runtimes into software
 * or otherwise create derivative works of the Spine Runtimes (collectively,
 * "Products"), provided that each user of the Products must obtain their own
 * Spine Editor license and redistribution of the Products in any form must
 * include this license and copyright notice.
 *
 * THE SPINE RUNTIMES ARE PROVIDED BY ESOTERIC SOFTWARE LLC "AS IS" AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL ESOTERIC SOFTWARE LLC BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES,
 * BUSINESS INTERRUPTION, OR LOSS OF USE, DATA, OR PROFITS) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THE SPINE RUNTIMES, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *****************************************************************************/

#ifndef SPINE_SKELETONBATCH_H_
#define SPINE_SKELETONBATCH_H_

#include "cocos2d.h"

#include "renderer/backend/ProgramState.h"
#include <spine/SpineInternals.h>
#include <spine/CommandPool.h>
#include <spine/spine.h>
#include <vector>

namespace spine {

	class SkeletonBatch : public FrameResource {
	public:
		static SkeletonBatch *getInstance();

		static void destroyInstance();

		void update(float delta);

		cocos2d::V3F_C4B_T2F *allocateVertices(uint32_t numVertices);
		void deallocateVertices(uint32_t numVertices);
		unsigned short *allocateIndices(uint32_t numIndices);
		void deallocateIndices(uint32_t numVertices);
		cocos2d::TrianglesCommand *addCommand(cocos2d::Renderer *renderer, float globalOrder, cocos2d::Texture2D *texture, cocos2d::backend::ProgramState *programState, cocos2d::BlendFunc blendType, const cocos2d::TrianglesCommand::Triangles &triangles, const cocos2d::Mat4 &mv, uint32_t flags);

		void updateProgramStateLayout(cocos2d::backend::ProgramState *programState);

		/// How many commands were used in this frame
		size_t getUsedCommandCount() const { return _commands.getUsedCount(); }

	protected:
		class Command : public cocos2d::TrianglesCommand {
		public:
			~Command();
			void releaseResources();
		};

		SkeletonBatch();
		virtual ~SkeletonBatch();

		void reset();

		/// Recycles the commands, vertices and indices of the last frame when the frame number changes.
		void beginFrame();
		void releaseIdle() override;

		Command *nextFreeCommand();

		// the default program state for batch draw
		cocos2d::backend::ProgramState *_programState = nullptr;

		// pool of commands
		CommandPool<Command> _commands;

		// pool of vertices
		std::vector<cocos2d::V3F_C4B_T2F> _vertices;
		uint32_t _numVertices;

		// pool of indices
		Vector<unsigned short> _indices;
	};

}// namespace spine

#endif// SPINE_SKELETONBATCH_H_
