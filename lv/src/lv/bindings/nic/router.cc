// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>

#include "address_router.h"
#include "indexed_binding_proxy.h"

namespace nic {

class Router : public detail::AddressRouter {
 public:
  Router(const sc_module_name &name,
         const std::vector<detail::AddressMapEntry> &addr_map)
      : AddressRouter(name, 1, addr_map), to_bindings_(to, addr_map.size()) {}

  auto get_to() { return to_bindings_.MakePortArray(); }

 private:
  IndexedBindingProxy to_bindings_;
  void before_end_of_elaboration() override { to_bindings_.Validate(); }
};

LV_BINDING(nic, Router)
    .constructor(
        [](const char *name,
           sol::as_table_t<std::vector<detail::AddressMapEntry>> addr_map) {
          return std::make_shared<Router>(name, addr_map.value());
        },
        lv::params("name", "addr_map"),
        lv::doc("Create an unclocked one-to-many address router"))
    .property("from", &Router::from, lv::doc("Single upstream target binding"))
    .property(
        "to", &Router::get_to,
        lv::doc("1-based address-map ports: to[index].target = socket; assign "
                "each target once before sc.start. Replacing array elements "
                "does not bind sockets"));

}  // namespace nic
