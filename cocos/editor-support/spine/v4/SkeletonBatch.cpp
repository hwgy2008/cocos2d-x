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

#include <spine/spine-cocos2dx.h>

#include <algorithm>
#include <spine/Extension.h>

USING_NS_CC;
using std::max;

#include "renderer/backend/Device.h"
#include "renderer/ccShaders.h"
#include "renderer/backend/Types.h"

namespace spine {

	static SkeletonBatch *instance = nullptr;

	SkeletonBatch *SkeletonBatch::getInstance() {
		if (!instance) instance = new SkeletonBatch();
		return instance;
	}

	void SkeletonBatch::destroyInstance() {
		if (instance) {
			delete instance;
			instance = nullptr;
		}
	}

	SkeletonBatch::SkeletonBatch() {
		// Kept even when the engine restarts. The reference here makes sure that the built-in program stays valid.
		auto program = backend::Program::getBuiltinProgram(backend::ProgramType::POSITION_TEXTURE_COLOR);
		_programState = new backend::ProgramState(program);// new default program state
		updateProgramStateLayout(_programState);
		reset();
	}

	SkeletonBatch::~SkeletonBatch() {
		CC_SAFE_RELEASE(_programState);
	}

	void SkeletonBatch::updateProgramStateLayout(cocos2d::backend::ProgramState *programState) {
		auto vertexLayout = programState->getVertexLayout();

		auto locPosition = programState->getAttributeLocation(backend::ATTRIBUTE_NAME_POSITION);
		auto locTexcoord = programState->getAttributeLocation(backend::ATTRIBUTE_NAME_TEXCOORD);
		auto locColor = programState->getAttributeLocation(backend::ATTRIBUTE_NAME_COLOR);
		vertexLayout->setAttribute(backend::ATTRIBUTE_NAME_POSITION, locPosition, backend::VertexFormat::FLOAT3, offsetof(V3F_C4B_T2F, vertices), false);
		vertexLayout->setAttribute(backend::ATTRIBUTE_NAME_COLOR, locColor, backend::VertexFormat::UBYTE4, offsetof(V3F_C4B_T2F, colors), true);
		vertexLayout->setAttribute(backend::ATTRIBUTE_NAME_TEXCOORD, locTexcoord, backend::VertexFormat::FLOAT2, offsetof(V3F_C4B_T2F, texCoords), false);
		vertexLayout->setLayout(sizeof(_vertices[0]));
	}

	void SkeletonBatch::update(float delta) {
		reset();
	}

	cocos2d::V3F_C4B_T2F *SkeletonBatch::allocateVertices(uint32_t numVertices) {
		beginFrame();
		if (_vertices.size() - _numVertices < numVertices) {
			cocos2d::V3F_C4B_T2F *oldData = _vertices.data();
			const size_t oldSize = _vertices.size();
			_vertices.resize((_vertices.size() + numVertices) * 2 + 1);
			cocos2d::V3F_C4B_T2F *newData = _vertices.data();
			for (size_t i = 0; i < _commands.getUsedCount(); i++) {
				TrianglesCommand *command = &_commands[i];
				cocos2d::TrianglesCommand::Triangles &triangles = (cocos2d::TrianglesCommand::Triangles &) command->getTriangles();
				// The vertices of a command may also be somewhere else, those must not be changed.
				if (triangles.verts >= oldData && triangles.verts < oldData + oldSize) triangles.verts = newData + (triangles.verts - oldData);
			}
		}

		cocos2d::V3F_C4B_T2F *vertices = _vertices.data() + _numVertices;
		_numVertices += numVertices;
		return vertices;
	}

	void SkeletonBatch::deallocateVertices(uint32_t numVertices) {
		_numVertices -= numVertices;
	}

	unsigned short *SkeletonBatch::allocateIndices(uint32_t numIndices) {
		beginFrame();
		if (_indices.getCapacity() - _indices.size() < numIndices) {
			unsigned short *oldData = _indices.buffer();
			int oldSize = (int)_indices.size();
			_indices.ensureCapacity(_indices.size() + numIndices);
			unsigned short *newData = _indices.buffer();
			for (size_t i = 0; i < _commands.getUsedCount(); i++) {
				TrianglesCommand *command = &_commands[i];
				cocos2d::TrianglesCommand::Triangles &triangles = (cocos2d::TrianglesCommand::Triangles &) command->getTriangles();
				if (triangles.indices >= oldData && triangles.indices < oldData + oldSize) {
					triangles.indices = newData + (triangles.indices - oldData);
				}
			}
		}

		unsigned short *indices = _indices.buffer() + _indices.size();
		_indices.setSize(_indices.size() + numIndices, 0);
		return indices;
	}

	void SkeletonBatch::deallocateIndices(uint32_t numIndices) {
		_indices.setSize(_indices.size() - numIndices, 0);
	}

	cocos2d::TrianglesCommand *SkeletonBatch::addCommand(cocos2d::Renderer *renderer, float globalOrder, cocos2d::Texture2D *texture, backend::ProgramState *programState, cocos2d::BlendFunc blendType, const cocos2d::TrianglesCommand::Triangles &triangles, const cocos2d::Mat4 &mv, uint32_t flags) {
		TrianglesCommand *command = nextFreeCommand();
		const cocos2d::Mat4 &projectionMat = Director::getInstance()->getMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);

		if (programState == nullptr)
			programState = _programState;

		CCASSERT(programState, "programState should not be null");

		// A program state of the node is copied every time: the game may change its constants at any time, and nodes can use the same program with
		// different constants.
		// The default program state never changes, so it is only copied again after the command has used another program.
		auto &pipelinePS = command->getPipelineDescriptor().programState;
		const bool isCustom = programState != _programState;
		if (pipelinePS == nullptr || isCustom || pipelinePS->getProgram() != programState->getProgram()) {
			CC_SAFE_RELEASE(pipelinePS);
			pipelinePS = programState->clone();
			if (isCustom) {
				pipelinePS->shareVertexLayout(nullptr);// the copy still has the one of the node, whose vertices may be different
				updateProgramStateLayout(pipelinePS);
			}
		}

		// A constant of the same name is at another place in every program, so the program of the command is asked.
		pipelinePS->setUniform(pipelinePS->getUniformLocation(backend::Uniform::MVP_MATRIX), projectionMat.m, sizeof(projectionMat.m));
		pipelinePS->setTexture(pipelinePS->getUniformLocation(backend::Uniform::TEXTURE), 0, texture->getBackendTexture());

		command->init(globalOrder, texture, blendType, triangles, mv, flags);
		renderer->addCommand(command);
		return command;
	}

	void SkeletonBatch::beginFrame() {
		if (isNewFrame()) reset();
	}

	void SkeletonBatch::releaseIdle() {
		_commands.clear();
		_numVertices = 0;
		_vertices = std::vector<V3F_C4B_T2F>();
		_indices.clear();
	}

	void SkeletonBatch::reset() {
		_commands.recycle();
		_numVertices = 0;
		_indices.setSize(0, 0);
	}

	SkeletonBatch::Command *SkeletonBatch::nextFreeCommand() {
		beginFrame();
		return &_commands.next([] { return new Command(); });
	}

	SkeletonBatch::Command::~Command() {
		CC_SAFE_RELEASE(_pipelineDescriptor.programState);
	}

	void SkeletonBatch::Command::releaseResources() {
		backend::ProgramState *state = _pipelineDescriptor.programState;
		if (state) state->setTexture(state->getUniformLocation(backend::Uniform::TEXTURE), 0, nullptr);
	}
}// namespace spine

