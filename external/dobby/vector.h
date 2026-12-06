/* Minimal self-contained vector for Dobby.
 *
 * Header-only, allocates via malloc/free and never throws, so the injected
 * hook library stays independent of the host process's C++ runtime.
 * C++11 compatible. Only the subset of the STL vector interface that Dobby
 * relies on is implemented.
 */
#ifndef DOBBY_VECTOR_H
#define DOBBY_VECTOR_H

#include <stddef.h>
#include <stdlib.h>
#include <new>
#include <utility>

namespace dobby {

template <typename T>
class vector {
public:
  typedef T value_type;
  typedef T *iterator;
  typedef const T *const_iterator;

  vector() : begin_(NULL), end_(NULL), cap_(NULL) {}

  explicit vector(size_t n) : begin_(NULL), end_(NULL), cap_(NULL) {
    resize(n);
  }

  vector(size_t n, const T &value) : begin_(NULL), end_(NULL), cap_(NULL) {
    resize(n, value);
  }

  vector(const vector &other) : begin_(NULL), end_(NULL), cap_(NULL) {
    assign_range(other.begin_, other.end_);
  }

  vector(vector &&other) : begin_(other.begin_), end_(other.end_), cap_(other.cap_) {
    other.begin_ = NULL;
    other.end_ = NULL;
    other.cap_ = NULL;
  }

  ~vector() {
    destroy_all();
    free(begin_);
  }

  vector &operator=(const vector &other) {
    if (this != &other) {
      clear();
      assign_range(other.begin_, other.end_);
    }
    return *this;
  }

  vector &operator=(vector &&other) {
    if (this != &other) {
      destroy_all();
      free(begin_);
      begin_ = other.begin_;
      end_ = other.end_;
      cap_ = other.cap_;
      other.begin_ = NULL;
      other.end_ = NULL;
      other.cap_ = NULL;
    }
    return *this;
  }

  iterator begin() { return begin_; }
  iterator end() { return end_; }
  const_iterator begin() const { return begin_; }
  const_iterator end() const { return end_; }

  size_t size() const { return (size_t)(end_ - begin_); }
  size_t capacity() const { return (size_t)(cap_ - begin_); }
  bool empty() const { return begin_ == end_; }

  T &operator[](size_t idx) { return begin_[idx]; }
  const T &operator[](size_t idx) const { return begin_[idx]; }

  T &front() { return *begin_; }
  const T &front() const { return *begin_; }
  T &back() { return *(end_ - 1); }
  const T &back() const { return *(end_ - 1); }

  T *data() { return begin_; }
  const T *data() const { return begin_; }

  void push_back(const T &value) {
    if (end_ == cap_)
      grow();
    new (end_) T(value);
    ++end_;
  }

  void pop_back() {
    if (end_ != begin_) {
      --end_;
      end_->~T();
    }
  }

  void clear() {
    destroy_all();
    end_ = begin_;
  }

  void reserve(size_t n) {
    if (n > capacity())
      grow_to(n);
  }

  void resize(size_t n) { resize(n, T()); }

  void resize(size_t n, const T &value) {
    size_t old_size = size();
    if (n < old_size) {
      for (size_t i = n; i < old_size; ++i)
        begin_[i].~T();
      end_ = begin_ + n;
    } else if (n > old_size) {
      grow_to(n);
      for (size_t i = old_size; i < n; ++i)
        new (begin_ + i) T(value);
      end_ = begin_ + n;
    }
  }

  iterator insert(const_iterator pos, const T &value) {
    size_t idx = (size_t)(pos - begin_);
    size_t old_size = size();
    grow_to(old_size + 1);
    for (size_t i = old_size; i > idx; --i) {
      new (begin_ + i) T(std::move(*(begin_ + i - 1)));
      (begin_ + i - 1)->~T();
    }
    new (begin_ + idx) T(value);
    end_ = begin_ + old_size + 1;
    return begin_ + idx;
  }

  void insert(const_iterator pos, const T *first, const T *last) {
    size_t n = (size_t)(last - first);
    if (n == 0)
      return;
    size_t idx = (size_t)(pos - begin_);
    size_t old_size = size();
    grow_to(old_size + n);
    for (size_t i = old_size; i > idx; --i) {
      new (begin_ + i - 1 + n) T(std::move(*(begin_ + i - 1)));
      (begin_ + i - 1)->~T();
    }
    for (size_t i = 0; i < n; ++i)
      new (begin_ + idx + i) T(first[i]);
    end_ = begin_ + old_size + n;
  }

  iterator erase(const_iterator pos) {
    size_t idx = (size_t)(pos - begin_);
    size_t old_size = size();
    (begin_ + idx)->~T();
    for (size_t i = idx; i + 1 < old_size; ++i) {
      new (begin_ + i) T(std::move(*(begin_ + i + 1)));
      (begin_ + i + 1)->~T();
    }
    end_ = begin_ + old_size - 1;
    return begin_ + idx;
  }

  void swap(vector &other) {
    iterator tmp = begin_;
    begin_ = other.begin_;
    other.begin_ = tmp;
    tmp = end_;
    end_ = other.end_;
    other.end_ = tmp;
    tmp = cap_;
    cap_ = other.cap_;
    other.cap_ = tmp;
  }

private:
  void grow() { grow_to(capacity() ? capacity() * 2 : 1); }

  void grow_to(size_t n) {
    if (n <= capacity())
      return;
    T *nb = (T *)malloc(n * sizeof(T));
    if (nb == NULL)
      abort();
    size_t old_size = size();
    for (size_t i = 0; i < old_size; ++i) {
      new (nb + i) T(std::move(begin_[i]));
      begin_[i].~T();
    }
    free(begin_);
    begin_ = nb;
    end_ = nb + old_size;
    cap_ = nb + n;
  }

  void assign_range(const T *first, const T *last) {
    size_t n = (size_t)(last - first);
    grow_to(n);
    for (size_t i = 0; i < n; ++i)
      new (begin_ + i) T(first[i]);
    end_ = begin_ + n;
  }

  void destroy_all() {
    for (iterator it = begin_; it != end_; ++it)
      it->~T();
  }

  iterator begin_;
  iterator end_;
  iterator cap_;
};

} // namespace dobby

#endif // DOBBY_VECTOR_H
