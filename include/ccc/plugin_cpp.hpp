#pragma once

#include "ccc/core_api.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>

namespace ccc {

// ----------------------------------------------------------------------------
// Constexpr Port Descriptor Builders (zero runtime memcpy boilerplate)
// ----------------------------------------------------------------------------
namespace detail {

constexpr CccPortDescriptor make_port_desc(const char* name,
                                          CccPortDir dir,
                                          const char* contract_name,
                                          const char* contract_version,
                                          const uint8_t sha256[32],
                                          size_t elem_size,
                                          CccMemoryDomain domain,
                                          bool optional) {
    CccPortDescriptor d{};
    d.name = name;
    d.dir = dir;
    d.domain = domain;
    d.contract_name = contract_name;
    d.contract_version = contract_version;
    for (size_t i = 0; i < 32; ++i) d.contract_sha256[i] = sha256[i];
    d.element_size = elem_size;
    d.optional = optional;
    return d;
}

template <typename T>
concept HasCaps = requires { T::kCaps; };

template <typename T>
concept HasDeterminism = requires { T::kDeterminism; };

template <typename T>
concept HasArenaBytes = requires { T::kArenaBytes; };

template <typename T>
concept HasPorts = requires { T::ports(); };

template <typename T>
concept HasInterfaces = requires { T::interfaces(); };

template <typename T>
constexpr uint32_t get_caps() {
    if constexpr (HasCaps<T>) return static_cast<uint32_t>(T::kCaps);
    else return CCC_CAP_NONE;
}

template <typename T>
constexpr CccDeterminismTier get_determinism() {
    if constexpr (HasDeterminism<T>) return T::kDeterminism;
    else return CCC_DET_DETERMINISTIC;
}

template <typename T>
constexpr size_t get_arena_bytes() {
    if constexpr (HasArenaBytes<T>) return T::kArenaBytes;
    else if constexpr (T::kTier == CCC_MEM_STATIC_ONLY) {
        return (sizeof(T) + 4095u) & ~size_t{4095u};
    } else {
        return 0;
    }
}

} // namespace detail

// ----------------------------------------------------------------------------
// Functional Interfaces First (Primary Domain Plugin Authoring API)
// ----------------------------------------------------------------------------
// Domain plugins declare direct C-ABI vtable contracts via `ccc::provides` /
// `ccc::uses` inside `static constexpr auto interfaces()`.
// Raw SPSC queues live under `ccc::transport::` for auto-generated cross-thread
// bridges and hardware/wire-tap boundaries — never needed in domain logic.
constexpr CccPortDescriptor provides(const char* name,
                                    const CccContractRef& ref,
                                    CccMemoryDomain domain = CCC_MEM_HOST) {
    return detail::make_port_desc(name, CCC_PORT_SERVICE_PROV, ref.name, ref.version, ref.sha256, 0, domain, false);
}

constexpr CccPortDescriptor uses(const char* name,
                                const CccContractRef& ref,
                                bool optional = false,
                                CccMemoryDomain domain = CCC_MEM_HOST) {
    return detail::make_port_desc(name, CCC_PORT_SERVICE_REQ, ref.name, ref.version, ref.sha256, 0, domain, optional);
}

constexpr CccPortDescriptor uses_optional(const char* name,
                                         const CccContractRef& ref,
                                         CccMemoryDomain domain = CCC_MEM_HOST) {
    return uses(name, ref, /*optional=*/true, domain);
}

template <typename... Ts>
constexpr std::array<CccPortDescriptor, sizeof...(Ts)> interfaces(Ts... ps) {
    return {ps...};
}

template <typename Vtable, typename Handle>
struct InterfaceRef {
    const Vtable* vtable = nullptr;
    Handle self = nullptr;
    const CccCoreApi* core = nullptr;
    void* owner = nullptr;
    bool valid() const { return vtable != nullptr; }
    void* enter_scope() const {
        if (core && core->enter_service_scope && owner) {
            return core->enter_service_scope(core->host_ctx, owner);
        }
        return nullptr;
    }
    void leave_scope(void* prev) const {
        if (core && core->leave_service_scope && owner) {
            core->leave_service_scope(core->host_ctx, prev);
        }
    }
};

// ----------------------------------------------------------------------------
// Transport Ring-Buffer Slots (Cross-Thread Bridges & Wire-Tap Boundaries Only)
// ----------------------------------------------------------------------------
namespace transport {

template <typename T>
constexpr CccPortDescriptor in_slot(const char* name,
                                   const CccContractRef& ref,
                                   bool optional = false,
                                   CccMemoryDomain domain = CCC_MEM_HOST) {
    return detail::make_port_desc(name, CCC_PORT_IN, ref.name, ref.version, ref.sha256, sizeof(T), domain, optional);
}

template <typename T>
constexpr CccPortDescriptor out_slot(const char* name,
                                    const CccContractRef& ref,
                                    CccMemoryDomain domain = CCC_MEM_HOST) {
    return detail::make_port_desc(name, CCC_PORT_OUT, ref.name, ref.version, ref.sha256, sizeof(T), domain, false);
}

template <typename T>
class Sender {
public:
    Sender() = default;
    Sender(const CccCoreApi* core, CccPortHandle h) : core_(core), h_(h) {}

