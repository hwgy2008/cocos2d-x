#ifndef SPINE_PLAYBACK_ANIMATIONCACHE_H_
#define SPINE_PLAYBACK_ANIMATIONCACHE_H_

#include <spine/playback/AnimationSampler.h>
#include <spine/playback/CachedAnimation.h>

#include <map>
#include <memory>
#include <vector>

namespace spine {
	class Animation;
	class Skeleton;
	class SkeletonData;
	class Skin;

	namespace playback {

		/// All cached animations by skeleton data, skin and animation, within a memory budget. Only used on the main thread while no task runs.
		///
		/// The cache contains pointers into the skeleton data. So the data has to be registered first, and its caches are released when it is
		/// unregistered.
		class AnimationCache {
		public:
			enum class State {
				/// Being sampled
				Filling,
				Ready,
				/// The animation contains clipping
				HasClipping,
				/// Positions cannot be computed at some times
				Undefined,
				/// The picture also depends on what was played before
				DependsOnHistory,
				/// Does not fit into the memory budget now, tried again after others were released
				OverBudget,
				/// This one is so large that it is not worth evicting many others for it. Tried again after the budget was changed
				TooLarge
			};

			struct Entry {
				State state = State::Filling;
				/// The old one can still be used while it is sampled again.
				std::shared_ptr<const CachedAnimation> animation;
				/// If this is null while state is Filling, it was not drawn often enough yet and sampling has not started.
				std::unique_ptr<AnimationSampler> sampler;
				/// How often it was drawn without a cache. Several nodes that draw it at the same time are counted separately.
				unsigned int drawCount = 0;
				float targetError = 0;
				unsigned int lastUsedFrame = 0;
			};

			static AnimationCache &getInstance();

			/// In bytes. If it gets smaller, the ones that were not used for the longest time are released first.
			void setBudget(size_t bytes);
			size_t getBudget() const { return _budget; }
			/// How many bytes one animation can take at most.
			size_t getAnimationLimit() const { return _budget / 4; }
			/// Sampling starts after an animation was drawn "duration in seconds x count" times. The default of 600 is about ten full runs, 0 starts
			/// with the first time.
			///
			/// Sampling an animation costs about as much as playing it ten times. So for those that are played less, sampling costs more than it
			/// saves.
			/// If it waits for ten runs, the worst case is only about twice the work of not using the cache, and no memory is taken for them. Evicted
			/// ones are counted from the beginning, so a small budget does not make it sample again and again.
			void setDrawsPerSecond(float count) { _drawsPerSecond = count; }
			size_t getUsedBytes() const { return _usedBytes; }
			int getReadyCount() const;
			/// How many bytes are taken by what is being sampled
			size_t getSamplingBytes() const;

			/// Registers or unregisters one use. When none is left, all caches of the skeleton data are released.
			void retainData(SkeletonData *data);
			void releaseData(SkeletonData *data);
			/// The content of the skeleton data was changed, so nothing that was sampled before can be used.
			void invalidateData(SkeletonData *data);
			/// Releases all caches that are not in use.
			void purge();

			/// Gets an animation. If there is none, sampling starts once it was drawn often enough. If targetError is less than the error of the
			/// existing result, it is sampled again with more detail.
			/// data must be registered. The returned reference is valid until the next call of a method that is not const.
			/// isNewDraw: the first request of this node in this frame, which counts as drawn once.
			const Entry &request(SkeletonData *data, Skin *skin, Animation *animation, float targetError, unsigned int frame, bool isNewDraw = true);
			/// Puts in a finished result, for example from a baked file. Returns false if it is too large or does not fit.
			bool insert(SkeletonData *data, Skin *skin, Animation *animation, const std::shared_ptr<const CachedAnimation> &cached, unsigned int frame);
			/// Samples a whole animation at once. Returns null if it contains clipping.
			static std::shared_ptr<const CachedAnimation> sampleNow(SkeletonData &data, Skin *skin, Animation &animation, float maxError);

			/// The animations that wait for being sampled, at most maxCount, in the order of the requests.
			void getPendingSamplers(int maxCount, std::vector<AnimationSampler *> &samplers);
			/// Called after sampling tasks have run: makes the finished ones available and releases those that were not used for the longest time if
			/// the budget is exceeded.
			void collectFinished(unsigned int frame);

			/// Whether the pose of the skeleton is decided by the time of this animation alone, without other changes or anything left from what was
			/// played before. Only then the cache can replace it.
			bool isPosedBy(Skeleton &skeleton, SkeletonData *data, Animation *animation, float time);

		private:
			typedef std::pair<Skin *, Animation *> Key;
			struct Group {
				int users = 0;
				std::map<Key, Entry> entries;
				/// Used again for other skins, so there is at most one for every skeleton data.
				/// A skeleton to compare poses with, created when it is needed
				std::unique_ptr<Skeleton> reference;
			};

			AnimationCache() {}
			/// Releases those that were not used for the longest time until another bytes fit into the budget. Returns false if that is not possible.
			/// keep and those used in frame are not released. If frame is null, the time of the last use is ignored.
			bool makeRoom(size_t bytes, const unsigned int *frame, const Entry *keep);
			/// The memory has changed, so what did not fit before is sampled again with the next request.
			void retryOverBudget();
			/// Releases the content and starts counting from the beginning.
			void evict(Entry &entry);
			void erase(Entry &entry);
			/// Takes the sampler and removes it from the waiting list.
			std::unique_ptr<AnimationSampler> takeSampler(Entry &entry);

			std::map<SkeletonData *, Group> _groups;
			/// Those that wait for being sampled, in the order of the requests. An entry is in here exactly if it has a sampler. Entries do not move
			/// in the map, so pointers can be stored.
			std::vector<Entry *> _pending;
			// An animation of the official examples takes about 10 KB to 1 MB, so this budget holds some dozens of them.
			size_t _budget = 32 * 1024 * 1024;
			size_t _usedBytes = 0;
			float _drawsPerSecond = 600;
		};
	}
}

#endif
