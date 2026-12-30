#include "nio/io/base/wait_queue.hpp"

#include <utility>

#include "nio/core/invariant.hpp"

namespace nio::io
{

void wait_queue<void>::push_back(queue_node& w, task_node* task)
{
    NIO_INVARIANT(!w.is_linked());
    w.task = task;
    waiters_.push_back(w);
}

void wait_queue<void>::push_front(queue_node& w, task_node* task)
{
    NIO_INVARIANT(!w.is_linked());
    w.task = task;
    waiters_.push_front(w);
}

task_node* wait_queue<void>::pop_front()
{
    NIO_INVARIANT(!waiters_.empty());
    task_node* task = waiters_.front().task;
    waiters_.pop_front();
    return task;
}

queue_node& wait_queue<void>::front()
{
    NIO_INVARIANT(!waiters_.empty());
    return waiters_.front();
}

bool wait_queue<void>::remove(queue_node& w)
{
    if (!w.is_linked())
        return false;
    w.unlink();
    return true;
}

bool wait_queue<void>::empty() const noexcept
{
    return waiters_.empty();
}

task_node* wait_queue<void>::take_all(task_node* rest)
{
    task_node* all = nullptr;
    task_node** tail = &all;
    waiters_.clear_and_dispose([&](queue_node* w) {
        *tail = w->task;
        tail = &w->task->next;
    });
    *tail = rest;
    return all;
}

void wait_queue<void>::resume_all(errc ec)
{
    resume_chain(take_all(), ec);
}

void resume_chain(task_node* first, errc ec)
{
    while (first) {
        // the node is invalidated by resume()
        task_node* w = std::exchange(first, first->next);
        NIO_INVARIANT(w->task);
        w->status = ec;
        w->task.resume();
    }
}

}