    bool valid() const { return core_ != nullptr && h_ != nullptr; }
    bool push(const T& msg) const {
        return core_->port_publish(core_->host_ctx, h_, &msg, sizeof(T));
    }
    // Legacy alias
    bool publish(const T& msg) const { return push(msg); }

private:
    const CccCoreApi* core_ = nullptr;
    CccPortHandle h_ = nullptr;
};

template <typename T>
class Receiver {
public:
    Receiver() = default;
    Receiver(const CccCoreApi* core, CccPortHandle h) : core_(core), h_(h) {}

    bool valid() const { return core_ != nullptr && h_ != nullptr; }
    bool try_pop(T& out) const {
        size_t got = 0;
        return core_->port_try_recv(core_->host_ctx, h_, &out, sizeof(T), &got) && got == sizeof(T);
    }
    // Legacy alias
    bool try_recv(T& out) const { return try_pop(out); }

private:
    const CccCoreApi* core_ = nullptr;
    CccPortHandle h_ = nullptr;
};

} // namespace transport

// ----------------------------------------------------------------------------
// Legacy / Compatibility Aliases (prefer `ccc::provides` / `ccc::uses`)
// ----------------------------------------------------------------------------
template <typename T>
constexpr CccPortDescriptor in_port(const char* name,
                                   const CccContractRef& ref,
                                   bool optional = false,
                                   CccMemoryDomain domain = CCC_MEM_HOST) {
    return transport::in_slot<T>(name, ref, optional, domain);
}

template <typename T>
constexpr CccPortDescriptor out_port(const char* name,
                                    const CccContractRef& ref,
                                    CccMemoryDomain domain = CCC_MEM_HOST) {
    return transport::out_slot<T>(name, ref, domain);
}

constexpr CccPortDescriptor service_prov(const char* name,
                                        const CccContractRef& ref,
                                        CccMemoryDomain domain = CCC_MEM_HOST) {
    return provides(name, ref, domain);
}

constexpr CccPortDescriptor service_req(const char* name,
                                       const CccContractRef& ref,
                                       bool optional = false,
                                       CccMemoryDomain domain = CCC_MEM_HOST) {
    return uses(name, ref, optional, domain);
}

template <typename... Ts>
constexpr std::array<CccPortDescriptor, sizeof...(Ts)> ports(Ts... ps) {
    return {ps...};
}

template <typename T>
using OutPort = transport::Sender<T>;

template <typename T>
using InPort = transport::Receiver<T>;

template <typename Vtable, typename Handle>
using ServiceRef = InterfaceRef<Vtable, Handle>;

class Config {
public:
    Config(const CccCoreApi* core, CccConfigHandle h) : core_(core), h_(h) {}

    int64_t i64(const char* key, int64_t def = 0) const {
        int64_t v = def;
        (void)core_->cfg_get_i64(h_, key, &v);
        return v;
    }
    double f64(const char* key, double def = 0.0) const {
        double v = def;
        (void)core_->cfg_get_f64(h_, key, &v);
        return v;
    }
    bool flag(const char* key, bool def = false) const {
        bool v = def;
        (void)core_->cfg_get_bool(h_, key, &v);
        return v;
    }
    const char* str(const char* key, const char* def = "") const {
        const char* v = def;
        (void)core_->cfg_get_str(h_, key, &v);
        return v;
    }

private:
    const CccCoreApi* core_;
    CccConfigHandle h_;
};

class Context {
public:
    explicit Context(const CccCoreApi* core) : core_(core) {}

    // Primary Functional Interface API (zero-cost ccc_idl-generated Client & ADL vtable binding)
    template <typename ClientT>
    ClientT use(const char* name) const {
        CccServiceBinding b{};
        if (!core_->get_service(core_->host_ctx, name, &b)) return {};
        return ClientT{static_cast<const typename ClientT::Vtable*>(b.vtable),
                       static_cast<typename ClientT::Handle>(b.self),
                       core_->enter_service_scope,
                       core_->leave_service_scope,
                       core_->host_ctx,
                       b.owner};
    }

    template <typename Vtable, typename Impl>
    bool provide(const char* name, Impl* self) const {
        return core_->register_service(
            core_->host_ctx, name, ccc_bind_vtable(static_cast<const Vtable*>(nullptr), self), self);
    }

