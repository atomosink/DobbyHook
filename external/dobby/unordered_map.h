/* Minimal self-contained hash map for Dobby.
 *
 * Open addressing with linear probing over a power-of-two bucket array.
 * Header-only, allocates via malloc/free and never throws, so the injected
 * hook library stays independent of the host process's C++ runtime.
 * C++11 compatible. Only the subset of the STL unordered_map interface that
 * Dobby relies on is implemented (operator[], find, count, iteration, insert,
 * erase, clear).
 */
#ifndef DOBBY_UNORDERED_MAP_H
#define DOBBY_UNORDERED_MAP_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <utility>
#include <type_traits>

namespace dobby {

// Default hash: integral and enum keys. Pointers use the specialization below.
template <typename T>
struct hash {
  size_t operator()(const T &key) const { return static_cast<size_t>(key); }
};

template <typename T>
struct hash<T *> {
  size_t operator()(const T *key) const { return reinterpret_cast<size_t>(key); }
};

template <typename Key, typename Value>
class unordered_map {
public:
  typedef Key key_type;
  typedef Value mapped_type;
  typedef size_t size_type;

private:
  // Plain aggregate so the bucket stays trivially copyable (memset-able) for
  // the trivial key/value types Dobby instantiates this map with.
  struct data_t {
    Key first;
    Value second;
  };
  typedef data_t value_type;

  struct bucket {
    data_t data;
    bool used;
  };

  template <bool IsConst>
  class basic_iterator {
  public:
    typedef typename std::conditional<IsConst, const bucket, bucket>::type bucket_t;
    typedef typename std::conditional<IsConst, const unordered_map, unordered_map>::type map_t;
    typedef typename std::conditional<IsConst, const value_type, value_type>::type value_t;

    basic_iterator() : map_(NULL), bucket_(NULL) {}
    basic_iterator(map_t *map, bucket_t *bucket) : map_(map), bucket_(bucket) {}

    value_t &operator*() const { return bucket_->data; }
    value_t *operator->() const { return &bucket_->data; }

    basic_iterator &operator++() {
      if (bucket_ != NULL && map_->capacity_ != 0) {
        bucket_t *p = bucket_ + 1;
        bucket_t *endp = map_->buckets_ + map_->capacity_;
        while (p != endp && !p->used)
          ++p;
        bucket_ = (p != endp) ? p : NULL;
      }
      return *this;
    }

    bool operator==(const basic_iterator &other) const { return bucket_ == other.bucket_; }
    bool operator!=(const basic_iterator &other) const { return bucket_ != other.bucket_; }

  private:
    map_t *map_;
    bucket_t *bucket_;
  };

public:
  typedef basic_iterator<false> iterator;
  typedef basic_iterator<true> const_iterator;

  unordered_map() : buckets_(NULL), count_(0), capacity_(0) {}

  unordered_map(const unordered_map &other) : buckets_(NULL), count_(0), capacity_(0) {
    copy_from(other);
  }

  unordered_map(unordered_map &&other)
      : buckets_(other.buckets_), count_(other.count_), capacity_(other.capacity_) {
    other.buckets_ = NULL;
    other.count_ = 0;
    other.capacity_ = 0;
  }

  ~unordered_map() {
    destroy_all();
    free(buckets_);
  }

  unordered_map &operator=(const unordered_map &other) {
    if (this != &other) {
      destroy_all();
      free(buckets_);
      buckets_ = NULL;
      count_ = 0;
      capacity_ = 0;
      copy_from(other);
    }
    return *this;
  }

  unordered_map &operator=(unordered_map &&other) {
    if (this != &other) {
      destroy_all();
      free(buckets_);
      buckets_ = other.buckets_;
      count_ = other.count_;
      capacity_ = other.capacity_;
      other.buckets_ = NULL;
      other.count_ = 0;
      other.capacity_ = 0;
    }
    return *this;
  }

  size_t size() const { return count_; }
  bool empty() const { return count_ == 0; }

  iterator begin() { return iterator(this, first_used()); }
  const_iterator begin() const { return const_iterator(this, first_used()); }
  iterator end() { return iterator(this, NULL); }
  const_iterator end() const { return const_iterator(this, NULL); }

  Value &operator[](const Key &key) {
    bucket *b = find_slot(key);
    if (b == NULL) {
      insert(value_type{key, Value()});
      b = find_slot(key);
    }
    return b->data.second;
  }

  size_t count(const Key &key) const { return find_slot(key) != NULL ? 1 : 0; }

  iterator find(const Key &key) { return iterator(this, find_slot(key)); }
  const_iterator find(const Key &key) const { return const_iterator(this, find_slot(key)); }

