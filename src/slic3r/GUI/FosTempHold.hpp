#pragma once

#include <memory>

namespace Slic3r {
namespace Gateway { class GatewayService; }
namespace GUI {

// FOS: on the Snapmaker U1 the print's G-code re-sets every head's target at each tool change, so a
// temperature set on the touchscreen or the Device page only lasts until that head prints again. This
// watcher keeps such a manual change for the rest of the print. A target change is the print's when the
// part of the file the printer just read has a matching temperature command for that head; any other
// change on a printing head (after layer 1 starts) is the user's and is held, then re-applied whenever the
// print heats the head again. Setting the head below 180 C, or back to the print's temperature, releases
// it; holds end with the print.
class FosTempHold
{
public:
    // Starts the watcher once per app run (later calls only switch it to `gateway`, e.g. after the GUI is
    // recreated). Disabled with app config "fos_hold_manual_temps" = 0.
    static void start(std::shared_ptr<Gateway::GatewayService> gateway);
    // Ends the watcher thread (app exit); waits up to 3 s for it.
    static void stop();
};

} // namespace GUI
} // namespace Slic3r
