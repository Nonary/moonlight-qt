#pragma once

#include "../ivrrframepresenter.h"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <Limelight.h>
#include "SDL_compat.h"
#include <deque>
#include <list>
#include <wayland-client.h>
#include "../protocols/presentation-time-client-protocol.h"

namespace Vrr13 {
using Ns = int64_t;
constexpr Ns Millisecond = 1000000, Second = 1000000000;
inline Ns now() { return Ns(LiGetMicroseconds()) * 1000; }
enum class Outcome { Presented, Discarded, Unavailable, Reset };
enum class Quality { Unavailable, Compositor, Hardware };
struct Feedback {
    uint64_t id = 0, sequence = 0, refresh = 0, flags = 0, output = 0;
    Ns observed = 0, presented = 0, uncertainty = 0;
    Outcome outcome = Outcome::Unavailable;
    Quality quality = Quality::Unavailable;
};
// Returns true for a usable display report or a reset. A paint callback
// alone is not presentation evidence.
bool applyWaylandFeedback(const Feedback& sample, VrrPresentFeedback& feedback);

// All proxies live on a private event queue. Only the render thread dispatches
// callbacks after initialization; SDL retains ownership of the display/surface.
class WaylandFeedback {
public:
    ~WaylandFeedback();
    bool initialize(SDL_Window* window);
    bool initializeDesktop(SDL_Window* window);
    template<class Swap, class Observer>
    void swapWithFeedback(Swap swap, const Observer& observer)
    {
        if (!observer) {
            swap();
            return;
        }
        VrrPresentFeedback result;
        result.nativeBackendValid = true;
        result.nativeBackend = m_Initialized ? VrrNativePresentationBackend::Wayland :
                                              VrrNativePresentationBackend::BufferedRenderer;
        result.submissionId = ++m_SwapId;
        if (m_Initialized) request(result.submissionId);
        SDL_ClearError();
        result.submissionTimeUs = LiGetMicroseconds();
        swap();
        // SDL2 swap calls return void. An error invalidates the pending
        // request so a later commit cannot inherit this frame's identity.
        if (*SDL_GetError()) {
            clear();
            result.captureTimingDiscontinuity = true;
        }
        else {
            result.presented = result.submissionTimeValid = result.submissionIdValid = true;
            Feedback sample;
            while (m_Initialized && poll(sample) && !applyWaylandFeedback(sample, result)) {}
        }
        observer(result);
    }
    bool initialize(wl_display* display, wl_surface* surface);
    void request(uint64_t id, bool trackPaint = false);
    void clear();
    bool poll(Feedback& result);
    bool pollPainted(uint64_t& id, Ns& observed);
    // Bounded readability hint. SDL may read the shared display first, so
    // always check our private event queue after this wait. Returns false
    // when the caller should fall back to a timer.
    bool waitForEvents(unsigned timeoutUs) const;
private:
    struct Pending {
        WaylandFeedback* owner;
        struct wp_presentation_feedback* proxy;
        uint64_t id;
        Ns requested;
        uint64_t output = 0;
        wl_callback* frame = nullptr;
    };
    static void global(void*, wl_registry*, uint32_t, const char*, uint32_t);
    static void removed(void*, wl_registry*, uint32_t);
    static void clockId(void*, wp_presentation*, uint32_t);
    static void syncOutput(void*, struct wp_presentation_feedback*, wl_output*);
    static void presented(void*, struct wp_presentation_feedback*, uint32_t, uint32_t, uint32_t,
                          uint32_t, uint32_t, uint32_t, uint32_t);
    static void discarded(void*, struct wp_presentation_feedback*);
    static void frameDone(void*, wl_callback*, uint32_t);
    void finish(Pending* pending, Feedback result);
    void pump();
    bool m_Initialized = false;
    uint64_t m_SwapId = 0;
    wl_display* m_Display = nullptr;
    wl_surface* m_Surface = nullptr;
    wl_surface* m_SurfaceWrapper = nullptr;
    wl_event_queue* m_Queue = nullptr;
    wp_presentation* m_Presentation = nullptr;
    wl_registry* m_Registry = nullptr;
    int m_Clock = -1;
    uint32_t m_Global = 0;
    uint64_t m_LastOutput = 0;
    Ns m_Offset = 0;
    bool m_HaveOffset = false;
    uint64_t m_PaintedId = 0;
    Ns m_PaintObserved = 0;
    std::list<Pending> m_Pending;
    std::deque<Feedback> m_Completed;
};
}
