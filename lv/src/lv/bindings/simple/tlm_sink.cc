// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>
#include <liblv/common/tlm_sink.h>

namespace lv {

LV_BINDING(simple, TlmSink)
    .property("port", &TlmSink::port, lv::doc("Incoming TLM target socket"));

}  // namespace lv
