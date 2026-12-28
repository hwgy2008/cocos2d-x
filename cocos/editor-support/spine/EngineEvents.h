#ifndef SPINE_ENGINEEVENTS_H_
#define SPINE_ENGINEEVENTS_H_

namespace spine {

	/// The engine events after which something that is kept here is not valid any more. All of them are listened to here. Only used on the main
	/// thread.
	///
	/// The graphics context was created again, for example when Android comes back from the background: shaders, buffers and textures from before are
	/// gone.
	/// The Director ends or restarts: the graphics context may be destroyed with it, so GPU memory and preloaded skeleton data have to be released
	/// before.
	class EngineEvents {
	public:
		/// Starts to listen. Called before the first use in every frame and when skeleton data is loaded. Costs almost nothing if it listens already.
		/// Restarting the Director removes all listeners, and so may the game, so this has to be checked again and again.
		static void watch();

		/// Increases whenever the graphics context may have been replaced. GPU objects that were created with another value must not be used any more.
		static int getContextGeneration();

	private:
		static void handleContextRecreated();
		static void handleReset();
	};
}

#endif
