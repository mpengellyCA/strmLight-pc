#pragma once

#include "discovery.h"
#include "onecodepairing.h"

namespace StrmQt {

// The decisions behind the setup flow, kept out of the GUI so they can be
// tested: which screen to show for what the search found and what is
// stored, what the chooser lists, and how pairing's states read as two ticks
// (picture, remote) and one line of trouble. Nothing here touches the
// network. A port of FirstRun.java in StrmLight for Android.
namespace FirstRun {

enum class Screen {
    // Looking for StrmQt.
    Searching,
    // The code is shown and both halves are pairing.
    Code,
    // More than one StrmQt answered (or the user is choosing again).
    Choose,
    // Nothing that can stream answered, after a few searches.
    NotFound,
    // Pairing stopped for a reason a code cannot fix.
    Problem,
    // Both halves paired; the stream starts in a moment.
    Connected,
};

// One tick on the code screen: the picture (Sunshine) or the remote (Web Remote).
enum class Step { Waiting, Trouble, Done };

// The one line of trouble the code screen shows.
enum class Trouble { None, WrongCode, LockedOut, Unreachable, Refused };

// What opening the app does.
enum class Launch {
    // Nothing is set up: the setup, not the menu.
    FirstRun,
    // Set up, but the remote is no longer paired: pairing with the stored host.
    PairAgain,
    // Set up: straight to the stream.
    Connect,
    // Set up, with Connect on launch off: the menu.
    Menu,
};

// How many searches come back empty before "Can't find StrmQt". One search
// is three probes over about 2 s, so this is some 7 s of looking.
constexpr int kSearchesBeforeNotFound = 3;
// On "Can't find StrmQt", the network is searched again this often while
// the screen is in front.
constexpr int kQuietSearchMs = 10000;

struct Decision
{
    Screen screen = Screen::Searching;
    // Code: the host to pair with.
    DiscoveredHost pairWith;
    // Searching: search again at once.
    bool searchAgain = false;
    // NotFound: a StrmQt answered, but has no streaming host (no Sunshine).
    bool noStreamingHost = false;
};

// `remoteNeedsPairing`: StrmQt's address is known and there is no pairing.
// `hostChosen`: a Sunshine host to connect to has been chosen (setup finished once).
Launch onLaunch(bool remoteNeedsPairing, bool hostChosen, bool connectOnLaunch);

// Which screen follows a search.
// `found`: every host that answered, usable or not.
// `searchesDone`: how many searches have answered since the user last asked, this one included.
// `searchFailed`: the last search could not run at all (no network).
// `autoPair`: pairing may start by itself; false once the user has stopped or left pairing.
// `stored`: the host stored by an earlier setup, or a null host.
// `pairNow`: pair with the stored host at once (Pair again, a removed device).
Decision afterSearch(const QList<DiscoveredHost>& found, int searchesDone, bool searchFailed, bool autoPair,
                     const DiscoveredHost& stored, bool pairNow);

// The hosts that can stream, in the order they answered.
QList<DiscoveredHost> usable(const QList<DiscoveredHost>& found);

// The chooser's list: the hosts that can stream, the stored one first.
QList<DiscoveredHost> forChooser(const QList<DiscoveredHost>& found, const QString& storedAddress);

// Whether the chooser has to show `host`'s address: only when another host
// in the list goes by the same name.
bool needsAddress(const DiscoveredHost& host, const QList<DiscoveredHost>& list);

DiscoveredHost byAddress(const QList<DiscoveredHost>& hosts, const QString& address);

Step step(std::optional<OneCodePairing::StreamState> state);
Step step(std::optional<OneCodePairing::RemoteState> state);

// The one line of trouble under the ticks, most useful first.
Trouble trouble(std::optional<OneCodePairing::StreamState> stream, std::optional<OneCodePairing::RemoteState> remote);

}

}
