// StrmQt fork: which kind of device a PipeWire stream plays to.
#pragma once

#include <QString>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

struct pw_core;
struct pw_registry;
struct pw_stream;
struct spa_dict;
struct spa_hook;

namespace StrmQt {

// Follows the graph (PipeWire's registry, on the stream's loop) and works out
// the device the stream is linked to: the sink node at the other end of its
// link, and that node's device. The route is RouteOffset::routeOf of the
// device's bus ("bluetooth", or bluez5 as its API), its form factor and the
// node's name; the node's own properties first, then its device's. A stream
// linked to a filter (an equaliser) is "other": what the filter plays to is
// not followed.
class PipeWireRouteWatch
{
public:
    // On the loop's thread (with the thread loop locked).
    PipeWireRouteWatch(pw_core* core, pw_stream* stream);
    // On the loop's thread, or with the loop stopped.
    ~PipeWireRouteWatch();

    PipeWireRouteWatch(const PipeWireRouteWatch&) = delete;
    PipeWireRouteWatch& operator=(const PipeWireRouteWatch&) = delete;

    // Any thread.
    QString route() const;

    // On the loop's thread: the stream's node is known or has changed.
    void update();

    struct Bound;
    // PipeWire's callbacks.
    void onGlobal(uint32_t id, const char* type, const spa_dict* props);
    void onGlobalRemove(uint32_t id);
    void onInfo(Bound* bound, const spa_dict* props);

private:
    using Props = std::map<std::string, std::string>;
    std::string prop(const Props& props, const char* key) const;

    pw_stream* m_Stream;
    pw_registry* m_Registry = nullptr;
    std::unique_ptr<spa_hook> m_RegistryListener;
    // Sinks and devices, bound for their full properties.
    std::map<uint32_t, std::unique_ptr<Bound>> m_Bound;
    // Links: output node, input node.
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> m_Links;

    mutable std::mutex m_Lock;
    QString m_Route = QStringLiteral("other");
};

}
