// Work that takes a while, a chain of steps on a thread of its own. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "library.h"

struct Step {
    std::string phase;     // in a player's words
    std::uint64_t to = 0;  // how many bytes it is about
    // Its status, 0 for good; what it says goes to `line`.
    std::function<int(const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on)> run;
};

struct JobView {
    enum class State { None, Running, Done, Failed, Stopped };
    State state = State::None;
    std::string kind, title, phase, note, left;  // "12 of 40 MB"; "about 4 minutes left"
    int step = 0, steps = 0;
    double percent = -1;               // -1: no count
    double seconds = 0;                // running for, or how long it took
    std::string error;
    bool final = false;                // it cannot be stopped any more
    Strings lines;                     // the last ones
};

class Jobs {
public:
    ~Jobs();
    bool busy() const { return m_busy; }
    void start(std::string kind, std::string title, std::vector<Step> steps);
    void stop();
    JobView view() const;
    void forget();  // a finished one's result is no longer shown
    int ended() const { return m_ended; }

private:
    void run(std::vector<Step> steps);
    void line(const char* text);
    void count(double done, double total, const std::string& note);
    mutable std::mutex m_lock;
    JobView m_view;
    std::deque<std::string> m_lines;
    std::uint64_t m_total = 0;
    double m_began = 0, m_first_at = 0, m_first_done = -1;
    std::thread m_thread;
    std::atomic<bool> m_busy{false};
    std::atomic<int> m_ended{0};
    volatile int m_cancel = 0;
    bool m_final = false;  // from here on it may not stop half way
};

double now_seconds();
