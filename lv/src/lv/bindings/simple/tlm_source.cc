// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>
#include <liblv/common/tlm_source.h>

namespace lv {

LV_BINDING(simple, TlmSource)
    .property("target", &TlmSource::target, &TlmSource::set_target,
              lv::doc("Outgoing memory target"));

}  // namespace lv
