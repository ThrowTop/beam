#pragma once

#include <uv.h>

#include <memory>
#include <thread>
#include <utility>

namespace beam {

// Runs `work` on a thread of its own, then `then` on the network thread with what it returned.
// Not libuv's thread pool: its four threads never end and take 8 MB each.
template <class Work, class Then>
void in_background(uv_loop_t* loop, Work work, Then then) {
    struct Job {
        uv_async_t done;
        Work work;
        Then then;
        decltype(work()) result;
        std::thread thread;
    };
    auto* job = new Job{{}, std::move(work), std::move(then), {}, {}};
    job->done.data = job;
    uv_async_init(loop, &job->done, [](uv_async_t* done) {
        auto* job = static_cast<Job*>(done->data);
        job->thread.join();
        job->then(std::move(job->result));
        uv_close(reinterpret_cast<uv_handle_t*>(done), [](uv_handle_t* handle) { delete static_cast<Job*>(handle->data); });
    });
    job->thread = std::thread([job] {
        job->result = job->work();
        uv_async_send(&job->done);
    });
}

}  // namespace beam