  std::pair<iterator, bool> insert(const value_type &value) {
    bucket *existing = find_slot(value.first);
    if (existing != NULL)
      return std::make_pair(iterator(this, existing), false);
    if (capacity_ == 0 || (count_ + 1) * 4 > capacity_ * 3)
      grow();
    bucket *slot = find_empty_slot(value.first);
    new (&slot->data) value_type(value);
    slot->used = true;
    ++count_;
    return std::make_pair(iterator(this, slot), true);
  }

  size_t erase(const Key &key) {
    bucket *b = find_slot(key);
    if (b == NULL)
      return 0;
    b->data.~value_type();
    b->used = false;
    --count_;
    // Rebuild the table so linear-probe chains stay valid after a removal.
    rehash(capacity_);
    return 1;
  }

  void clear() {
    if (buckets_ != NULL) {
      bucket *endp = buckets_ + capacity_;
      for (bucket *b = buckets_; b != endp; ++b) {
        if (b->used) {
          b->data.~value_type();
          b->used = false;
        }
      }
      count_ = 0;
    }
  }

private:
  static size_t hash_key(const Key &key) {
    size_t h = dobby::hash<Key>()(key);
    // Avalanche mix so power-of-two masking distributes keys evenly.
    h ^= h >> 16;
    h *= 0x85ebca6bU;
    h ^= h >> 13;
    h *= 0xc2b2ae35U;
    h ^= h >> 16;
    return h;
  }

  bucket *find_slot(const Key &key) {
    if (capacity_ == 0)
      return NULL;
    bucket *endp = buckets_ + capacity_;
    bucket *b = buckets_ + (hash_key(key) & (capacity_ - 1));
    for (;;) {
      if (!b->used)
        return NULL;
      if (b->data.first == key)
        return b;
      ++b;
      if (b == endp)
        b = buckets_;
    }
  }

  const bucket *find_slot(const Key &key) const {
    if (capacity_ == 0)
      return NULL;
    const bucket *endp = buckets_ + capacity_;
    const bucket *b = buckets_ + (hash_key(key) & (capacity_ - 1));
    for (;;) {
      if (!b->used)
        return NULL;
      if (b->data.first == key)
        return b;
      ++b;
      if (b == endp)
        b = buckets_;
    }
  }

  bucket *find_empty_slot(const Key &key) {
    bucket *endp = buckets_ + capacity_;
    bucket *b = buckets_ + (hash_key(key) & (capacity_ - 1));
    for (;;) {
      if (!b->used)
        return b;
      ++b;
      if (b == endp)
        b = buckets_;
    }
  }

  bucket *first_used() {
    if (capacity_ == 0)
      return NULL;
    bucket *endp = buckets_ + capacity_;
    for (bucket *b = buckets_; b != endp; ++b) {
      if (b->used)
        return b;
    }
    return NULL;
  }

  const bucket *first_used() const {
    if (capacity_ == 0)
      return NULL;
    const bucket *endp = buckets_ + capacity_;
    for (const bucket *b = buckets_; b != endp; ++b) {
      if (b->used)
        return b;
    }
    return NULL;
  }

  void grow() { rehash(capacity_ ? capacity_ * 2 : 8); }

  void rehash(size_t new_cap) {
    bucket *old = buckets_;
    size_t old_cap = capacity_;

    bucket *nb = (bucket *)malloc(new_cap * sizeof(bucket));
    if (nb == NULL)
      abort();
    memset(nb, 0, new_cap * sizeof(bucket));

    buckets_ = nb;
    capacity_ = new_cap;

    size_t new_count = 0;
    if (old != NULL) {
      bucket *endp = old + old_cap;
      for (bucket *b = old; b != endp; ++b) {
        if (b->used) {
          bucket *slot = find_empty_slot(b->data.first);
          new (&slot->data) value_type(std::move(b->data));
          slot->used = true;
          ++new_count;
          b->data.~value_type();
        }
      }
      free(old);
    }
    count_ = new_count;
  }

  void copy_from(const unordered_map &other) {
    if (other.count_ == 0)
      return;
    rehash(other.capacity_);
    const bucket *endp = other.buckets_ + other.capacity_;
    for (const bucket *b = other.buckets_; b != endp; ++b) {
      if (b->used) {
        bucket *slot = find_empty_slot(b->data.first);
        new (&slot->data) value_type(b->data);
        slot->used = true;
        ++count_;
      }
    }
  }

  void destroy_all() {
    if (buckets_ != NULL) {
      bucket *endp = buckets_ + capacity_;
      for (bucket *b = buckets_; b != endp; ++b) {
        if (b->used)
          b->data.~value_type();
      }
    }
  }

  bucket *buckets_;
  size_t count_;
  size_t capacity_;
};

} // namespace dobby

#endif // DOBBY_UNORDERED_MAP_H
