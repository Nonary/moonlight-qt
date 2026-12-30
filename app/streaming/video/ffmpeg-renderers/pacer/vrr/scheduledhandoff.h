#pragma once

#include <algorithm>
#include <cstdint>

namespace Vrr13 {

// Windows Composition may scan an independently flipping surface before its
// target. Only matched display events can authorize a hold. CPU timestamps,
// DXGI refresh references and submitted-but-unseen frames cannot qualify it.
class ScheduledHandoff {
public:
    static constexpr uint64_t HorizonUs = 40000;
    static constexpr uint64_t StaleUs = 250000;
    static constexpr uint64_t leadUs(uint64_t periodUs)
    {
        return std::min<uint64_t>(1600, periodUs / 5);
    }

    static constexpr uint64_t RepairAgeUs = 25000;
    static constexpr uint64_t queueChargeUs(uint64_t queued, uint64_t period)
    {
        // Up to 4 ms can overlap the previous submission. A full queued
        // interval always cancels the next hold.
        return queued >= period ? queued : queued - std::min<uint64_t>(queued, 4000);
    }

    struct Wait {
        uint64_t releaseUs = 0;
        uint64_t fineUs = 0;

        // The worker sleeps outside the renderer lock. Buffer setup and
        // timer overshoot spend the same bounded tail just before Present.
        template<class Clock, class Pause>
        uint64_t finish(Clock clock, Pause pause) const
        {
            uint64_t now = clock();
            unsigned stagnant = 0;
            while (now < releaseUs && releaseUs - now <= fineUs && stagnant < 64) {
                pause();
                const auto next = clock();
                stagnant = next <= now ? stagnant + 1 : 0;
                now = next;
            }
            return now;
        }
    };

    void observe(uint64_t frame, uint64_t submitted, uint64_t target,
                 uint64_t display, uint64_t period)
    {
        if (!submitted || display < submitted || display <= m_LastFlip) return;
        if (!m_LastFlip || display - m_LastFlip >= StaleUs) *this = {};
        const auto earlyUs = target - (std::min)(target, display);
        if (m_Early < 3) {
            m_Early = earlyUs > 1000 ? m_Early + 1 : 0;
        }
        else if (earlyUs > leadUs(period) / 16) {
            m_StillEarly = true;
        }
        // Follow a quarter of the change in upload time, never its absolute
        // cost. Only use two adjacent matches ending at the latest enqueue.
        const auto upload = display - submitted;
        m_AdjustUs = m_LastFlip && frame == m_LastFrame + 1 && submitted > m_Submit &&
            display - m_LastFlip <= 2 * (period + leadUs(period)) ?
            (int64_t(upload) - int64_t(m_Upload)) / 4 : 0;
        if (frame != m_LastFrame + 1 || !m_LastFlip || display - m_LastFlip > 3 * period)
            m_Gaps[0] = m_Gaps[1] = m_Gaps[2] = 0;
        else {
            m_Gaps[2] = m_Gaps[1];
            m_Gaps[1] = m_Gaps[0];
            m_Gaps[0] = display - m_LastFlip;
        }
        m_LastFrame = frame;
        m_LastFlip = display;
        m_Submit = submitted;
        m_Upload = upload;
    }

    Wait plan(uint64_t target, uint64_t now, uint64_t period, uint64_t stream,
              uint64_t queue, uint64_t lastSubmit, uint64_t gap, uint64_t shortest) const
    {
        if (m_Early < 3 || now < m_LastFlip || now - m_LastFlip >= StaleUs ||
            !period || target <= now || target - now > HorizonUs || queue >= stream) return {};
        const auto lead = leadUs(period);
        const auto room = target - now;
        auto wait = room - (std::min)(room, lead);
        const auto margin = stream - (std::min)(stream, period);
        if (m_StillEarly && lastSubmit && lastSubmit <= now && margin && margin <= lead / 2 &&
            gap && gap <= period + lead) {
            const auto reserve = lead - (std::min)(margin, lead / 4);
            const int64_t limit = int64_t(margin / 8);
            const auto adjustment = lastSubmit == m_Submit ? std::clamp(m_AdjustUs, -limit, limit) : 0;
            const auto spacing = uint64_t(int64_t(stream) + adjustment);
            const auto elapsed = now - lastSubmit;
            if (elapsed < spacing && room > reserve)
                wait = (std::max)(wait, (std::min)(spacing - elapsed, room - reserve));
        }
        // Only four consecutive slower source gaps can extend the cap. A
        // backlog of one requested frame always bypasses the hold.
        const auto cap = shortest >= stream + stream / 4 ? (std::min)(shortest, 2 * stream) : stream;
        wait = (std::min)(wait, cap - queue);
        if (!wait) return {};
        const bool tight = (target > m_LastFlip && target - m_LastFlip <= period + lead) ||
                           (gap && gap <= period + lead);
        const auto tail = m_StillEarly ? std::min<uint64_t>(1000, period / 10) :
                                         std::min<uint64_t>(500, period / 16);
        return {now + wait, tight ? (std::min)(wait, tail) : 0};
    }

    Wait repairWait(uint64_t target, uint64_t now, uint64_t period, uint64_t stream,
                    uint64_t queue, uint64_t lastSubmit, uint64_t gap, uint64_t shortest,
                    uint64_t slot, uint64_t received) const
    {
        const auto interval = slot ? slot : (gap > stream && gap <= RepairAgeUs ? gap : stream);
        if (!received || received > now || queue >= interval || !period) return {};
        const auto charge = slot || (gap > period && gap <= RepairAgeUs) ?
            queueChargeUs(queue, interval) : queue;
        auto hold = plan(target, now, period, interval, charge, lastSubmit, gap, shortest);
        const auto lead = leadUs(period);
        if (!hold.releaseUs || now - received >= RepairAgeUs - lead) return {};
        auto wait = (std::min)({hold.releaseUs - now, interval - charge, RepairAgeUs - lead - (now - received)});
        const auto elapsed = now - m_LastFlip + wait;
        const auto limit = 2 * period - lead;
        // Advance an isolated slow submission only on a qualified early-flip
        // path with three adjacent matches ending at the latest submission.
        if (m_StillEarly && lastSubmit == m_Submit && m_Gaps[2] && elapsed > limit &&
                elapsed <= 2 * period + 2 * lead &&
                (m_Gaps[0] < limit) + (m_Gaps[1] < limit) + (m_Gaps[2] < limit) >= 2)
            wait -= (std::min)({wait, lead, elapsed - limit + lead / 4});
        if (!wait) return {};
        const auto tail = hold.fineUs ? hold.fineUs : std::min<uint64_t>(500, period / 16);
        return {now + wait, (std::min)(wait, tail)};
    }

private:
    uint64_t m_Gaps[3]{};
    unsigned m_Early = 0;
    bool m_StillEarly = false;
    uint64_t m_LastFrame = 0, m_LastFlip = 0, m_Submit = 0, m_Upload = 0;
    int64_t m_AdjustUs = 0;
};

} // namespace Vrr13
