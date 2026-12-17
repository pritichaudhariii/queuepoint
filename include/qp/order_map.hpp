#pragma once
// Two maps from order reference number to resting order, same interface:
//   T* find(key)   bool insert(key, value)   bool erase(key)   size()
// Key 0 is reserved (FlatOrderMap uses it to mark an empty slot).
#include <bit>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace qp {

template <class T>
class StdOrderMap {
 public:
  explicit StdOrderMap(std::size_t expected = 0) { map_.reserve(expected); }
  T* find(std::uint64_t key) {
    const auto it = map_.find(key);
    return it == map_.end() ? nullptr : &it->second;
  }
  bool insert(std::uint64_t key, const T& value) {
    return key != 0 && map_.try_emplace(key, value).second;
  }
  bool erase(std::uint64_t key) { return map_.erase(key) == 1; }
  std::size_t size() const { return map_.size(); }

 private:
  std::unordered_map<std::uint64_t, T> map_;
};

// Open addressing with linear probing in one array. Erase shifts later entries
// back instead of leaving tombstones: a trading day deletes almost every order
// it adds, so tombstones would pile up and lengthen every probe.
template <class T>
class FlatOrderMap {
 public:
  explicit FlatOrderMap(std::size_t expected = 0) { allocate(expected); }

  T* find(std::uint64_t key) {
    if (key == 0) return nullptr;
    for (std::size_t i = home(key);; i = (i + 1) & mask_) {
      if (slots_[i].key == key) return &slots_[i].value;
      if (slots_[i].key == 0) return nullptr;
    }
  }

  bool insert(std::uint64_t key, const T& value) {
    if (key == 0) return false;
    // At most half full, which also guarantees every probe meets an empty slot.
    if ((size_ + 1) * 2 > slots_.size()) grow();
    std::size_t i = home(key);
    for (; slots_[i].key != 0; i = (i + 1) & mask_) {
      if (slots_[i].key == key) return false;
    }
    slots_[i] = Slot{key, value};
    ++size_;
    return true;
  }

  bool erase(std::uint64_t key) {
    if (key == 0) return false;
    std::size_t hole = home(key);
    for (; slots_[hole].key != key; hole = (hole + 1) & mask_) {
      if (slots_[hole].key == 0) return false;
    }
    for (std::size_t j = (hole + 1) & mask_; slots_[j].key != 0; j = (j + 1) & mask_) {
      // Entry j may fill the hole only if the hole is on its probe path.
      const std::size_t from_home = (j - home(slots_[j].key)) & mask_;
      const std::size_t from_hole = (j - hole) & mask_;
      if (from_home >= from_hole) {
        slots_[hole] = slots_[j];
        hole = j;
      }
    }
    slots_[hole].key = 0;
    --size_;
    return true;
  }

  std::size_t size() const { return size_; }
  std::size_t capacity() const { return slots_.size(); }

 private:
  struct Slot {
    std::uint64_t key = 0;
    T value{};
  };

  // Reference numbers are nearly sequential; the multiply spreads them.
  std::size_t home(std::uint64_t key) const {
    return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ULL) >> shift_);
  }

  void allocate(std::size_t expected) {
    const std::size_t cap = std::bit_ceil(expected < 8 ? std::size_t{16} : expected * 2);
    slots_.assign(cap, Slot{});
    mask_ = cap - 1;
    shift_ = 64 - std::countr_zero(cap);
    size_ = 0;
  }

  void grow() {
    std::vector<Slot> old = std::move(slots_);
    allocate(old.size());  // doubles: allocate() reserves two slots per entry
    for (const Slot& s : old) {
      if (s.key != 0) insert(s.key, s.value);
    }
  }

  std::vector<Slot> slots_;
  std::size_t mask_ = 0;
  std::size_t size_ = 0;
  int shift_ = 0;
};

}  // namespace qp
