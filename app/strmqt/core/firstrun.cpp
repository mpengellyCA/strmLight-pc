#include "firstrun.h"

namespace StrmQt {
namespace FirstRun {

Launch onLaunch(bool remoteNeedsPairing, bool hostChosen, bool connectOnLaunch)
{
    if (remoteNeedsPairing) {
        return Launch::PairAgain;
    }
    if (!hostChosen) {
        return Launch::FirstRun;
    }
    return connectOnLaunch ? Launch::Connect : Launch::Menu;
}

Decision afterSearch(const QList<DiscoveredHost>& found, int searchesDone, bool searchFailed, bool autoPair,
                     const DiscoveredHost& stored, bool pairNow)
{
    QList<DiscoveredHost> hosts = usable(found);
    Decision decision;

    if (pairNow && !stored.isNull()) {
        // The stored host, at the ports it answered with when it did (they may
        // have moved); at the stored ones if not.
        DiscoveredHost here = byAddress(hosts, stored.address);
        decision.screen = Screen::Code;
        decision.pairWith = here.isNull() ? stored : here;
        return decision;
    }
    if (hosts.size() == 1 && autoPair) {
        decision.screen = Screen::Code;
        decision.pairWith = hosts.first();
        return decision;
    }
    if (!hosts.isEmpty()) {
        decision.screen = Screen::Choose;
        return decision;
    }
    if (!searchFailed && searchesDone < kSearchesBeforeNotFound) {
        decision.screen = Screen::Searching;
        decision.searchAgain = true;
        return decision;
    }
    decision.screen = Screen::NotFound;
    decision.noStreamingHost = !found.isEmpty();
    return decision;
}

QList<DiscoveredHost> usable(const QList<DiscoveredHost>& found)
{
    QList<DiscoveredHost> hosts;
    for (const DiscoveredHost& host : found) {
        if (!host.isNull() && host.canStream()) {
            hosts.append(host);
        }
    }
    return hosts;
}

DiscoveredHost byAddress(const QList<DiscoveredHost>& hosts, const QString& address)
{
    if (address.isEmpty()) {
        return {};
    }
    for (const DiscoveredHost& host : hosts) {
        if (host.address == address) {
            return host;
        }
    }
    return {};
}

QList<DiscoveredHost> forChooser(const QList<DiscoveredHost>& found, const QString& storedAddress)
{
    QList<DiscoveredHost> list = usable(found);
    for (int i = 0; i < list.size(); i++) {
        if (!storedAddress.isEmpty() && list[i].address == storedAddress) {
            list.move(i, 0);
            break;
        }
    }
    return list;
}

namespace {
QString key(const QString& text)
{
    return text.trimmed().toLower();
}
}

bool needsAddress(const DiscoveredHost& host, const QList<DiscoveredHost>& list)
{
    QString name = key(host.name);
    if (name.isEmpty() || name == key(host.address)) {
        // A host without a name is already listed by its address.
        return false;
    }
    for (const DiscoveredHost& other : list) {
        if (other.address != host.address && key(other.name) == name) {
            return true;
        }
    }
    return false;
}

Step step(std::optional<OneCodePairing::StreamState> state)
{
    if (!state) {
        return Step::Waiting;
    }
    switch (*state) {
    case OneCodePairing::StreamState::Paired:
        return Step::Done;
    case OneCodePairing::StreamState::WrongPin:
    case OneCodePairing::StreamState::Refused:
    case OneCodePairing::StreamState::Unreachable:
        return Step::Trouble;
    default:
        // Starting, waiting for the code, or an earlier attempt still open on
        // the host (which typing the code clears): nothing to do but type.
        return Step::Waiting;
    }
}

Step step(std::optional<OneCodePairing::RemoteState> state)
{
    if (!state) {
        return Step::Waiting;
    }
    switch (*state) {
    case OneCodePairing::RemoteState::Paired:
        return Step::Done;
    case OneCodePairing::RemoteState::WrongCode:
    case OneCodePairing::RemoteState::LockedOut:
    case OneCodePairing::RemoteState::Unreachable:
        return Step::Trouble;
    default:
        return Step::Waiting;
    }
}

Trouble trouble(std::optional<OneCodePairing::StreamState> stream, std::optional<OneCodePairing::RemoteState> remote)
{
    using S = OneCodePairing::StreamState;
    using R = OneCodePairing::RemoteState;
    if (remote == R::LockedOut) {
        return Trouble::LockedOut;
    }
    if (remote == R::WrongCode || stream == S::WrongPin) {
        return Trouble::WrongCode;
    }
    if (remote == R::Unreachable || stream == S::Unreachable) {
        return Trouble::Unreachable;
    }
    if (stream == S::Refused) {
        return Trouble::Refused;
    }
    return Trouble::None;
}

}
}
