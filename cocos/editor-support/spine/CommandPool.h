#ifndef SPINE_COMMANDPOOL_H_
#define SPINE_COMMANDPOOL_H_

#include <algorithm>
#include <cstddef>
#include <memory>
#include <vector>

namespace spine {

	/// Things that are used again every frame but can only be recycled in the next one. The engine reads the draw commands near the end of the frame,
	/// so what they point to has to stay until then.
	/// All instances are registered in one place and released together after the last spine node has left the scene. Only used on the main thread.
	class FrameResource {
	public:
		FrameResource(const FrameResource &) = delete;
		FrameResource &operator=(const FrameResource &) = delete;

		/// All instances let go of memory, textures and GPU memory that is not in use. Those that submitted commands in this frame are left alone.
		static void releaseAllIdle();
		/// The engine is shut down or restarted. All instances let go of everything, including shaders. They can still be used afterwards.
		static void resetAll();
		/// Called after the graphics context was created again. The engine restores its own objects, but what was requested from OpenGL directly has
		/// to be created again.
		static void handleContextRecreated();

	protected:
		FrameResource();
		virtual ~FrameResource();

		/// Returns true for the first call after the frame number changed. It relies on the frame number of the engine instead of the event at the end
		/// of drawing:
		/// restarting the Director removes all listeners, and nothing would be recycled any more.
		bool isNewFrame();
		virtual void releaseIdle() = 0;
		virtual void onEngineReset() { releaseIdle(); }
		virtual void onContextRecreated() {}

	private:
		static unsigned int getCurrentFrame();

		unsigned int _frame = 0;
		bool _isUsed = false;
	};

	/// Draw commands that are used again every frame. Command needs releaseResources(), which lets go of its textures and GPU buffers.
	///
	/// A command keeps the texture it has drawn last. Commands that were not used for a whole frame let go of it, those not used for long are deleted.
	/// Otherwise the textures of a scene would stay in GPU memory after it was left, until the commands are used again.
	template<class Command>
	class CommandPool {
	public:
		/// Called once when the frame changes.
		void recycle() {
			for (size_t i = _used; i < _usedBefore; i++) _commands[i]->releaseResources();
			_usedBefore = _used;
			_peak = std::max(_peak, _used);
			_used = 0;
			if (++_framesInPeriod < FRAMES_PER_PERIOD) return;
			if (_commands.size() > _peak) _commands.resize(_peak);
			_framesInPeriod = 0;
			_peak = 0;
		}

		/// Takes the next command and creates one with create if there are not enough. Its address does not change before recycle.
		template<class Create>
		Command &next(const Create &create) {
			if (_used == _commands.size()) _commands.emplace_back(create());
			return *_commands[_used++];
		}

		/// Gives back the one that was taken last.
		void undoNext() { _used--; }

		size_t getUsedCount() const { return _used; }
		size_t getSize() const { return _commands.size(); }
		Command &operator[](size_t index) { return *_commands[index]; }

		void clear() {
			_commands.clear();
			_used = _usedBefore = _peak = 0;
			_framesInPeriod = 0;
		}

	private:
		// About two seconds. With less, commands would be deleted and created all the time when the number varies, and copying a program state is
		// slow.
		static const int FRAMES_PER_PERIOD = 120;

		std::vector<std::unique_ptr<Command>> _commands;
		size_t _used = 0, _usedBefore = 0, _peak = 0;
		int _framesInPeriod = 0;
	};
}

#endif
