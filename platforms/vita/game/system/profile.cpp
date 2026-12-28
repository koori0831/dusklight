#include <vita/profile.hpp>

#include <psp2/kernel/processmgr.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>
#include <string>
#include <vector>

#include "../gx/drawing_thread.hpp"
#include "dusk/logging.h"

#define PROCS_DUMP_NAMES 1
#include "f_pc/f_pc_name.h"

namespace vita::profile {
namespace {

constexpr uint32_t Processes = 1024, ReportPeriod = 300, MeasuredPeriod = 8, MostLines = 24;

Site s_rest{"rest"};
Site* s_sites = nullptr;  // all that were used
Site* s_current = &s_rest;
uint64_t s_last = 0;
std::array<Site, Processes * 2> s_processes{};  // first for the logic, then for the drawing

std::atomic<uint32_t> s_discBytes{0}, s_discTime{0}, s_discReads{0};

/** The time since the last switch belongs to the zone that ends or is interrupted. */
void switch_to(Site& site) noexcept {
    const uint64_t now = sceKernelGetProcessTimeWide();
    s_current->time += uint32_t(now - s_last);
    s_last = now;
    s_current = &site;
}

}  // namespace

bool g_measures = false;
constinit std::atomic<const Site*> g_now{nullptr};

std::string site_name(const Site* site) {
    if (site == nullptr) {
        return s_rest.name;
    }
    if (site->name != nullptr) {
        return site->name;
    }
    const auto index = uint32_t(site - s_processes.data());
    const char* const name = GetProcName(index % Processes);
    return fmt::format("{}{}", index < Processes ? "" : "drawing of ", name != nullptr ? name : "?");
}

Site* Zone::enter(Site& site) noexcept {
    Site* const outer = s_current;
    if (!site.listed) {
        site.listed = true;
        site.next = s_sites;
        s_sites = &site;
    }
    site.calls++;
    switch_to(site);
    if (site.name != nullptr) {
        gx::start_part(site.name);
    }
    return outer;
}

void Zone::leave(Site& outer) noexcept {
    const bool named = s_current->name != nullptr;
    switch_to(outer);
    if (named) {
        gx::start_part(outer.name != nullptr ? outer.name : s_rest.name);
    }
}

Site& process_site(int number, bool draws) noexcept {
    return s_processes[uint32_t(number) % Processes + (draws ? Processes : 0)];
}

DiscRead::DiscRead() noexcept : mStart(sceKernelGetProcessTimeWide()) {
    s_discReads.fetch_add(1, std::memory_order_relaxed);
}

DiscRead::~DiscRead() {
    s_discReads.fetch_sub(1, std::memory_order_relaxed);
    s_discBytes.fetch_add(mBytes, std::memory_order_relaxed);
    s_discTime.fetch_add(uint32_t(sceKernelGetProcessTimeWide() - mStart), std::memory_order_relaxed);
}

bool reads_disc() noexcept { return s_discReads.load(std::memory_order_relaxed) != 0; }

void count_frame() {
    static uint32_t frames = 0, measured = 0;
    if (g_measures) {
        switch_to(s_rest);
        gx::start_part(nullptr);
        measured++;
    }
    frames++;
    g_measures = frames % MeasuredPeriod == 0;
    if (g_measures) {
        s_last = sceKernelGetProcessTimeWide();
        gx::start_part(s_rest.name);
    }
    if (frames < ReportPeriod) {
        return;
    }
    std::vector<Site*> sites{&s_rest};
    for (Site* site = s_sites; site != nullptr; site = site->next) {
        if (site->calls != 0) {
            sites.push_back(site);
        }
    }
    std::sort(sites.begin(), sites.end(), [](const Site* a, const Site* b) { return a->time > b->time; });
    std::string text;
    for (size_t i = 0; i < std::min<size_t>(sites.size(), MostLines); i++) {
        fmt::format_to(std::back_inserter(text), "{}{} {:.2f}", i == 0 ? "" : ", ", site_name(sites[i]), float(sites[i]->time) / float(std::max(measured, 1u)) / 1000);
    }
    DuskLog.info("ms per frame: {}", text);
    if (const uint32_t bytes = s_discBytes.exchange(0); bytes != 0) {
        DuskLog.info("read {} KiB from the disc image in {} ms", bytes / 1024, s_discTime.exchange(0) / 1000);
    }
    for (Site* site : sites) {
        site->time = site->calls = 0;
    }
    frames = measured = 0;
}

}  // namespace vita::profile