    // Low-level C vtable overloads
    template <typename Vtable, typename Handle>
    InterfaceRef<Vtable, Handle> use(const char* name) const {
        CccServiceBinding b{};
        if (!core_->get_service(core_->host_ctx, name, &b)) return {};
        return {static_cast<const Vtable*>(b.vtable), static_cast<Handle>(b.self), core_, b.owner};
    }

    template <typename Vtable>
    bool provide(const char* name, const Vtable* vtable, void* self) const {
        return core_->register_service(core_->host_ctx, name, vtable, self);
    }

    // Transport Ring-Buffer Slot API (for generated bridges & boundary plugins)
    template <typename T>
    transport::Sender<T> sender(const char* name) const {
        return transport::Sender<T>(core_, core_->get_port(core_->host_ctx, name));
    }

    template <typename T>
    transport::Receiver<T> receiver(const char* name) const {
        return transport::Receiver<T>(core_, core_->get_port(core_->host_ctx, name));
    }

    // Legacy compatibility aliases
    template <typename T>
    OutPort<T> out_port(const char* name) const { return sender<T>(name); }

    template <typename T>
    InPort<T> in_port(const char* name) const { return receiver<T>(name); }

    template <typename Vtable, typename Handle>
    ServiceRef<Vtable, Handle> service(const char* name) const {
        return use<Vtable, Handle>(name);
    }

    template <typename Vtable>
    bool register_service(const char* name, const Vtable* vtable, void* self) const {
        return provide(name, vtable, self);
    }

    bool register_wire_tap(CccWireTapCallback cb, void* user_ctx) const {
        return core_->register_wire_tap && core_->register_wire_tap(core_->host_ctx, cb, user_ctx);
    }

    int stop_fd() const {
        return core_->get_stop_fd ? core_->get_stop_fd(core_->host_ctx) : -1;
    }

    uint64_t now_ns() const { return core_->now_ns(core_->host_ctx); }
    uint64_t rand_u64() const { return core_->rand_u64(core_->host_ctx); }
    void info(const char* msg) const { core_->log(core_->host_ctx, CCC_LOG_INFO, msg); }
    void warn(const char* msg) const { core_->log(core_->host_ctx, CCC_LOG_WARN, msg); }
    void error(const char* msg) const { core_->log(core_->host_ctx, CCC_LOG_ERROR, msg); }

private:
    const CccCoreApi* core_;
};

// ----------------------------------------------------------------------------
// Plugin Descriptor Adapter (generates C-ABI trampolines automatically)
// ----------------------------------------------------------------------------
// Lifecycle Threading Contract:
//   - init(Context&, Config&)        : Runs on the MAIN thread during topology startup
//                                      (bind ports/services, parse config, allocate
//                                      thread-agnostic state).
//   - on_thread_start(Context&)      : Optional. Runs on the plugin's ASSIGNED WORKER
//                                      THREAD right before the first tick() (create
//                                      thread-affine resources like OpenGL/SDL2 contexts,
//                                      GPU queues, or thread-local state). May return
//                                      `void` or `bool` (false aborts startup).
//   - tick(Context&)                 : Optional. Runs repeatedly on the worker thread.
//   - on_thread_stop(Context&)       : Optional. Runs on the worker thread after the
//                                      final tick() and before thread exit (destroy
//                                      thread-affine resources created in on_thread_start).
//   - shutdown(Context&)             : Optional. Runs on the MAIN thread after all
//                                      worker threads have joined.
//   (In single-threaded `--replay` mode, all hooks run sequentially on the main thread
//   in the exact same order: init -> on_thread_start -> tick* -> on_thread_stop -> shutdown.)
namespace detail {

template <typename T>
concept HasTick = requires(T& t, Context& c) { t.tick(c); };

template <typename T>
concept HasInit = requires(T& t, Context& c, Config& cfg) {
    { t.init(c, cfg) } -> std::convertible_to<bool>;
};

template <typename T>
concept HasShutdown = requires(T& t, Context& c) { t.shutdown(c); };

template <typename T>
concept HasOnThreadStartBool = requires(T& t, Context& c) {
    { t.on_thread_start(c) } -> std::convertible_to<bool>;
};

template <typename T>
concept HasOnThreadStartVoid = requires(T& t, Context& c) {
    { t.on_thread_start(c) } -> std::same_as<void>;
};

template <typename T>
concept HasOnThreadStart = HasOnThreadStartBool<T> || HasOnThreadStartVoid<T>;

template <typename T>
concept HasOnThreadStop = requires(T& t, Context& c) { t.on_thread_stop(c); };

template <typename T>
concept HasSaveState = requires(T& t, CccWriteBuffer* out) {
    { t.save_state(out) } -> std::convertible_to<bool>;
};

template <typename T>
concept HasLoadState = requires(T& t, CccReadBuffer* in) {
    { t.load_state(in) } -> std::convertible_to<bool>;
};

} // namespace detail

template <typename PluginT>
struct PluginAdapter {
    static bool init_trampoline(CccPluginHandle* out_self, const CccCoreApi* core, CccConfigHandle cfg_h) {
        PluginT* inst = nullptr;
        if constexpr (PluginT::kTier == CCC_MEM_STATIC_ONLY) {
            void* mem = core->arena_alloc(core->host_ctx, sizeof(PluginT), alignof(PluginT));
            if (!mem) return false;
            inst = new (mem) PluginT();
        } else {
            inst = new PluginT();
        }
        *out_self = reinterpret_cast<CccPluginHandle>(inst);
        if constexpr (detail::HasInit<PluginT>) {
            Context ctx(core);
            Config cfg(core, cfg_h);
            return inst->init(ctx, cfg);
        } else {
            return true;
        }
    }

