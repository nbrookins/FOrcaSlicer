#include "PrinterWebView.hpp"

#include "I18N.hpp"
#include "slic3r/GUI/PrinterWebView.hpp"
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "common_func/common_func.hpp"
#include "FosTempHold.hpp"
#include "FosReconnect.hpp"

#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/toolbar.h>
#include <wx/textdlg.h>

#include <slic3r/GUI/Widgets/WebView.hpp>
#include <wx/webview.h>
#include "slic3r/GUI/SSWCP.hpp"
#include "app_common/SentryWrapper.hpp"
#include "slic3r/Utils/GatewayService.hpp"

#include <algorithm>

#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <thread>
#include <utility>
#include <vector>

#ifdef __APPLE__
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using json = nlohmann::json;

namespace pt = boost::property_tree;

namespace Slic3r {
namespace GUI {

PrinterWebView::PrinterWebView(wxWindow *parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize)
 {

    wxBoxSizer* topsizer = new wxBoxSizer(wxVERTICAL);

    // Load the real URL only in load_url(). Creating with Flutter here races the later
    // missing_connection / path=2 LoadURL and cancels the in-flight document (-999).
    m_browser = WebView::CreateWebView(this, "about:blank");
    if (m_browser == nullptr) {
        wxLogError("Could not init m_browser");
        return;
    }

    // Panel bind so WebViewWebKit's navigation gate (also on the webview) still sees LOADED/ERROR.
    Bind(wxEVT_WEBVIEW_ERROR, &PrinterWebView::OnError, this, m_browser->GetId());
    Bind(wxEVT_WEBVIEW_LOADED, &PrinterWebView::OnLoaded, this, m_browser->GetId());
    m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &PrinterWebView::OnScriptMessage, this, m_browser->GetId());

    SetSizer(topsizer);

    topsizer->Add(m_browser, wxSizerFlags().Expand().Proportion(1));

    update_mode();

    //Zoom
    m_zoomFactor = 100;

    //Connect the idle events
    Bind(wxEVT_CLOSE_WINDOW, &PrinterWebView::OnClose, this);

    // The 1.8.x device page never reports LOADED for its own URL, so auto-connect is also
    // started from load_url() on a timer; the script itself polls until the page is ready.
    m_fos_autoconnect_timer.SetOwner(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { AutoConnectSavedDevice(); }, m_fos_autoconnect_timer.GetId());

 }

PrinterWebView::~PrinterWebView()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " Start";
    m_fos_alive->store(false);
    m_fos_autoconnect_timer.Stop();
    SetEvtHandlerEnabled(false);
    SSWCP::on_webview_delete(m_browser);

    wxGetApp().fltviews().remove_printer_view(this);

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " End";
}


void PrinterWebView::load_url(wxString& url, wxString apikey)
{
    if (m_browser == nullptr)
        return;
    m_apikey = apikey;
    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [webview] [navigation_requested] view=device url=" << url.ToUTF8().data();

    if (wxGetApp().is_gateway_url(url)) {
        wxGetApp().fltviews().add_printer_view(this, url, apikey);
    } else {
        wxGetApp().fltviews().remove_printer_view(this);
    }

    m_browser->Show();
    WebView::LoadUrl(m_browser, url);
    m_fos_requested_url = url;
    // Gateway (U1) pages only: other printers' web UIs (print_host) must not connect the saved U1.
    // Each of these runs once per app start.
    if (wxGetApp().is_gateway_url(url) || url.find("/web/flutter_web/") != wxString::npos) {
#ifdef __APPLE__
        StartAutoConnectWhenLanReachable();
#else
        if (!m_fos_autoconnect_timer.IsRunning())
            m_fos_autoconnect_timer.StartOnce(4000);
#endif
        FosTempHold::start(wxGetApp().gateway_service());
        FosReconnect::start(wxGetApp().gateway_service());
    }

    UpdateState();
}

void PrinterWebView::reload()
{
    m_browser->Reload();
}

