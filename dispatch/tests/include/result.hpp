#pragma once

#include <atomic>
#include <chrono>
#include <future>
#include <source_location>

#include "consts.hpp"
#include "nio/core/error.hpp"

using namespace std::chrono;

template <typename T>
struct result
{

    result()
        : p_(std::make_shared<std::promise<T>>())
        , future_(p_->get_future().share())
    {
    }

    result(const result&) = default;
    result& operator=(const result& rhs) = default;

    result(result&& rhs)
        : result()
    {
        swap(p_, rhs.p_);
        swap(future_, rhs.future_);
    }

    result& operator=(result&& rhs)
    {
        swap(*this, rhs);
        return *this;
    }

    template <typename U>
    void operator=(U&& u)
    {
        p_->set_value(std::forward<U>(u));
    }

    template <typename U>
    void set(U&& u)
    {
        p_->set_value(std::forward<U>(u));
    }

    T get(milliseconds ms = default_timeout, std::source_location sl = std::source_location::current())
    {
        std::future_status fs = future_.wait_for(ms);
        if (fs == std::future_status::timeout) {
            throw nio::core::error("Deadline exceeded. Where: {}:{}:{}", sl.file_name(), sl.line(), sl.column());
        }
        return future_.get();
    }

    friend void swap(result<T>& lhs, result<T>& rhs)
    {
        std::swap(lhs.p_, rhs.p_);
        std::swap(lhs.p_, rhs.p_);
    }

private:
    std::shared_ptr<std::promise<T>> p_;
    std::shared_future<T> future_;
};

template <>
struct result<void>
{

    result()
        : p_(std::make_shared<std::promise<void>>())
        , future_(p_->get_future().share())
    {
    }

    result(const result&) = default;
    result& operator=(const result& rhs) = default;

    result(result&& rhs)
        : result()
    {
        swap(p_, rhs.p_);
        swap(future_, rhs.future_);
    }

    result& operator=(result&& rhs)
    {
        swap(*this, rhs);
        return *this;
    }

    void set()
    {
        p_->set_value();
    }

    void get(milliseconds ms = default_timeout, std::source_location sl = std::source_location::current())
    {
        std::future_status fs = future_.wait_for(ms);
        if (fs == std::future_status::timeout) {
            throw nio::core::error("Deadline exceeded. Where: {}:{}:{}", sl.file_name(), sl.line(), sl.column());
        }
    }

    void wait(milliseconds ms = default_timeout, std::source_location sl = std::source_location::current())
    {
        std::future_status fs = future_.wait_for(ms);
        if (fs == std::future_status::timeout) {
            throw nio::core::error("Deadline exceeded. Where: {}:{}:{}", sl.file_name(), sl.line(), sl.column());
        }
    }

    friend void swap(result<void>& lhs, result<void>& rhs)
    {
        std::swap(lhs.p_, rhs.p_);
        std::swap(lhs.p_, rhs.p_);
    }

private:
    std::shared_ptr<std::promise<void>> p_;
    std::shared_future<void> future_;
};
