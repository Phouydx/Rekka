// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <stop_token>
#include <utility>

namespace Vulkan {

/// Hands segments of work to several threads while keeping their order known.
///
/// One producer pushes chunks. Consecutive chunks form a segment, and one thread executes a whole
/// segment, starting before its last chunk exists. Segments are claimed oldest first and never
/// depend on a newer one, so waiting for the earlier segments cannot deadlock.
template <typename Chunk>
class RLSegmentQueue {
public:
    class Segment {
        friend class RLSegmentQueue;

    public:
        explicit Segment(std::uint64_t id_) : id{id_} {}

        const std::uint64_t id;

    private:
        std::deque<std::unique_ptr<Chunk>> chunks;
        std::condition_variable_any chunk_cv;
        bool closed{};
        bool finished{};
    };

    /// Adds a chunk to the open segment. Only the producer may call it.
    void Push(std::unique_ptr<Chunk> chunk, bool closes_segment) {
        std::shared_ptr<Segment> segment;
        bool is_new{};
        backlog.fetch_add(1, std::memory_order_relaxed);
        {
            std::scoped_lock lock{mutex};
            is_new = !open;
            if (is_new) {
                open = std::make_shared<Segment>(next_id++);
                unfinished.push_back(open);
                unclaimed.push_back(open);
            }
            segment = open;
            segment->chunks.push_back(std::move(chunk));
            ++pending_chunks;
            if (closes_segment) {
                segment->closed = true;
                open.reset();
            }
        }
        if (is_new) {
            claim_cv.notify_one();
        } else {
            segment->chunk_cv.notify_one();
        }
    }

    /// Takes the oldest segment nobody works on. Returns null when asked to stop.
    /// IdleScope lives for as long as the thread waits, with the queue locked at both ends.
    template <typename IdleScope>
    std::shared_ptr<Segment> Claim(std::stop_token stop) {
        std::unique_lock lock{mutex};
        {
            const IdleScope idle{};
            claim_cv.wait(lock, stop, [this] { return !unclaimed.empty(); });
        }
        if (stop.stop_requested()) {
            return nullptr;
        }
        auto segment = std::move(unclaimed.front());
        unclaimed.pop_front();
        return segment;
    }

    /// Takes the next chunk. Returns null at the end of the segment or when asked to stop.
    template <typename IdleScope>
    std::unique_ptr<Chunk> Next(Segment& segment, std::stop_token stop) {
        std::unique_lock lock{mutex};
        if (segment.chunks.empty() && !segment.closed) {
            const IdleScope idle{};
            segment.chunk_cv.wait(
                lock, stop, [&] { return !segment.chunks.empty() || segment.closed; });
        }
        if (stop.stop_requested() || segment.chunks.empty()) {
            return nullptr;
        }
        auto chunk = std::move(segment.chunks.front());
        segment.chunks.pop_front();
        return chunk;
    }

    /// Call it once for every chunk returned by Next, after executing it.
    void ChunkDone() {
        backlog.fetch_sub(1, std::memory_order_relaxed);
        bool idle;
        {
            std::scoped_lock lock{mutex};
            idle = --pending_chunks == 0;
        }
        if (idle) {
            done_cv.notify_all();
        }
    }

    /// Call it once after the last chunk of a segment.
    void Finish(Segment& segment) {
        {
            std::scoped_lock lock{mutex};
            segment.finished = true;
            while (!unfinished.empty() && unfinished.front()->finished) {
                unfinished.pop_front();
            }
        }
        done_cv.notify_all();
    }

    /// Waits until every segment older than this one is finished.
    void WaitForEarlier(std::uint64_t id) {
        std::unique_lock lock{mutex};
        done_cv.wait(lock, [&] { return unfinished.empty() || unfinished.front()->id >= id; });
    }

    /// Waits until everything pushed so far has been executed. Only the producer may call it.
    void WaitIdle() {
        std::unique_lock lock{mutex};
        done_cv.wait(lock, [this] { return pending_chunks == 0; });
    }

    /// Returns roughly how many chunks still have to be executed.
    [[nodiscard]] std::size_t Backlog() const noexcept {
        return backlog.load(std::memory_order_relaxed);
    }

private:
    std::mutex mutex;
    std::condition_variable_any claim_cv;
    std::condition_variable_any done_cv;
    std::shared_ptr<Segment> open;
    std::deque<std::shared_ptr<Segment>> unclaimed;
    std::deque<std::shared_ptr<Segment>> unfinished;
    std::size_t pending_chunks{};
    std::uint64_t next_id{};
    std::atomic<std::size_t> backlog{};
};

} // namespace Vulkan