bool PrinterWebView::isSnapmakerPage()
{
    if (m_browser == nullptr)
        return false;
    auto url = m_browser->GetCurrentURL();
    return wxGetApp().is_gateway_url(url);
}

bool PrinterWebView::is_u1_device_page()
{
    if (m_browser == nullptr)
        return false;
    auto url = m_browser->GetCurrentURL();
    return url.find("flutter_web") != std::string::npos &&
           (url.find("path=2") != std::string::npos || url.find("/device_control") != std::string::npos);
}

void PrinterWebView::sendMessage(const std::string& msg) {
    WebView::RunScript(m_browser, msg);
}

void PrinterWebView::update_mode()
{
    // m_browser->EnableAccessToDevTools(wxGetApp().app_config->get_bool("developer_mode"));
    m_browser->EnableAccessToDevTools(true);
}

/**
 * Method that retrieves the current state from the web control and updates the
 * GUI the reflect this current state.
 */
void PrinterWebView::UpdateState() {
  // SetTitle(m_browser->GetCurrentTitle());

}

void PrinterWebView::OnClose(wxCloseEvent& evt)
{
    this->Hide();
}

void PrinterWebView::SendAPIKey()
{
    if (m_apikey.IsEmpty())
        return;

    // Re-inject on every document load (e.g. context-menu Reload). Idempotent
    // JS-level marker avoids stacking fetch/XHR wrappers if LOADED fires more than once.
    wxString script = wxString::Format(R"(
    (function() {
        if (window.__sm_apikey_hooked) return;
        window.__sm_apikey_hooked = true;
        var apiKey = '%s';
        // Override fetch to inject X-API-Key header
        if (window.fetch) {
            var originalFetch = window.fetch;
            window.fetch = function(input, init) {
                init = init || {};
                init.headers = init.headers || {};
                if (!init.headers['X-API-Key']) {
                    init.headers['X-API-Key'] = apiKey;
                }
                return originalFetch(input, init);
            };
        }
        // Override XMLHttpRequest to inject X-API-Key header.
        // Preserves prototype chain and static constants for compatibility
        // with libraries that check instanceof or readyState constants.
        var OrigXHR = window.XMLHttpRequest;
        var newXHR = function() {
            var xhr = new OrigXHR();
            var origOpen = xhr.open;
            var headersSet = false;
            xhr.open = function(method, url) {
                origOpen.apply(xhr, arguments);
                if (!headersSet) {
                    xhr.setRequestHeader('X-API-Key', apiKey);
                    headersSet = true;
                }
            };
            return xhr;
        };
        newXHR.prototype = OrigXHR.prototype;
        newXHR.DONE = OrigXHR.DONE;
        newXHR.UNSENT = OrigXHR.UNSENT;
        newXHR.OPENED = OrigXHR.OPENED;
        newXHR.HEADERS_RECEIVED = OrigXHR.HEADERS_RECEIVED;
        newXHR.LOADING = OrigXHR.LOADING;
        window.XMLHttpRequest = newXHR;
    })();
)",
                                       m_apikey);

    // Inject immediately into the current page on all platforms.
    WebView::RunScript(m_browser, script);

#ifndef __WXMAC__
    // On Windows/Linux: also install a persistent user script so the
    // API key is injected at document start on future navigations.
    // AddUserScript works correctly on these platforms (Edge WebView2, WebKitGTK).
    // Do NOT call Reload() — the current page is already handled by RunScript above.
    m_browser->RemoveAllUserScripts();
    m_browser->AddUserScript(script);
#endif
}

