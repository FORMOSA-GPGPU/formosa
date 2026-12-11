// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <liblv/binding.h>
#include <systemc.h>
#include <tlm.h>

#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace nic {

// Construction-only indexed bindings for a multi-initiator socket. A module
// constructs one proxy with (socket, count); MakePortArray creates per-port
// handles borrowing its state. The module must outlive its ports and all socket
// use. No forwarding sockets or transaction-time lookup are used.
class IndexedBindingProxy {
 public:
  using Target = tlm::tlm_base_target_socket_b<32, tlm::tlm_fw_transport_if<>,
                                               tlm::tlm_bw_transport_if<>>;

  template <typename Socket>
  IndexedBindingProxy(Socket &socket, size_t count) : state_(socket, count) {}

  void set_target(Target *target) {
    auto &state = parent_->state_;
    if (sc_core::sc_get_status() != sc_core::SC_ELABORATION)
      Fail("binding is only allowed before elaboration");
    if (index_ == 0 || index_ > state.targets.size())
      Fail("target assignment requires an indexed port from MakePortArray");
    if (!target) Fail("target socket is required");
    if (state.targets[index_ - 1])
      Fail("index " + std::to_string(index_) + " already bound");
    state.targets[index_ - 1] = target;
    if (++state.assigned == state.targets.size()) {
      for (auto *socket : state.targets) state.bind(*socket);
    }
  }

  void Validate() const {
    // Native C++ callers can still bind the underlying socket directly.
    if (state_.assigned == 0) return;
    for (size_t i = 0; i < state_.targets.size(); ++i) {
      if (!state_.targets[i])
        Fail("missing binding at index " + std::to_string(i + 1));
    }
  }

  sol::as_table_t<std::vector<IndexedBindingProxy>> MakePortArray() {
    std::vector<IndexedBindingProxy> ports;
    ports.reserve(state_.targets.size());
    for (size_t i = 1; i <= state_.targets.size(); ++i)
      ports.push_back(IndexedBindingProxy(*this, i));
    return sol::as_table(std::move(ports));
  }

 private:
  struct State {
    State() = default;

    template <typename Socket>
    State(Socket &socket, size_t count)
        : name(socket.name()),
          targets(count, nullptr),
          bind([&socket](Target &target) {
            socket.bind(target);
          }) {}

    std::string name;
    std::vector<Target *> targets;
    std::function<void(Target &)> bind;
    size_t assigned = 0;
  };

  IndexedBindingProxy(IndexedBindingProxy &parent, size_t index)
      : parent_(&parent), index_(index) {}

  [[noreturn]] void Fail(const std::string &message) const {
    // Keep the reason in the exception so Lua pcall can inspect API errors.
    throw std::runtime_error(parent_->state_.name + ": " + message);
  }

  // Only the module-owned proxy populates State; per-port copies borrow it.
  State state_;
  IndexedBindingProxy *parent_ = this;
  size_t index_ = 0;  // The module-owned proxy is not an individual port.
};

}  // namespace nic
