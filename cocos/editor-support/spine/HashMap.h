#ifndef Spine_HashMap_h
#define Spine_HashMap_h

#include <spine/Extension.h>
#include <spine/SpineObject.h>
#include <spine/Vector.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace spine {
	/// A hash table that keeps the order in which the elements were added. An animation can have more than a thousand timelines, and AnimationState
	/// looks up all of them whenever it changes the animation.
	template<typename K, typename V>
	class HashMap : public SpineObject {
	public:
		class Pair {
		public:
			explicit Pair(K &k, V &v) : key(k), value(v) {}

			K &key;
			V &value;
		};

		/// Starts with the element that was added last. Nothing can be added or removed meanwhile.
		class Entries {
		public:
			explicit Entries(const HashMap &map) : _map(map), _remaining(map._size) {}

			bool hasNext() const { return _remaining > 0; }

			Pair next() {
				assert(_remaining > 0);
				_remaining--;
				return Pair(_map._table->keys[_remaining], _map._table->values[_remaining]);
			}

		private:
			const HashMap &_map;
			size_t _remaining;
		};

		HashMap() : _table(NULL), _size(0) {}
		~HashMap() { clear(); }

		void clear() {
			delete _table;
			_table = NULL;
			_size = 0;
		}

		size_t size() const { return _size; }

		void put(const K &key, const V &value) {
			if (!_table) _table = new (__FILE__, __LINE__) Table();
			size_t slot = _table->find(key);
			if (_table->slots[slot] != EMPTY) {
				_table->values[_table->slots[slot]] = value;
				return;
			}
			_table->keys.add(key);
			_table->values.add(value);
			_table->slots[slot] = static_cast<int>(_size++);
			if (_size * 4 > _table->slots.size() * 3) _table->resize(_table->slots.size() * 2);
		}

		/// Whether the key was new
		bool addAll(Vector<K> &keys, const V &value) {
			const size_t oldSize = _size;
			for (size_t i = 0; i < keys.size(); i++) put(keys[i], value);
			return _size != oldSize;
		}

		bool containsKey(const K &key) const { return _size && _table->slots[_table->find(key)] != EMPTY; }

		bool remove(const K &key) {
			if (!containsKey(key)) return false;
			const int index = _table->slots[_table->find(key)];
			_table->keys.removeAt(index);
			_table->values.removeAt(index);
			_size--;
			// All later elements have moved. spine-cpp itself never removes single elements, so this is not optimized.
			_table->resize(_table->slots.size());
			return true;
		}

		V operator[](const K &key) const {
			assert(containsKey(key));
			return containsKey(key) ? _table->values[_table->slots[_table->find(key)]] : V(0);
		}

		Entries getEntries() const { return Entries(*this); }

	private:
		static const int EMPTY = -1;

		static uint32_t scramble(uint64_t value) {
			value *= 0x9E3779B97F4A7C15ull;
			return static_cast<uint32_t>(value >> 32);
		}
		template<class Key>
		static typename std::enable_if<std::is_integral<Key>::value, uint32_t>::type hash(const Key &key, int) { return scramble(static_cast<uint64_t>(key)); }
		/// The key of AnimationStateData: a pair of animations
		template<class Key>
		static decltype(static_cast<void>(std::declval<Key>()._a1), static_cast<void>(std::declval<Key>()._a2), uint32_t()) hash(const Key &key, int) {
			return scramble(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(key._a1)) * 31 + reinterpret_cast<uintptr_t>(key._a2));
		}
		/// Unknown keys are all put together and compared one by one, which is as slow as the original but correct.
		template<class Key>
		static uint32_t hash(const Key &, long) { return 0; }

		struct Table : public SpineObject {
			/// In the order in which they were added
			Vector<K> keys;
			Vector<V> values;
			/// Every cell is an index into keys. The number of cells is a power of 2, and at least a quarter of them is empty.
			Vector<int> slots;

			Table() { slots.setSize(8, EMPTY); }

			/// The cell of the key, or the empty cell where it belongs if it is not there.
			size_t find(const K &key) {
				const size_t mask = slots.size() - 1;
				size_t slot = hash(key, 0) & mask;
				while (slots[slot] != EMPTY && !(keys[slots[slot]] == key)) slot = (slot + 1) & mask;
				return slot;
			}

			void resize(size_t count) {
				slots.clear();
				slots.setSize(count, EMPTY);
				for (size_t i = 0; i < keys.size(); i++) slots[find(keys[i])] = static_cast<int>(i);
			}
		};

		HashMap(const HashMap &);
		HashMap &operator=(const HashMap &);

		// All 0 when it is empty, as in the original.
		Table *_table;
		size_t _size;
	};
}

#endif