void PrinterWebView::OnError(wxWebViewEvent &evt)
{
    evt.Skip();
    auto e = "unknown error";
    switch (evt.GetInt()) {
      case wxWEBVIEW_NAV_ERR_CONNECTION:
        e = "wxWEBVIEW_NAV_ERR_CONNECTION";
        break;
      case wxWEBVIEW_NAV_ERR_CERTIFICATE:
        e = "wxWEBVIEW_NAV_ERR_CERTIFICATE";
        break;
      case wxWEBVIEW_NAV_ERR_AUTH:
        e = "wxWEBVIEW_NAV_ERR_AUTH";
        break;
      case wxWEBVIEW_NAV_ERR_SECURITY:
        e = "wxWEBVIEW_NAV_ERR_SECURITY";
        break;
      case wxWEBVIEW_NAV_ERR_NOT_FOUND:
        e = "wxWEBVIEW_NAV_ERR_NOT_FOUND";
        break;
      case wxWEBVIEW_NAV_ERR_REQUEST:
        e = "wxWEBVIEW_NAV_ERR_REQUEST";
        break;
      case wxWEBVIEW_NAV_ERR_USER_CANCELLED:
        e = "wxWEBVIEW_NAV_ERR_USER_CANCELLED";
        break;
      case wxWEBVIEW_NAV_ERR_OTHER:
        e = "wxWEBVIEW_NAV_ERR_OTHER";
        break;
      }
    BOOST_LOG_TRIVIAL(fatal) << __FUNCTION__<< boost::format(":PrinterWebView error loading page %1% %2% %3% %4%") %evt.GetURL() %evt.GetTarget() %e %evt.GetString();
}

void PrinterWebView::OnLoaded(wxWebViewEvent &evt)
{
    evt.Skip();
    if (evt.GetURL().IsEmpty())
        return;
    if (evt.GetURL() != m_browser->GetCurrentURL())
        return;
    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [webview] [navigation_loaded] view=device url=" << evt.GetURL().ToUTF8().data();
    SendAPIKey();
#ifndef __APPLE__
    if (wxGetApp().is_gateway_url(evt.GetURL()) || evt.GetURL().find("/web/flutter_web/") != wxString::npos)
        AutoConnectSavedDevice();
#endif
}

namespace {
struct FosSavedDevice
{
    std::string name;
    std::string ip;
    std::string sn;
};

// Saved printers from the app config; the device page owns the list but keeps it there.
std::vector<FosSavedDevice> fos_saved_devices(AppConfig &cfg)
{
    std::vector<FosSavedDevice> out;
    try {
        boost::nowide::ifstream in(cfg.config_path());
        json conf = json::parse(in, nullptr, false);
        if (conf.is_object() && conf.contains("devices") && conf["devices"].is_array())
            for (const json &dev : conf["devices"]) {
                if (!dev.is_object() || !dev.contains("dev_name") || !dev["dev_name"].is_string())
                    continue;
                FosSavedDevice d;
                d.name = dev["dev_name"].get<std::string>();
                d.ip   = dev.contains("ip") && dev["ip"].is_string() ? dev["ip"].get<std::string>() : std::string();
                d.sn   = dev.contains("dev_id") && dev["dev_id"].is_string() ? dev["dev_id"].get<std::string>() : std::string();
                if (!d.name.empty())
                    out.push_back(std::move(d));
            }
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: cannot read saved devices: " << e.what();
    }
    return out;
}

#ifdef __APPLE__
// True once macOS lets this app reach `ip` (connected, or actively refused). While Local Network
// access is still unanswered or denied, connect() fails at once with EHOSTUNREACH; a printer that
// is off just times out. The first attempt is also what makes macOS show its permission prompt.
// 1: reachable; 0: timed out (nothing at that address); -1: blocked (Local Network access pending/denied).
int fos_lan_probe(const std::string &ip, int port)
{
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1)
        return 1;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    int err = connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0 ? 0 : errno;
    if (err == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        if (poll(&p, 1, 1500) == 1) {
            socklen_t len = sizeof(err);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
        } else
            err = ETIMEDOUT;
    }
    close(fd);
    return err == 0 || err == ECONNREFUSED ? 1 : err == ETIMEDOUT || err == EHOSTDOWN ? 0 : -1;
}
#endif
} // namespace

