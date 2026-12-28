#include <spine/playback/AnimationCache.h>
#include <spine/playback/SkeletonPose.h>

#include <spine/Animation.h>
#include <spine/Skeleton.h>
#include <spine/SkeletonData.h>
#include <spine/Slot.h>

#include <algorithm>
#include <limits>

namespace spine {
	namespace playback {

		namespace {
			// Sampling is stricter, to leave room for rounding the coordinates and for times that were not measured.
			const float SAMPLING_RATIO = 0.6f;
			// An existing result is good enough as long as the allowed error is not reduced below the original one divided by this.
			const float RESAMPLING_RATIO = 0.8f;
			// While sampling, every time is stored separately and equal ones are only merged at the end. So it may exceed the budget for a while.
			// Whether it fits is decided by the merged size.
			const size_t SAMPLING_SLACK = 1024 * 1024;
		}

		AnimationCache &AnimationCache::getInstance() {
			// Never destroyed: static nodes may be destructed when the program exits and still have to unregister their skeleton data then.
			static AnimationCache *instance = new AnimationCache();
			return *instance;
		}

		void AnimationCache::setBudget(size_t bytes) {
			_budget = bytes;
			for (auto &group : _groups)
				for (auto &item : group.second.entries) {
					Entry &entry = item.second;
					if (entry.state == State::TooLarge) entry.state = State::Filling;
					if (!entry.animation || entry.animation->getSize() <= getAnimationLimit()) continue;
					evict(entry);
					entry.state = State::TooLarge;
				}
			retryOverBudget();
			makeRoom(0, nullptr, nullptr);
		}

		void AnimationCache::retryOverBudget() {
			for (auto &group : _groups)
				for (auto &entry : group.second.entries)
					if (entry.second.state == State::OverBudget) entry.second.state = State::Filling;
		}

		int AnimationCache::getReadyCount() const {
			int count = 0;
			for (const auto &group : _groups)
				for (const auto &entry : group.second.entries) count += entry.second.animation != nullptr;
			return count;
		}

		void AnimationCache::retainData(SkeletonData *data) {
			_groups[data].users++;
		}

		void AnimationCache::releaseData(SkeletonData *data) {
			const auto group = _groups.find(data);
			if (group == _groups.end() || --group->second.users > 0) return;
			for (auto &entry : group->second.entries) erase(entry.second);
			_groups.erase(group);
			retryOverBudget();
		}

		void AnimationCache::invalidateData(SkeletonData *data) {
			const auto group = _groups.find(data);
			if (group == _groups.end()) return;
			for (auto &entry : group->second.entries) erase(entry.second);
			group->second.entries.clear();
			group->second.reference.reset();
		}

		void AnimationCache::purge() {
			for (auto &group : _groups) {
				group.second.reference.reset();
				for (auto &entry : group.second.entries)
					// Nodes that use it hold a reference too.
					if (entry.second.animation && entry.second.animation.use_count() == 1) erase(entry.second);
			}
		}

		std::unique_ptr<AnimationSampler> AnimationCache::takeSampler(Entry &entry) {
			if (entry.sampler) _pending.erase(std::find(_pending.begin(), _pending.end(), &entry));
			return std::move(entry.sampler);
		}

		void AnimationCache::evict(Entry &entry) {
			if (entry.animation) _usedBytes -= entry.animation->getSize();
			entry.animation.reset();
			entry.drawCount = 0;
		}

		void AnimationCache::erase(Entry &entry) {
			evict(entry);
			takeSampler(entry);
			entry.state = State::Filling;
		}

		const AnimationCache::Entry &AnimationCache::request(SkeletonData *data, Skin *skin, Animation *animation, float targetError, unsigned int frame, bool isNewDraw) {
			Entry &entry = _groups[data].entries[Key(skin, animation)];
			entry.lastUsedFrame = frame;
			if (entry.sampler || entry.state == State::HasClipping || entry.state == State::Undefined || entry.state == State::DependsOnHistory || entry.state == State::OverBudget || entry.state == State::TooLarge) return entry;
			// Not done again if the requirement is only a little higher. Otherwise a node that is slowly enlarged would sample again in every frame.
			if (entry.animation && (entry.animation->maxError <= targetError || targetError > entry.targetError * RESAMPLING_RATIO)) return entry;
			if (!entry.animation && entry.drawCount < animation->getDuration() * _drawsPerSecond) {
				entry.drawCount += isNewDraw;
				return entry;
			}
			entry.targetError = targetError;
			std::unique_ptr<AnimationSampler> sampler(new AnimationSampler(*data, skin, *animation, targetError * SAMPLING_RATIO, getAnimationLimit() + SAMPLING_SLACK));
			// Creating and registering may throw when memory runs short. So it is handed to the entry last, which keeps the entry and the waiting list
			// consistent.
			_pending.push_back(&entry);
			entry.sampler = std::move(sampler);
			return entry;
		}

