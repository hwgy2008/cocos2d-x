#ifndef SPINE_PLAYBACK_ANIMATIONSAMPLER_H_
#define SPINE_PLAYBACK_ANIMATIONSAMPLER_H_

#include <spine/playback/CachedAnimation.h>
#include <spine/playback/DrawListBuilder.h>
#include <spine/playback/FrameArena.h>

#include <map>
#include <memory>
#include <vector>

namespace spine {
	class Animation;
	class Skeleton;
	class SkeletonData;
	class Skin;

	namespace playback {

		/// Turns an animation into a CachedAnimation with a skeleton of its own. The work can be split into many steps.
		///
		/// It takes the times of all keyframes and times at a fixed distance. Then it computes the two points that divide every interval into three
		/// parts:
		/// if they differ from the interpolation by more than allowed, they are stored too and the parts are divided further. So the animation itself
		/// decides how many times are stored.
		///
		/// Only for skeletons without clipping. An instance can only be used by one thread at a time.
		class AnimationSampler {
		public:
			/// If the requirement is not met after dividing down to this length, it is a jump and not interpolated. A frame of a display is more than
			/// ten times as long, so it is not visible that it comes this much earlier.
			static const float MIN_INTERVAL_SECONDS;

			enum class State {
				Running,
				Finished,
				/// There is clipping.
				HasClipping,
				/// Positions cannot be computed at some times, see PlayReason::PoseUndefined.
				Undefined,
				/// The picture also depends on what was played before, see dependsOnInactiveBones and collectTurnRanges.
				DependsOnHistory,
				/// Exceeds maxBytes.
				TooLarge
			};

			/// targetError: how much the interpolation may differ at most, in units of the skeleton.
			AnimationSampler(SkeletonData &data, Skin *skin, Animation &animation, float targetError, size_t maxBytes);
			~AnimationSampler();

			/// Goes on. Computes about count times at most, or arranges computed times with the same amount of work. So every call takes about the
			/// same time, no matter how long the animation is.
			State run(DrawListBuilder &builder, int count);
			State getState() const { return _state; }
			/// How many times were computed in total
			unsigned int getEvaluationCount() const { return _evaluations; }
			/// How many to compute in a frame. The larger the skeleton, the longer one takes, so this depends on its size. Otherwise complex skeletons
			/// would take some milliseconds more in a frame.
			/// It is not adjusted by the measured time: the number of frames would differ in every run, and problems would be hard to reproduce.
			int getCountPerFrame() const;
			/// It has started. One that has not started takes almost no memory.
			bool hasStarted() const { return _skeleton != nullptr; }
			/// How many bytes the computed times take, approximately. Positions are stored as floats for now, which is twice the size of the encoded
			/// ones.
			size_t getUsedBytes() const { return _bytes * 2 + _encodedBytes; }
			/// Can only be called once, after Finished.
			std::unique_ptr<CachedAnimation> takeResult();

		private:
			struct Sample {
				float time;
				int partList;
				bool isHeld;
				Bounds bounds;
				std::vector<float> positions;
				std::vector<uint16_t> colors;
				/// Exactly the same as the previous time, so it is not stored again
				bool sharesPositions, sharesColors;
			};
			struct Interval {
				Sample *begin, *end;
			};

			/// How the color of a slot changes over time. A bezier curve is in fact a line through nine points, and between two of them the color
			/// changes linearly.
			/// So the time that differs most from the interpolation is always one of these points. Checking all of them guarantees that the allowed
			/// error is never exceeded.
			struct ColorTrack {
				std::vector<Timeline *> timelines;
				/// The times at which the slope changes, in order
				std::vector<float> knots;
			};

			void start();
			void collectAnchors();
			void collectColorTracks();
			void collectTurnRanges();
			/// Whether the picture still depends on what was played before, judging from the current pose and from the times that were taken so far.
			bool dependsOnHistory();
			/// Every change of slope within the interval is close to the interpolation of its ends. The slots of both ends must be the same.
			bool hasAccurateColors(const Interval &interval);
			/// Returns null if it has to stop, the reason is in _state.
			Sample *evaluate(DrawListBuilder &builder, float time);
			int findPartList(const std::vector<PosedPart> &parts);
			void addAnchor(Sample *sample, bool isLeftLimit);
			void refine(const Interval &interval, Sample *first, Sample *second);
			/// The largest distance between sample and the interpolation of a and b. Infinite if the slots differ or the colors differ visibly.
			float measureError(const Sample &sample, const Sample &a, const Sample &b) const;
			/// How far the interpolation of the ends can be off within this interval. first and second are the real poses at the two inner points.
			float measureInterval(const Interval &interval, const Sample &first, const Sample &second) const;
			static size_t getEncodedSize(const Sample &sample);
			/// After all times were computed, sorts them and stores them in the format of CachedAnimation. Handles count of them at most, returns true
			/// when all are done.
			bool encode(int count);
			/// Finds content that is the same as at the previous time. Only then the total memory is known, so it is allocated once and nothing has to
			/// be moved.
			void compareWithPrevious(size_t index);
			void write(Sample &sample);

			SkeletonData &_data;
			Skin *_skin;
			Animation &_animation;
			/// Only created by the first run, or everything in the queue would take the memory of a skeleton.
			std::unique_ptr<Skeleton> _skeleton;
			const float _targetError;
			const size_t _maxBytes;
			State _state = State::Running;
			bool _hasInactiveBones = false;

			/// The range of the local rotation of a bone at the times that were taken
			struct TurnRange {
				int bone;
				float lowest, highest;
			};
			std::vector<TurnRange> _turnRanges;

			struct Anchor {
				float time;
				/// The time right before a keyframe, used to find jumps
				bool isLeftLimit;
			};
			std::vector<Anchor> _anchors;
			/// By the index of the slot
			std::map<int, ColorTrack> _colorTracks;
			std::vector<uint16_t> _knotColors;
			size_t _nextAnchor = 0;
			/// The last anchor is the time before a keyframe. Whether it is a jump is known when the keyframe was computed.
			bool _isLeftLimitPending = false;

			std::vector<std::unique_ptr<Sample>> _samples;
			std::vector<Interval> _intervals;
			/// The first inner point of the interval that is being divided, already computed
			Sample *_firstThird = nullptr;
			size_t _bytes = 0;

			/// How many times are arranged. Both passes start from the beginning: the first compares, the second writes.
			size_t _comparedCount = 0, _writtenCount = 0;
			size_t _positionCount = 0, _colorCount = 0, _encodedBytes = 0;
			float _rounding = 0;

			DrawInput _input;
			FrameArena _arena;
			unsigned int _evaluations = 0;
			/// How many vertices the time that was computed last has
			int _vertexCount = 0;
			std::vector<PosedPart> _parts;
			std::unique_ptr<CachedAnimation> _result;
		};
	}
}

#endif