// FOS: on macOS the device page reports a just-launched app's printer as "offline" when its first
// LAN access is still waiting on the Local Network prompt. Probe the saved printer first (this also
// raises the prompt at launch) and only tap it once the network actually lets us through.
void PrinterWebView::StartAutoConnectWhenLanReachable()
{
#ifdef __APPLE__
    static bool started = false;
    AppConfig *cfg = wxGetApp().app_config;
    if (started || cfg == nullptr || (cfg->has("fos_auto_connect_device") && !cfg->get_bool("fos_auto_connect_device")))
        return;
    std::vector<std::string> ips;
    for (const FosSavedDevice &dev : fos_saved_devices(*cfg))
        if (!dev.ip.empty() && !dev.sn.empty()) { // the printer AutoConnectSavedDevice() connects
            ips.push_back(dev.ip);
            break;
        }
    started = true;
    if (ips.empty()) {
        m_fos_autoconnect_timer.StartOnce(4000);
        return;
    }
    BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: waiting for LAN access to " << ips.front();
    std::shared_ptr<std::atomic<bool>> alive = m_fos_alive;
    std::thread([this, alive, ips]() {
        using namespace std::chrono;
        // Wait while macOS still blocks LAN access (up to 2 minutes for the user to answer its prompt).
        // A saved address that just times out is probably vacant after a DHCP move: after 20 s of that,
        // the gateway's discovered address is tried.
        const auto start     = steady_clock::now();
        auto       blocked_at = start;
        bool       reachable = false;
        bool       timed_out = false;
        while (!reachable && alive->load() && steady_clock::now() - start < minutes(2)) {
            bool blocked = false;
            for (const std::string &ip : ips) {
                int r = fos_lan_probe(ip, 1884);
                if (r < 0 && timed_out) // a blocked app fails at once every time; after a timeout this is the
                    r = 0;              // OS caching the failed address lookup
                timed_out = timed_out || r == 0;
                reachable = r == 1;
                blocked   = blocked || r < 0;
                if (reachable)
                    break;
            }
            if (blocked)
                blocked_at = steady_clock::now();
            else if (!reachable && steady_clock::now() - blocked_at > seconds(20))
                break;
            if (!reachable)
                std::this_thread::sleep_for(seconds(2));
        }
        if (!alive->load())
            return;
        wxTheApp->CallAfter([this, alive, reachable]() {
            if (!alive->load())
                return;
            if (!reachable)
                BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: saved address not reachable; asking the gateway where the printer is";
            AutoConnectSavedDevice();
        });
    }).detach();
#endif
}

