// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>

#include "address_router.h"
#include "indexed_binding_proxy.h"

namespace nic {

class XBar : public detail::AddressRouter {
 public:
  XBar(const sc_module_name &name, unsigned int num_masters,
       const std::vector<detail::AddressMapEntry> &addr_map,
       std::optional<detail::XBarTiming> timing = std::nullopt)
      : AddressRouter(name, num_masters, addr_map, timing),
        mem_side_bindings_(to, addr_map.size()) {}

  auto get_mem_side() { return mem_side_bindings_.MakePortArray(); }

 private:
  IndexedBindingProxy mem_side_bindings_;
  void before_end_of_elaboration() override { mem_side_bindings_.Validate(); }
};

LV_BINDING(nic, XBar)
    .constructor(
        [](const char *name, unsigned int num_masters,
           sol::as_table_t<std::vector<detail::AddressMapEntry>> addr_map) {
          return std::make_shared<XBar>(name, num_masters, addr_map.value());
        },
        lv::params("name", "num_masters", "addr_map"),
        lv::doc("Create an unclocked buffered crossbar; no clock is required"))
    .constructor(
        [](const char *name, unsigned int num_masters,
           sol::as_table_t<std::vector<detail::AddressMapEntry>> addr_map,
           const detail::XBarTiming &timing) {
          return std::make_shared<XBar>(name, num_masters, addr_map.value(),
                                        timing);
        },
        lv::params("name", "num_masters", "addr_map", "timing"),
        lv::doc("Model a pipelined crossbar. Writes use request bandwidth and "
                "reads use response bandwidth. For each master and target, "
                "overlapping request ranges retain issue order if either is a "
                "write. Independent reads and writes can pass each other. "
                "Timed ports deny DMI."))
    .property("core_side", &XBar::from,
              lv::doc("Multi-target socket; bind each master directly"))
    .property(
        "mem_side", &XBar::get_mem_side,
        lv::doc("1-based address-map ports: mem_side[index].target = socket; "
                "assign "
                "each target once before sc.start. Replacing array elements "
                "does not bind sockets"));

}  // namespace nic