		bool AnimationCache::insert(SkeletonData *data, Skin *skin, Animation *animation, const std::shared_ptr<const CachedAnimation> &cached, unsigned int frame) {
			Entry &entry = _groups[data].entries[Key(skin, animation)];
			erase(entry);
			if (cached->getSize() > getAnimationLimit()) {
				entry.state = State::TooLarge;
				return false;
			}
			if (!makeRoom(cached->getSize(), &frame, &entry)) {
				entry.state = State::OverBudget;
				return false;
			}
			_usedBytes += cached->getSize();
			// Samples again at once if the node was enlarged so far that the existing result is not exact enough.
			entry.targetError = cached->maxError / RESAMPLING_RATIO;
			entry.animation = cached;
			entry.state = State::Ready;
			entry.lastUsedFrame = frame;
			return true;
		}

		std::shared_ptr<const CachedAnimation> AnimationCache::sampleNow(SkeletonData &data, Skin *skin, Animation &animation, float maxError) {
			AnimationSampler sampler(data, skin, animation, maxError * SAMPLING_RATIO, std::numeric_limits<size_t>::max());
			DrawListBuilder builder;
			while (true) {
				const AnimationSampler::State state = sampler.run(builder, 1000);
				if (state == AnimationSampler::State::Finished) return sampler.takeResult();
				else if (state != AnimationSampler::State::Running) return nullptr;
			}
		}

		void AnimationCache::getPendingSamplers(int maxCount, std::vector<AnimationSampler *> &samplers) {
			samplers.clear();
			// Every animation takes memory while it is sampled, so not too many can be in progress. The first ones are finished first, those that have
			// not started take no memory.
			size_t bytes = 0;
			for (const Entry *entry : _pending) {
				if (static_cast<int>(samplers.size()) >= maxCount || (!samplers.empty() && bytes > _budget / 4)) return;
				AnimationSampler *sampler = entry->sampler.get();
				samplers.push_back(sampler);
				bytes += sampler->getUsedBytes();
			}
		}

		size_t AnimationCache::getSamplingBytes() const {
			size_t bytes = 0;
			for (const Entry *entry : _pending) bytes += entry->sampler->getUsedBytes();
			return bytes;
		}

		void AnimationCache::collectFinished(unsigned int frame) {
			for (size_t i = 0; i < _pending.size();) {
				Entry &entry = *_pending[i];
				const AnimationSampler::State state = entry.sampler->getState();
				if (state == AnimationSampler::State::Running) {
					i++;
					continue;
				}
				std::unique_ptr<AnimationSampler> sampler = takeSampler(entry);
				if (state == AnimationSampler::State::HasClipping || state == AnimationSampler::State::Undefined || state == AnimationSampler::State::DependsOnHistory) {
					entry.state = state == AnimationSampler::State::HasClipping ? State::HasClipping : state == AnimationSampler::State::Undefined ? State::Undefined : State::DependsOnHistory;
					continue;
				}
				std::unique_ptr<CachedAnimation> cached;
				if (state == AnimationSampler::State::Finished) cached = sampler->takeResult();
				const size_t previous = entry.animation ? entry.animation->getSize() : 0;
				const bool isTooLarge = !cached || cached->getSize() > getAnimationLimit();
				if (isTooLarge || !makeRoom(cached->getSize() - std::min(previous, cached->getSize()), &frame, &entry)) {
					// If the finer one does not fit, the old one stays in use.
					entry.state = entry.animation ? State::Ready : isTooLarge ? State::TooLarge : State::OverBudget;
					continue;
				}
				_usedBytes += cached->getSize();
				_usedBytes -= previous;
				entry.animation = std::move(cached);
				entry.state = State::Ready;
			}
		}

		bool AnimationCache::makeRoom(size_t bytes, const unsigned int *frame, const Entry *keep) {
			while (_usedBytes + bytes > _budget) {
				Entry *oldest = nullptr;
				for (auto &group : _groups)
					for (auto &item : group.second.entries) {
						Entry &entry = item.second;
						if (!entry.animation || &entry == keep || (frame && entry.lastUsedFrame == *frame)) continue;
						if (!oldest || static_cast<int>(entry.lastUsedFrame - oldest->lastUsedFrame) < 0) oldest = &entry;
					}
				if (!oldest) return false;
				evict(*oldest);
			}
			return true;
		}

		bool AnimationCache::isPosedBy(Skeleton &skeleton, SkeletonData *data, Animation *animation, float time) {
			std::unique_ptr<Skeleton> &reference = _groups[data].reference;
			if (!reference) reference.reset(new (__FILE__, __LINE__) Skeleton(data));
			Skin *skin = skeleton.getSkin();
			if (reference->getSkin() != skin) {
				reference->setSkin(static_cast<Skin *>(nullptr));
				if (skin) reference->setSkin(skin);
			}
			reference->setToSetupPose();
			// setToSetupPose does not clear deformed meshes, so the deformation of the previous animation would stay.
			for (size_t i = 0; i < reference->getSlots().size(); i++) reference->getSlots()[i]->getDeform().clear();
			api::applyToSetupPose(*animation, *reference, time);
			return hasNearlySamePose(skeleton, *reference) && hasSameTurns(skeleton, *reference, findBonesReadAsTurns(*data, animation));
		}
	}
}
