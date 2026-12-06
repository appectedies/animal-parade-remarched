#pragma once
#include <cstdint>
#include <functional>
#include <vector>

namespace nwii::runtime {

struct CPUContext;

// uses: Dolphin CoreTiming). Instead of scattered `inst_count % N == 0`





class EventScheduler {
public:
    using EventId = uint64_t;

    
    using Callback = std::function<void(CPUContext& ctx, uint64_t late_ticks)>;

    static EventScheduler& get();

    EventId schedule_after(uint64_t delay, Callback cb);

    
    // catch_up: when serviced late, a recurring event normally fires once and skips the periods
    // it missed. With catch_up (ticks) it keeps its ideal timeline instead: the missed periods
    // fire one by one, at least half a period apart (the game runs between them), and only time
    // owed beyond catch_up is written off (a long stall). For the audio DMA: a skipped period is
    // a block of sound the game never makes.
    EventId schedule_recurring(uint64_t period, Callback cb, uint64_t catch_up = 0);

    bool cancel(EventId id);

    
    void advance(CPUContext& ctx, uint64_t now);

    void reset();
    uint64_t now() const { return m_now; }
    // when the next event is due (timebase ticks; UINT64_MAX when none)
    uint64_t next_due() const { return m_heap.empty() ? UINT64_MAX : m_heap.front().due; }

private:
    struct Event {
        uint64_t due;
        EventId id;
        uint64_t period;   
        Callback cb;
        uint64_t ideal = 0;     // catch-up events: where the timeline says this one belongs
        uint64_t catch_up = 0;
    };
    
    std::vector<Event> m_heap;
    uint64_t m_now = 0;
    EventId m_next_id = 1;
    bool m_firing = false;

    void push(Event e);
    void sift_up(size_t i);
    void sift_down(size_t i);
};

} 
