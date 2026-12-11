// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
// SPDX-License-Identifier: Apache-2.0

#include "cores/pipelined/fetch_entry.h"

#include "catch2/catch_session.hpp"
#include "catch2/catch_test_macros.hpp"
#include "cores/scalar/fetch_entry.h"

namespace {

template <typename FetchExtension, typename Entry>
void CheckFetchResponse(Entry &entry, uint64_t pc) {
  tlm::tlm_generic_payload &original = *entry.payload();
  tlm::tlm_generic_payload downstream;
  downstream.deep_copy_from(original);
  auto *ip = downstream.get_extension<lv::IpExtension>();
  REQUIRE(ip);
  REQUIRE(ip->ip == pc);
  REQUIRE(downstream.get_extension<FetchExtension>() == nullptr);

  downstream.set_response_status(tlm::TLM_OK_RESPONSE);
  original.update_original_from(downstream);
  auto *association = original.get_extension<FetchExtension>();
  REQUIRE(association);
  REQUIRE(association->entry == &entry);
  association->entry->NotifyFill();
  REQUIRE(entry.ready());
}

TEST_CASE("Pipelined fetch responses retain their entry", "[pipelined]") {
  simtix::pipelined::FetchEntry first(1), second(1);
  first.SetAddress(0x100);
  second.SetAddress(0x200);
  CheckFetchResponse<simtix::pipelined::FetchEntryExtension>(second, 0x200);
  REQUIRE_FALSE(first.ready());
  CheckFetchResponse<simtix::pipelined::FetchEntryExtension>(first, 0x100);
}

TEST_CASE("Scalar fetch responses retain their entry", "[scalar]") {
  simtix::scalar::FetchEntry first, second;
  first.Issue(nullptr, 0x100, 0);
  second.Issue(nullptr, 0x200, 0);
  CheckFetchResponse<simtix::scalar::FetchEntryExtension>(second, 0x200);
  REQUIRE_FALSE(first.ready());
  CheckFetchResponse<simtix::scalar::FetchEntryExtension>(first, 0x100);
}

}  // namespace

int sc_main(int argc, char *argv[]) { return Catch::Session().run(argc, argv); }
