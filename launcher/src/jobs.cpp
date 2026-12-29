// SPDX-License-Identifier: GPL-3.0-or-later
#include "jobs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "host.h"

double now_seconds() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return double(t.tv_sec) + double(t.tv_nsec) * 1e-9;
}

namespace {
std::string time_left(double seconds) {
    if (seconds < 60) return "less than a minute left";
    const int m = int(std::lround(seconds / 60));
    return "about " + std::to_string(m) + (m == 1 ? " minute left" : " minutes left");
}

}  // namespace

Jobs::~Jobs() {
    stop();
    if (m_thread.joinable()) m_thread.join();
}

void Jobs::start(std::string kind, std::string title, std::vector<Step> steps) {
    if (m_busy || steps.empty()) return;
    if (m_thread.joinable()) m_thread.join();
    {
        const std::scoped_lock hold(m_lock);
        m_view = {};
        m_view.state = JobView::State::Running;
        m_view.kind = std::move(kind);
        m_view.title = std::move(title);
        m_view.steps = int(steps.size());
        m_lines.clear();
        m_began = now_seconds();
    }
    m_cancel = 0;
    m_final = false;
    m_busy = true;
    m_thread = std::thread([this, steps = std::move(steps)]() mutable { run(std::move(steps)); });
}

void Jobs::stop() {
    const std::scoped_lock hold(m_lock);
    if (!m_final) m_cancel = 1;
}

JobView Jobs::view() const {
    const std::scoped_lock hold(m_lock);
    JobView out = m_view;
    out.lines.assign(m_lines.begin(), m_lines.end());
    if (out.state == JobView::State::Running) out.seconds = now_seconds() - m_began;
    return out;
}

void Jobs::forget() {
    const std::scoped_lock hold(m_lock);
    if (!m_busy) m_view = {};
}

void Jobs::count(double done, double total, const std::string& note) {  // with the lock held
    m_view.percent = total > 0 ? std::fmin(100, done / total * 100) : -1;
    m_view.note = note;
    const double now = now_seconds();
    if (m_first_done < 0 || done < m_first_done) { m_first_done = done; m_first_at = now; m_view.left.clear(); }
    // Never a guess from one item (progress.ts, timeLeft).
    const double items = done - m_first_done, spent = now - m_first_at;
    m_view.left = spent >= 5 && done < total && (total <= 60 ? items >= 2 : items > total / 50) ? time_left(spent / items * (total - done)) : "";
}

void Jobs::line(const char* raw) {
    if (constexpr std::string_view copied = "launcher-copied: "; std::strncmp(raw, copied.data(), copied.size()) == 0) {
        const std::scoped_lock hold(m_lock);
        if (m_total) { const std::uint64_t n = std::min(std::strtoull(raw + copied.size(), nullptr, 10) + 0ull, m_total + 0ull); count(double(n), double(m_total), size_text(n) + " of " + size_text(m_total)); }
        return;
    }
    // install.cpp: how much there is to write, and that it now puts the files in their place
    if (unsigned long long n = 0; std::sscanf(raw, "launcher-total: %llu", &n) == 1) { const std::scoped_lock hold(m_lock); m_total = n; return; }
    if (std::strncmp(raw, "launcher-point-of-no-return", 27) == 0) {
        const std::scoped_lock hold(m_lock);
        if (!m_cancel) m_view.final = m_final = true;
        m_view.phase = "Putting the new version in place";
        m_view.percent = -1;
        m_view.note = "Leave the PS5 on";
        m_view.left.clear();
        return;
    }
    host_log(raw);
    std::string text = raw;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    const std::scoped_lock hold(m_lock);
    if (text.find_first_not_of(" \t") == std::string::npos) return;
    m_lines.push_back(text);
    while (m_lines.size() > 200) m_lines.pop_front();
}

void Jobs::run(std::vector<Step> steps) {
    int status = 0;
    std::string error;
    for (std::size_t i = 0; i < steps.size() && !status && !m_cancel; i++) {
        const Step& s = steps[i];
        {
            const std::scoped_lock hold(m_lock);
            m_view.phase = s.phase;
            m_view.step = int(i) + 1;
            m_view.percent = -1;
            m_view.note.clear();
            m_view.left.clear();
            m_first_done = -1;
            m_total = s.to;
        }
        host_log(("== " + s.phase).c_str());
        status = s.run([this](const std::string& text) { line(text.c_str()); }, [this] { return !m_cancel; });
    }
    {
        const std::scoped_lock hold(m_lock);
        m_view.seconds = now_seconds() - m_began;
        if (m_cancel) m_view.state = JobView::State::Stopped;
        else if (status) {
            m_view.state = JobView::State::Failed;
            for (const std::string& l : m_lines) if (l.compare(0, 7, "error: ") == 0) error = l.substr(7);
            if (error.empty()) error = m_lines.empty() ? "It ended with status " + std::to_string(status) + "." : m_lines.back();
            m_view.error = error;
        } else m_view.state = JobView::State::Done;
        host_log(("== job " + m_view.kind + ": status " + std::to_string(status) + (m_cancel ? ", stopped" : "")).c_str());
    }
    m_busy = false;
    m_ended++;
}
