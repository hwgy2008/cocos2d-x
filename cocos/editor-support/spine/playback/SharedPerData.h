#ifndef SPINE_PLAYBACK_SHAREDPERDATA_H_
#define SPINE_PLAYBACK_SHAREDPERDATA_H_

#include <memory>
#include <unordered_map>

namespace spine {
	class SkeletonData;

	namespace playback {

		/// Something that is computed from skeleton data and shared by the nodes that use it. Only used on the main thread.
		///
		/// It is registered by the address of the skeleton data. So nodes have to let go of it before the data may be released, or the old one would
		/// be found when the address is used again.
		template<class T>
		class SharedPerData {
		public:
			/// The same skeleton data gives the same instance, which is destroyed when the last user releases it.
			static std::shared_ptr<T> acquire(const SkeletonData *data) {
				std::weak_ptr<T> &shared = getRegistry()[data];
				std::shared_ptr<T> instance = shared.lock();
				if (!instance) {
					instance = std::shared_ptr<T>(new T(), [data](T *released) {
						getRegistry().erase(data);
						delete released;
					});
					shared = instance;
				}
				return instance;
			}

			/// Returns null if nobody uses one.
			static std::shared_ptr<T> find(const SkeletonData *data) {
				const auto found = getRegistry().find(data);
				return found == getRegistry().end() ? nullptr : found->second.lock();
			}

		private:
			typedef std::unordered_map<const SkeletonData *, std::weak_ptr<T>> Registry;

			// Never destroyed: static nodes may be destructed when the program exits and still need this table then.
			static Registry &getRegistry() {
				static Registry *registry = new Registry();
				return *registry;
			}
		};
	}
}

#endif