// FOS: the Snapmaker device page never reconnects on its own; once per app start, ask the connection
// gateway to connect the saved LAN printer (the same action.device.connect the page sends when the
// user picks it). The gateway notifies every client, so the page shows the printer as connected.
void PrinterWebView::AutoConnectSavedDevice()
{
    // A freshly started gateway process can get "no route to host" on its first LAN attempts while
    // macOS settles its Local Network decision, so a failed connect is retried a few times.
    constexpr int kMaxAttempts = 6;
    static bool   done         = false;
    static bool   in_flight    = false;
    static int    attempts     = 0;
    static int    generation   = 0; // bumped on every attempt and when auto-connect stops
    if (done)
        return;
    AppConfig *cfg = wxGetApp().app_config;
    if (cfg == nullptr || (cfg->has("fos_auto_connect_device") && !cfg->get_bool("fos_auto_connect_device")))
        return;
    std::shared_ptr<Gateway::GatewayService> gateway = wxGetApp().gateway_service();
    if (!gateway) {
        BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: skipped, connection gateway not running";
        return;
    }
    if (wxGetApp().gateway_device_connected()) {
        done = true;
        ++generation;
        return;
    }
    const std::vector<FosSavedDevice> devices = fos_saved_devices(*cfg);
    auto it = std::find_if(devices.begin(), devices.end(), [](const FosSavedDevice &d) { return !d.sn.empty() && !d.ip.empty(); });
    if (it == devices.end()) {
        BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: skipped, no saved LAN printer in " << cfg->config_path();
        done = true;
        ++generation;
        return;
    }
    // Gateway requests have no timeout of their own; an attempt with no answer after 30 s is abandoned.
    static std::chrono::steady_clock::time_point in_flight_since;
    if (in_flight && std::chrono::steady_clock::now() - in_flight_since < std::chrono::seconds(30))
        return;
    if (attempts >= kMaxAttempts) {
        done = true;
        ++generation;
        BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: no answer after " << attempts << " attempts; leaving it to the user";
        return;
    }
    in_flight       = true;
    in_flight_since = std::chrono::steady_clock::now();
    m_fos_autoconnect_timer.StartOnce(31000); // fires only if the gateway never answers
    ++attempts;
    // Answers to an abandoned attempt arrive late; only the newest attempt may act.
    const int gen = ++generation;

    // DHCP moves the printer; the gateway's discovery knows its current address by serial number.
    // Asked asynchronously: the UI thread must not wait on the gateway.
    const FosSavedDevice               saved = *it;
    std::shared_ptr<std::atomic<bool>> alive = m_fos_alive;
    gateway->request("query.device.list", nlohmann::json::object(), [this, alive, saved, gateway, gen](Gateway::GatewayError error, const nlohmann::json &value) {
        auto str = [](const nlohmann::json &obj, const char *key) {
            const auto v = obj.find(key);
            return v != obj.end() && v->is_string() ? v->get<std::string>() : std::string();
        };
        std::string ip = saved.ip;
        try {
            const auto devices = !error && value.is_object() ? value.find("devices") : value.end();
            if (!error && value.is_object() && devices != value.end() && devices->is_array())
                for (const nlohmann::json &dev : *devices)
                    if (dev.is_object() && str(dev, "sn") == saved.sn && str(dev, "type") == "LAN" && !str(dev, "ip").empty()) {
                        ip = str(dev, "ip");
                        break;
                    }
        } catch (const std::exception &e) {
            BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: bad device list: " << e.what();
        }
        wxTheApp->CallAfter([this, alive, saved, ip, gateway, gen]() {
            if (gen != generation)
                return;
            if (done || wxGetApp().gateway_device_connected()) { // the user (or an earlier attempt) connected meanwhile
                in_flight = false;
                done      = true;
                ++generation;
                return;
            }
            if (!alive->load()) {
                in_flight = false;
                return;
            }
            if (ip != saved.ip)
                BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: " << saved.name << " is now at " << ip << " (saved " << saved.ip << ")";
            BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: connecting " << saved.name << " (" << ip << "), attempt " << attempts;
            const std::string name = saved.name;
            gateway->request("action.device.connect", {{"type", "LAN"}, {"sn", saved.sn}, {"ip", ip}},
                             [this, alive, name, gen](Gateway::GatewayError error, const nlohmann::json &) {
                const bool        failed  = static_cast<bool>(error);
                const std::string message = failed ? error.message : std::string();
                wxTheApp->CallAfter([this, alive, name, failed, message, gen]() {
                    if (gen != generation)
                        return;
                    in_flight = false;
                    if (!alive->load())
                        return;
                    if (!failed) {
                        done = true;
                        ++generation;
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: " << name << " connected";
                    } else if (attempts < kMaxAttempts && !wxGetApp().gateway_device_connected()) {
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: " << name << " failed (" << message << "); retrying in 3 s";
                        m_fos_autoconnect_timer.StartOnce(3000);
                    } else {
                        done = true;
                        ++generation;
                        BOOST_LOG_TRIVIAL(warning) << "[FOS] auto-connect: " << name << " failed: " << message << "; leaving it to the user";
                    }
                });
            });
        });
    });
}

void PrinterWebView::OnScriptMessage(wxWebViewEvent& evt) {
    // BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << evt.GetString().ToUTF8().data();

    // if (wxGetApp().get_mode() == comDevelop)
    //     wxLogMessage("Script message received; value = %s, handler = %s", evt.GetString(), evt.GetMessageHandler());

    // test
    SSWCP::handle_web_message(evt.GetString().ToUTF8().data(), m_browser);
}


} // GUI
} // Slic3r