    static void tick_trampoline(CccPluginHandle self, const CccCoreApi* core) {
        if constexpr (detail::HasTick<PluginT>) {
            Context ctx(core);
            reinterpret_cast<PluginT*>(self)->tick(ctx);
        }
    }

    static void shutdown_trampoline(CccPluginHandle self, const CccCoreApi* core) {
        auto* inst = reinterpret_cast<PluginT*>(self);
        if constexpr (detail::HasShutdown<PluginT>) {
            Context ctx(core);
            inst->shutdown(ctx);
        }
        if constexpr (PluginT::kTier == CCC_MEM_STATIC_ONLY) {
            inst->~PluginT();
        } else {
            delete inst;
        }
    }

    static bool save_state_trampoline(CccPluginHandle self, CccWriteBuffer* out) {
        if constexpr (detail::HasSaveState<PluginT>) {
            return reinterpret_cast<PluginT*>(self)->save_state(out);
        } else {
            return false;
        }
    }

    static bool load_state_trampoline(CccPluginHandle self, CccReadBuffer* in) {
        if constexpr (detail::HasLoadState<PluginT>) {
            return reinterpret_cast<PluginT*>(self)->load_state(in);
        } else {
            return false;
        }
    }

    static bool on_thread_start_trampoline(CccPluginHandle self, const CccCoreApi* core) {
        if constexpr (detail::HasOnThreadStartBool<PluginT>) {
            Context ctx(core);
            return reinterpret_cast<PluginT*>(self)->on_thread_start(ctx);
        } else if constexpr (detail::HasOnThreadStartVoid<PluginT>) {
            Context ctx(core);
            reinterpret_cast<PluginT*>(self)->on_thread_start(ctx);
            return true;
        } else {
            return true;
        }
    }

    static void on_thread_stop_trampoline(CccPluginHandle self, const CccCoreApi* core) {
        if constexpr (detail::HasOnThreadStop<PluginT>) {
            Context ctx(core);
            reinterpret_cast<PluginT*>(self)->on_thread_stop(ctx);
        }
    }

    static const CccPluginDescriptor* describe() {
        static constexpr auto kPortArray = []() {
            if constexpr (detail::HasInterfaces<PluginT>) return PluginT::interfaces();
            else if constexpr (detail::HasPorts<PluginT>) return PluginT::ports();
            else return std::array<CccPortDescriptor, 0>{};
        }();
        static constexpr CccPluginDescriptor kDesc = {
            CCC_ABI_VERSION,
            PluginT::kName,
            kPortArray.empty() ? nullptr : kPortArray.data(),
            kPortArray.size(),
            PluginT::kTier,
            detail::get_determinism<PluginT>(),
            detail::get_caps<PluginT>(),
            detail::get_arena_bytes<PluginT>(),
            &init_trampoline,
            detail::HasTick<PluginT> ? &tick_trampoline : nullptr,
            &shutdown_trampoline,
            detail::HasSaveState<PluginT> ? &save_state_trampoline : nullptr,
            detail::HasLoadState<PluginT> ? &load_state_trampoline : nullptr,
            detail::HasOnThreadStart<PluginT> ? &on_thread_start_trampoline : nullptr,
            detail::HasOnThreadStop<PluginT> ? &on_thread_stop_trampoline : nullptr,
        };
        return &kDesc;
    }
};

} // namespace ccc

#define CCC_REGISTER_PLUGIN(PluginClass)                                               \
    CCC_ELF_META_EX(PluginClass::kTier, ::ccc::detail::get_determinism<PluginClass>(),  \
                   ::ccc::detail::get_caps<PluginClass>());                            \
    extern "C" CCC_EXPORT const CccPluginDescriptor* plugin_describe(void) {            \
        return ::ccc::PluginAdapter<PluginClass>::describe();                          \
    }
