// Mélyen másolódó, nullázható tulajdonos mutató (a Rust `Box<T>` megfelelője; a Clone-t is tudja).
#pragma once
#include <memory>
#include <utility>

template <class T>
class Box {
    std::unique_ptr<T> p_;
public:
    Box() = default;
    Box(T v) : p_(std::make_unique<T>(std::move(v))) {}
    Box(const Box& o) : p_(o.p_ ? std::make_unique<T>(*o.p_) : nullptr) {}
    Box(Box&&) noexcept = default;
    Box& operator=(const Box& o) { if (this != &o) p_ = o.p_ ? std::make_unique<T>(*o.p_) : nullptr; return *this; }
    Box& operator=(Box&&) noexcept = default;
    T& operator*() { return *p_; }
    const T& operator*() const { return *p_; }
    T* operator->() { return p_.get(); }
    const T* operator->() const { return p_.get(); }
    explicit operator bool() const { return (bool)p_; }
};
