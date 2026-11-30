#include "FosTempHold.hpp"

#include "GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "slic3r/Utils/GatewayService.hpp"
#include "slic3r/Utils/Http.hpp"

#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace Slic3r {
namespace GUI {

namespace {

using json = nlohmann::json;

constexpr int    kHeads      = 4;
constexpr double kMinActive  = 180.;   // below: standby / cooldown / prep targets (70-170 C on the U1)
constexpr double kMaxTemp    = 300.;
constexpr double kTolerance  = 0.5;
// File bytes beyond the two polled positions: the cache's position and targets are not updated at the
// same instant. Kept small: a wider window catches the print's next or previous M104 for the same value,
// and the user's own change back to the print's temperature would be credited to the print.
constexpr long   kSlack      = 8192;
constexpr long   kMaxWindow  = 2097152; // larger gaps (app asleep, gateway down) are not attributed
constexpr int    kMaxRetries = 3;

std::mutex                             g_mutex;
std::weak_ptr<Gateway::GatewayService> g_gateway;
std::atomic<bool>                      g_stop{false};
std::atomic<bool>                      g_running{false};

std::shared_ptr<Gateway::GatewayService> current_gateway()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_gateway.lock();
}

const char *heater_name(int head) { return head == 0 ? "extruder" : head == 1 ? "extruder1" : head == 2 ? "extruder2" : "extruder3"; }

const json *child(const json &obj, const char *key)
{
    if (!obj.is_object())
        return nullptr;
    const auto it = obj.find(key);
    return it == obj.end() || it->is_null() ? nullptr : &*it;
}
std::string child_string(const json &obj, const char *key)
{
    const json *v = child(obj, key);
    return v != nullptr && v->is_string() ? v->get<std::string>() : std::string();
}
std::optional<double> child_number(const json &obj, const char *key)
{
    const json *v = child(obj, key);
    return v != nullptr && v->is_number() ? std::optional<double>(v->get<double>()) : std::nullopt;
}
bool child_true(const json &obj, const char *key)
{
    const json *v = child(obj, key);
    return v != nullptr && ((v->is_boolean() && v->get<bool>()) || (v->is_number() && v->get<double>() != 0.));
}

// A nozzle temperature command in the print file. `heads` empty = any head (M104 without T and no tool
// change seen before it in the window).
struct FileSet
{
    double           target;
    std::vector<int> heads;
    bool             parked = false; // ooze-prevention standby (Orca tags it ";cooldown"): never restored over
};

// Tool T<n> prints on head extruder_map_table[n] (n itself when the table has no entry for it).
std::vector<int> heads_for_tool(int tool, const json *map)
{
    if (map != nullptr && map->is_array() && tool >= 0 && size_t(tool) < map->size() && (*map)[tool].is_number_integer())
        return {(*map)[tool].get<int>()};
    return {tool};
}

std::vector<FileSet> parse_sets(const std::string &text, bool skip_first_line, const json *map)
{
    std::vector<FileSet> out;
    std::optional<int>   tool;
    std::istringstream   in(text);
    std::string          line;
    if (skip_first_line)
        std::getline(in, line);
    while (std::getline(in, line)) {
        const bool parked = line.find("cooldown") != std::string::npos;
        line = line.substr(0, line.find(';'));
        std::istringstream       words(line);
        std::vector<std::string> w;
        for (std::string s; words >> s;)
            w.push_back(s);
        if (w.empty())
            continue;
        if (w.size() == 1 && w[0].size() > 1 && (w[0][0] == 'T' || w[0][0] == 't') &&
            std::all_of(w[0].begin() + 1, w[0].end(), [](char c) { return c >= '0' && c <= '9'; })) {
            tool = std::atoi(w[0].c_str() + 1);
            continue;
        }
        if (w[0] == "M104" || w[0] == "M109") {
            std::optional<double> s;
            std::optional<int>    t;
            for (size_t i = 1; i < w.size(); ++i)
                if (w[i].size() > 1 && (w[i][0] == 'S' || w[i][0] == 's'))
                    s = std::atof(w[i].c_str() + 1);
                else if (w[i].size() > 1 && (w[i][0] == 'T' || w[i][0] == 't'))
                    t = std::atoi(w[i].c_str() + 1);
            if (!s)
                continue;
            if (t)
                out.push_back({*s, heads_for_tool(*t, map), parked});
            else
                out.push_back({*s, tool ? heads_for_tool(*tool, map) : std::vector<int>{}, parked});
        } else if (w[0] == "SET_HEATER_TEMPERATURE") {
            std::optional<double> target;
            int                   head = -1;
            for (size_t i = 1; i < w.size(); ++i) {
                if (w[i].rfind("HEATER=extruder", 0) == 0) {
                    const std::string n = w[i].substr(15);
                    head                = n.empty() ? 0 : std::atoi(n.c_str());
                } else if (w[i].rfind("TARGET=", 0) == 0)
                    target = std::atof(w[i].c_str() + 7);
            }
            if (target && head >= 0)
                out.push_back({*target, {head}, parked});
        }
    }
    return out;
}

// Bytes [from, to] of the printing file, or nullopt.
std::optional<std::string> fetch_range(const std::string &ip, const std::string &filename, long from, long to)
{
    std::string path;
    for (size_t start = 0; start <= filename.size();) {
        const size_t slash = filename.find('/', start);
        path += (path.empty() ? "" : "/") + Http::url_encode(filename.substr(start, slash == std::string::npos ? std::string::npos : slash - start));
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    std::optional<std::string> out;
    Http::get("http://" + ip + ":7125/server/files/gcodes/" + path)
        .header("Range", "bytes=" + std::to_string(from) + "-" + std::to_string(to))
        .size_limit(2 * kMaxWindow)
        .timeout_connect(3)
        .timeout_max(10)
        .on_progress([](Http::Progress, bool &cancel) { cancel = g_stop.load(); })
        .on_complete([&](std::string body, unsigned status) {
            if (status == 206)
                out = std::move(body);
            else if (status == 200 && size_t(from) < body.size()) // range covers the whole (small) file
                out = body.substr(size_t(from), size_t(to - from + 1));
        })
        .on_error([&](std::string, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: cannot read " << filename << " (" << status << " " << error << ")";
        })
        .perform_sync();
    return out;
}

struct HeadState
{
    std::optional<double> last;           // last seen target
    bool                  armed = false;  // the print has set this head to a printing temperature
    std::optional<double> hold;           // the user's temperature
    std::optional<double> replaced;       // the print's temperature the hold last replaced
    bool                  restore = false; // the print overwrote the hold; re-apply it
    double                restore_from = 0.; // the target that triggered `restore`; anything else is re-judged
    bool                  lag_restore = false; // `restore` is a retry right after a restore (does not extend the window)
    bool                  parked  = false; // the print parked this head (;cooldown) and has not heated it since
    bool                  hot_change_in_pause = false; // a hot target other than the pre-pause one was seen while paused
    int                   tries   = 0;
    std::chrono::steady_clock::time_point next_try;
    std::chrono::steady_clock::time_point restored_at; // when the last restore's snapshot was taken

    void schedule(double from, bool lag = false)
    {
        restore      = true;
        restore_from = from;
        lag_restore  = lag;
        tries        = 0;
        next_try     = std::chrono::steady_clock::now();
    }
};

void run()
{
    using namespace std::chrono;
    std::string                   filename;
    std::optional<long>           prev_pos;
    std::array<HeadState, kHeads> heads;
    steady_clock::time_point      fetch_retry_at;
    bool                          was_paused = false;

    auto reset = [&]() {
        filename.clear();
        prev_pos.reset();
        heads          = {};
        was_paused     = false;
        fetch_retry_at = {};
    };

    while (!g_stop.load()) {
        for (int i = 0; i < 8 && !g_stop.load(); ++i)
            std::this_thread::sleep_for(milliseconds(250));
        if (g_stop.load())
            break;
        try {
            // Holds survive gateway blips and the printer's DHCP moves; they end with the print, a new
            // file, or the same file starting over.
            const std::shared_ptr<Gateway::GatewayService> gateway = current_gateway();
            if (!gateway || !gateway->is_connected())
                continue;
            const Gateway::GatewayService::ApiResult snapshot = gateway->get_device();
            if (snapshot.error)
                continue;
            const steady_clock::time_point snapshot_time = steady_clock::now();
            const json *data = child(snapshot.value, "data");
            if (data == nullptr)
                data = &snapshot.value;
            const json *connection = child(*data, "connection");
            const json *objects    = child(*data, "objects");
            if (connection == nullptr || objects == nullptr || !child_true(*connection, "connected"))
                continue; // printer link down: keep the holds
            const json       *stats = child(*objects, "print_stats");
            const std::string state = stats != nullptr ? child_string(*stats, "state") : std::string();
            const std::string ip    = child_string(*connection, "ip");
            const std::string name  = stats != nullptr ? child_string(*stats, "filename") : std::string();
            if (state != "printing" && state != "paused") {
                if (!filename.empty())
                    BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: print ended, manual head temperatures released";
                reset();
                continue;
            }
            const json *task = child(*objects, "print_task_config");
            const json *map  = task != nullptr ? child(*task, "extruder_map_table") : nullptr;
            const json *sd   = child(*objects, "virtual_sdcard");
            const std::optional<double> pos = sd != nullptr ? child_number(*sd, "file_position") : std::nullopt;
            if (ip.empty() || name.empty() || map == nullptr || !pos) // map table: Snapmaker U1 only
                continue;
            const long cur_pos = long(*pos);
            if (name != filename || (prev_pos && cur_pos < *prev_pos)) {
                if (name == filename)
                    BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: " << name << " started over, manual head temperatures released";
                reset();
                filename = name;
                BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: watching " << name;
            }
            const json *info    = child(*stats, "info");
            const auto  layer   = info != nullptr ? child_number(*info, "current_layer") : std::nullopt;
            const bool  started = layer && *layer >= 1; // the printer's start macros heat heads on their own

            std::array<std::optional<double>, kHeads> targets;
            bool                                      any_change = false;
            for (int h = 0; h < kHeads; ++h) {
                const json *heater = child(*objects, heater_name(h));
                targets[h]         = heater != nullptr ? child_number(*heater, "target") : std::nullopt;
                if (targets[h] && heads[h].last && std::abs(*heads[h].last - *targets[h]) >= kTolerance)
                    any_change = true;
            }

            // Paused: purges, macros, idle timeouts and user tweaks are neither held, released nor restored
            // over. On resume the heads are re-baselined and holds put back.
            if (state != "printing") {
                was_paused = true;
                prev_pos   = cur_pos;
                for (int h = 0; h < kHeads; ++h)
                    if (targets[h] && *targets[h] >= kMinActive && heads[h].last && std::abs(*targets[h] - *heads[h].last) >= kTolerance)
                        heads[h].hot_change_in_pause = true;
                continue;
            }
            if (was_paused) {
                was_paused = false;
                any_change = false;
                for (int h = 0; h < kHeads; ++h) {
                    if (!targets[h])
                        continue;
                    HeadState &hs = heads[h];
                    hs.last       = targets[h];
                    const bool changed_in_pause = hs.hot_change_in_pause;
                    hs.hot_change_in_pause      = false;
                    if (!hs.hold || std::abs(*targets[h] - *hs.hold) < kTolerance)
                        continue;
                    const double t          = *targets[h];
                    const bool   at_replaced = hs.replaced && std::abs(t - *hs.replaced) < kTolerance;
                    hs.restore              = false;
                    if (!changed_in_pause && at_replaced) {
                        // The resume put the print's temperature back: re-apply the hold (not on parked heads).
                        if (!hs.parked) {
                            hs.schedule(t);
                            hs.restored_at = snapshot_time;
                        }
                    } else if (changed_in_pause && at_replaced) {
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: head " << h + 1 << " set to the print's " << t << " C during the pause, hold released";
                        hs.hold.reset();
                    } else if (changed_in_pause && t >= kMinActive && t <= kMaxTemp) {
                        // Set during the pause (e.g. for a new spool): that is the hold from now on.
                        hs.hold   = t;
                        hs.parked = false;
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: head " << h + 1 << " set to " << t << " C during the pause, holding that";
                    }
                    // Otherwise (cooled by an idle timeout, not reheated yet): the hold stays and is
                    // re-applied when the print heats the head again.
                }
            }

            // What the print itself set between the previous poll and now. When the file cannot be read
            // (or is backing off), the change is attributed later: prev_pos and the last targets stay.
            std::optional<std::vector<FileSet>> sets;
            bool                                deferred = false;
            if (any_change && prev_pos) {
                const long from = std::max(0L, std::min(*prev_pos, cur_pos) - kSlack);
                const long to   = std::max(*prev_pos, cur_pos) + kSlack;
                if (to - from <= kMaxWindow) {
                    std::optional<std::string> text;
                    if (steady_clock::now() >= fetch_retry_at && (text = fetch_range(ip, name, from, to)))
                        sets = parse_sets(*text, from > 0, map);
                    else {
                        if (steady_clock::now() >= fetch_retry_at)
                            fetch_retry_at = steady_clock::now() + seconds(10);
                        deferred = true;
                    }
                }
            }
            enum class Source { User, Print, Parked };
            auto source = [&](int h, double t) {
                Source out = Source::User;
                for (const FileSet &s : *sets)
                    if (std::abs(s.target - t) < kTolerance && (s.heads.empty() || std::find(s.heads.begin(), s.heads.end(), h) != s.heads.end()))
                        out = s.parked ? Source::Parked : Source::Print;
                return out;
            };

            for (int h = 0; h < kHeads; ++h) {
                if (!targets[h])
                    continue;
                HeadState                  &hs       = heads[h];
                const double                target   = *targets[h];
                const std::optional<double> previous = hs.last;
                const Source                src      = sets ? source(h, target) : Source::User;
                // A pending restore is for the value that triggered it; any other reading cancels it
                // (only a newly attributed print command schedules it again).
                if (hs.restore && std::abs(target - hs.restore_from) >= kTolerance)
                    hs.restore = false;
                if (!deferred)
                    hs.last = target;
                if (deferred || !previous || std::abs(*previous - target) < kTolerance || !sets) {
                    // unchanged, or a change that cannot be attributed yet (first poll, gap, file unreadable)
                } else if (src == Source::Parked) {
                    hs.restore = false; // ooze-prevention standby: leave it until the print heats it again
                    hs.parked  = true;
                } else if (src == Source::Print) {
                    if (target >= kMinActive) {
                        hs.armed  = true;
                        hs.parked = false;
                        if (hs.hold && std::abs(target - *hs.hold) >= kTolerance) {
                            hs.replaced = target;
                            hs.schedule(target);
                        }
                    } else {
                        hs.restore = false; // cooled by the print: leave it until it heats again
                        hs.parked  = true;
                    }
                } else if (hs.hold && std::abs(target - *hs.hold) < kTolerance) {
                    hs.restore = false; // our own restore (or the user re-entering the hold)
                } else if (hs.hold) {
                    // Not from the print file: the touchscreen or the Device page.
                    if (target < kMinActive) {
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: head " << h + 1 << " set to " << target << " C, hold released";
                        hs.hold.reset();
                        hs.restore = false;
                    } else if (hs.replaced && std::abs(target - *hs.replaced) < kTolerance &&
                               snapshot_time - hs.restored_at < seconds(6)) {
                        // Right after a restore: the cache still lags, or the print's second M104 of the
                        // tool change landed outside this window. Not the user; restore again (once: a lag
                        // restore does not extend the window).
                        hs.schedule(target, true);
                    } else if (hs.replaced && std::abs(target - *hs.replaced) < kTolerance) {
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: head " << h + 1 << " set back to the print's " << target << " C, hold released";
                        hs.hold.reset();
                        hs.restore = false;
                    } else if (target <= kMaxTemp) {
                        hs.hold    = target;
                        hs.restore = false;
                        hs.parked  = false;
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: head " << h + 1 << " hold changed to " << target << " C";
                    }
                } else if (started && hs.armed && *previous >= kMinActive && target >= kMinActive && target <= kMaxTemp) {
                    hs.hold     = target;
                    hs.replaced = *previous;
                    hs.parked   = false;
                    BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: head " << h + 1 << " manually set to " << target
                                               << " C, holding it for this print";
                }

                // Only while the head still shows the value that triggered the restore: a later change
                // (possibly the user's, not yet attributed) is judged first.
                // Judged from this poll's snapshot: after slow requests for other heads it is re-judged instead.
                if (hs.hold && hs.restore && std::abs(target - hs.restore_from) < kTolerance &&
                    std::abs(target - *hs.hold) >= kTolerance && steady_clock::now() >= hs.next_try &&
                    steady_clock::now() - snapshot_time < seconds(3)) {
                    std::ostringstream script;
                    script << "SET_HEATER_TEMPERATURE HEATER=" << heater_name(h) << " TARGET=" << *hs.hold;
                    const auto result = gateway->request_sync("printer.gcode.script", {{"script", script.str()}}, seconds(5));
                    if (!result.error) {
                        // The print may overwrite this within the same tool change (preheat M104, then
                        // M104 again after T<n>); the next poll then sees that as a change and restores again.
                        hs.restore = false;
                        hs.last    = *hs.hold;
                        if (!hs.lag_restore)
                            hs.restored_at = steady_clock::now(); // the cache can lag the command, not the poll
                        hs.lag_restore = false;
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: print set head " << h + 1 << " to " << target << " C; restored "
                                                   << *hs.hold << " C";
                    } else if (++hs.tries >= kMaxRetries) {
                        hs.restore = false;
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: cannot restore head " << h + 1 << " (" << result.error.message << "), giving up";
                    } else
                        hs.next_try = steady_clock::now() + seconds(5);
                }
            }
            if (!deferred)
                prev_pos = cur_pos;
        } catch (const std::exception &e) {
            BOOST_LOG_TRIVIAL(warning) << "[FOS] temp-hold: " << e.what();
        }
    }
}

} // namespace

void FosTempHold::start(std::shared_ptr<Gateway::GatewayService> gateway)
{
    static bool started = false;
    if (!gateway)
        return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_gateway = gateway;
    }
    AppConfig *cfg = wxGetApp().app_config;
    if (started || (cfg != nullptr && cfg->has("fos_hold_manual_temps") && !cfg->get_bool("fos_hold_manual_temps")))
        return;
    started = true;
    g_running.store(true);
    std::thread([] {
        run();
        g_running.store(false);
    }).detach();
}

void FosTempHold::stop()
{
    g_stop.store(true);
    for (int i = 0; i < 60 && g_running.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

} // namespace GUI
} // namespace Slic3r
