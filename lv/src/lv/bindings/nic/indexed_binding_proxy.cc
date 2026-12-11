// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
// SPDX-License-Identifier: Apache-2.0

#include "indexed_binding_proxy.h"

namespace nic {

LV_BINDING(nic, IndexedBindingProxy)
    .property("target", &IndexedBindingProxy::set_target,
              lv::doc("Write-only target socket; assign once before sc.start"));

}  // namespace nic
