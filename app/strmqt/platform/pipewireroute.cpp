#include "pipewireroute.h"

#include "routeoffset.h"

#include <pipewire/pipewire.h>

#include <cstdlib>
#include <cstring>

namespace StrmQt {

struct PipeWireRouteWatch::Bound
{
    PipeWireRouteWatch* watch = nullptr;
    pw_proxy* proxy = nullptr;
    spa_hook listener;
    bool isDevice = false;
    Props props;
};

namespace {

std::map<std::string, std::string> toMap(const spa_dict* dict)
{
    std::map<std::string, std::string> m;
    if (dict) {
        const spa_dict_item* item;
        spa_dict_for_each(item, dict)
        {
            if (item->key && item->value) {
                m[item->key] = item->value;
            }
        }
    }
    return m;
}

uint32_t idOf(const spa_dict* props, const char* key)
{
    const char* v = props ? spa_dict_lookup(props, key) : nullptr;
    return v ? uint32_t(std::strtoul(v, nullptr, 10)) : SPA_ID_INVALID;
}

const pw_registry_events& registryEvents()
{
    static const pw_registry_events events = [] {
        pw_registry_events e;
        std::memset(&e, 0, sizeof(e));
        e.version = PW_VERSION_REGISTRY_EVENTS;
        e.global = [](void* data, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props) {
            static_cast<PipeWireRouteWatch*>(data)->onGlobal(id, type, props);
        };
        e.global_remove = [](void* data, uint32_t id) { static_cast<PipeWireRouteWatch*>(data)->onGlobalRemove(id); };
        return e;
    }();
    return events;
}

const pw_node_events& nodeEvents()
{
    static const pw_node_events events = [] {
        pw_node_events e;
        std::memset(&e, 0, sizeof(e));
        e.version = PW_VERSION_NODE_EVENTS;
        e.info = [](void* data, const pw_node_info* info) {
            auto* b = static_cast<PipeWireRouteWatch::Bound*>(data);
            if (info && (info->change_mask & PW_NODE_CHANGE_MASK_PROPS)) {
                b->watch->onInfo(b, info->props);
            }
        };
        return e;
    }();
    return events;
}

const pw_device_events& deviceEvents()
{
    static const pw_device_events events = [] {
        pw_device_events e;
        std::memset(&e, 0, sizeof(e));
        e.version = PW_VERSION_DEVICE_EVENTS;
        e.info = [](void* data, const pw_device_info* info) {
            auto* b = static_cast<PipeWireRouteWatch::Bound*>(data);
            if (info && (info->change_mask & PW_DEVICE_CHANGE_MASK_PROPS)) {
                b->watch->onInfo(b, info->props);
            }
        };
        return e;
    }();
    return events;
}

}

PipeWireRouteWatch::PipeWireRouteWatch(pw_core* core, pw_stream* stream) : m_Stream(stream)
{
    m_Registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
    if (m_Registry) {
        m_RegistryListener = std::make_unique<spa_hook>();
        std::memset(m_RegistryListener.get(), 0, sizeof(spa_hook));
        pw_registry_add_listener(m_Registry, m_RegistryListener.get(), &registryEvents(), this);
    }
}

PipeWireRouteWatch::~PipeWireRouteWatch()
{
    for (auto& [id, b] : m_Bound) {
        spa_hook_remove(&b->listener);
        pw_proxy_destroy(b->proxy);
    }
    m_Bound.clear();
    if (m_Registry) {
        spa_hook_remove(m_RegistryListener.get());
        pw_proxy_destroy(reinterpret_cast<pw_proxy*>(m_Registry));
    }
}

QString PipeWireRouteWatch::route() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Route;
}

void PipeWireRouteWatch::onGlobal(uint32_t id, const char* type, const spa_dict* props)
{
    if (std::strcmp(type, PW_TYPE_INTERFACE_Link) == 0) {
        m_Links[id] = {idOf(props, PW_KEY_LINK_OUTPUT_NODE), idOf(props, PW_KEY_LINK_INPUT_NODE)};
        update();
        return;
    }
    bool isNode = std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0;
    bool isDevice = std::strcmp(type, PW_TYPE_INTERFACE_Device) == 0;
    if (isNode) {
        // Only sinks are played to.
        const char* mediaClass = props ? spa_dict_lookup(props, PW_KEY_MEDIA_CLASS) : nullptr;
        if (!mediaClass || std::strncmp(mediaClass, "Audio/Sink", 10) != 0) {
            return;
        }
    }
    else if (!isDevice) {
        return;
    }
    auto b = std::make_unique<Bound>();
    b->watch = this;
    b->isDevice = isDevice;
    b->props = toMap(props); // the global's, until the info's
    b->proxy = static_cast<pw_proxy*>(pw_registry_bind(m_Registry, id, type,
                                                       isDevice ? PW_VERSION_DEVICE : PW_VERSION_NODE, 0));
    if (!b->proxy) {
        return;
    }
    std::memset(&b->listener, 0, sizeof(b->listener));
    if (isDevice) {
        pw_device_add_listener(reinterpret_cast<pw_device*>(b->proxy), &b->listener, &deviceEvents(), b.get());
    }
    else {
        pw_node_add_listener(reinterpret_cast<pw_node*>(b->proxy), &b->listener, &nodeEvents(), b.get());
    }
    m_Bound[id] = std::move(b);
    update();
}

void PipeWireRouteWatch::onGlobalRemove(uint32_t id)
{
    auto it = m_Bound.find(id);
    if (it != m_Bound.end()) {
        spa_hook_remove(&it->second->listener);
        pw_proxy_destroy(it->second->proxy);
        m_Bound.erase(it);
    }
    m_Links.erase(id);
    update();
}

void PipeWireRouteWatch::onInfo(Bound* bound, const spa_dict* props)
{
    for (auto& [key, value] : toMap(props)) {
        bound->props[key] = value;
    }
    update();
}

std::string PipeWireRouteWatch::prop(const Props& props, const char* key) const
{
    auto it = props.find(key);
    return it == props.end() ? std::string() : it->second;
}

void PipeWireRouteWatch::update()
{
    uint32_t self = pw_stream_get_node_id(m_Stream);
    QString route = QStringLiteral("other");
    if (self != SPA_ID_INVALID) {
        for (auto& [id, link] : m_Links) {
            if (link.first != self) {
                continue;
            }
            auto node = m_Bound.find(link.second);
            if (node == m_Bound.end() || node->second->isDevice) {
                continue; // a filter or another stream: not followed
            }
            const Props& n = node->second->props;
            Props none;
            const Props* d = &none;
            uint32_t deviceId = uint32_t(std::strtoul(prop(n, PW_KEY_DEVICE_ID).c_str(), nullptr, 10));
            auto device = prop(n, PW_KEY_DEVICE_ID).empty() ? m_Bound.end() : m_Bound.find(deviceId);
            if (device != m_Bound.end() && device->second->isDevice) {
                d = &device->second->props;
            }
            auto either = [&](const char* key) {
                std::string v = prop(n, key);
                return v.empty() ? prop(*d, key) : v;
            };
            std::string bus = either(PW_KEY_DEVICE_BUS);
            if (bus.empty() && either(PW_KEY_DEVICE_API) == "bluez5") {
                bus = "bluetooth";
            }
            route = RouteOffset::routeOf(QString::fromStdString(bus),
                                         QString::fromStdString(either(PW_KEY_DEVICE_FORM_FACTOR)),
                                         QString::fromStdString(prop(n, PW_KEY_NODE_NAME)));
            break;
        }
    }
    std::lock_guard<std::mutex> lock(m_Lock);
    m_Route = route;
}

}
