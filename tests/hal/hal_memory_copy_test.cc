// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <formosa-hal/api.h>
#include <formosa-hal/hal.h>
#include <formosa_addr_map.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

namespace {

constexpr size_t kCopySize = 37;
constexpr uintptr_t kOnchipAddress = FSA_ONCHIP_GMEM_BASE + 0x100;

// Every host copy buffer below starts FORMOSA_HAL_TEST_HOST_OFFSET bytes past
// a 64-byte block, 0 unless set. host-offset-invariance runs the test at two
// offsets and requires the same simulation, since where a host buffer starts
// must not change the device-side traffic.
constexpr size_t kHostBlockBytes = 64;

size_t host_offset() {
  static const size_t offset = [] {
    const char *value = std::getenv("FORMOSA_HAL_TEST_HOST_OFFSET");
    if (value == nullptr) return size_t{0};
    char *end = nullptr;
    const unsigned long long parsed = std::strtoull(value, &end, 10);
    // A typo must not quietly run the aligned case in place of the offset one.
    if (end == value || *end != '\0' || parsed >= kHostBlockBytes) {
      std::cerr << "FORMOSA_HAL_TEST_HOST_OFFSET must be a number below "
                << kHostBlockBytes << ", got \"" << value << "\"\n";
      std::exit(1);
    }
    return static_cast<size_t>(parsed);
  }();
  return offset;
}

// A T built host_offset() bytes past a 64-byte block of its own storage.
template <typename T>
class HostBuffer {
  static_assert(alignof(T) == 1, "any offset must suit T");

 public:
  HostBuffer() : value_(new(storage_ + host_offset()) T{}) {}
  HostBuffer(const HostBuffer &) = delete;
  HostBuffer &operator=(const HostBuffer &) = delete;
  ~HostBuffer() { value_->~T(); }
  T &operator*() { return *value_; }

 private:
  alignas(kHostBlockBytes) unsigned char storage_[kHostBlockBytes + sizeof(T)];
  T *value_;
};
using CopyArray = std::array<uint8_t, kCopySize>;

// Heap buffers for copies longer than kCopySize, host_offset() bytes past a
// block.
template <typename T>
struct DmaBufferAllocator {
  using value_type = T;
  DmaBufferAllocator() = default;
  template <typename U>
  explicit DmaBufferAllocator(const DmaBufferAllocator<U> &) {}
  T *allocate(size_t n) {
    auto *block = static_cast<unsigned char *>(::operator new(
        n * sizeof(T) + kHostBlockBytes, std::align_val_t{kHostBlockBytes}));
    return reinterpret_cast<T *>(block + host_offset());
  }
  void deallocate(T *p, size_t) {
    ::operator delete(reinterpret_cast<unsigned char *>(p) - host_offset(),
                      std::align_val_t{kHostBlockBytes});
  }
  friend bool operator==(const DmaBufferAllocator &,
                         const DmaBufferAllocator &) {
    return true;
  }
  friend bool operator!=(const DmaBufferAllocator &,
                         const DmaBufferAllocator &) {
    return false;
  }
};
using DmaBuffer = std::vector<uint8_t, DmaBufferAllocator<uint8_t>>;

FsaMemoryCopyInfo make_copy(FsaMemoryDomain src_domain, uint64_t src_addr,
                            FsaMemoryDomain dst_domain, uint64_t dst_addr,
                            uint64_t size) {
  FsaMemoryCopyInfo info{};
  info.struct_size = sizeof(info);
  info.source.domain = src_domain;
  info.source.range.address = src_addr;
  info.source.range.size = size;
  info.destination.domain = dst_domain;
  info.destination.range.address = dst_addr;
  info.destination.range.size = size;
  // The trace-invariance test labels the copies of one of its two runs.
  info.label = std::getenv("FORMOSA_HAL_TEST_LABEL");
  return info;
}

FsaCommandSubmitStatus submit_copy(FsaMemoryDomain src_domain,
                                   uint64_t src_addr,
                                   FsaMemoryDomain dst_domain,
                                   uint64_t dst_addr, uint64_t size,
                                   FsaCompletionToken *completion) {
  FsaMemoryCopyInfo info =
      make_copy(src_domain, src_addr, dst_domain, dst_addr, size);
  return fsa_cmd_memory_copy(&info, completion);
}

bool submit_memory_copy(FsaMemoryDomain src_domain, uintptr_t src_addr,
                        FsaMemoryDomain dst_domain, uintptr_t dst_addr,
                        size_t size, FsaCompletionResult expected) {
  FsaCompletionToken completion = 0;
  const FsaCommandSubmitStatus submit_status = submit_copy(
      src_domain, src_addr, dst_domain, dst_addr, size, &completion);
  if (submit_status != kFsaCommandSubmitAccepted) return false;

  FsaCompletionResult result = FSA_COMPLETION_RESULT_PENDING;
  const FsaCompletionWaitStatus wait_status =
      fsa_wait_completion(completion, 60000, &result);
  const bool passed =
      wait_status == kFsaCompletionWaitSuccess && result == expected;
  if (!passed) {
    std::cerr << "memory copy outcome=" << static_cast<int>(result)
              << " wait_status=" << wait_status
              << " expected=" << static_cast<int>(expected) << "\n";
  }
  return passed;
}

bool run_host_to_device_copy(uintptr_t destination,
                             const std::array<uint8_t, kCopySize> &input) {
  return submit_memory_copy(kFsaMemoryDomainHost,
                            reinterpret_cast<uintptr_t>(input.data()),
                            kFsaMemoryDomainDevice, destination, input.size(),
                            FSA_COMPLETION_RESULT_SUCCESS);
}

bool run_device_to_host_copy(uintptr_t source,
                             std::array<uint8_t, kCopySize> *output) {
  return submit_memory_copy(kFsaMemoryDomainDevice, source,
                            kFsaMemoryDomainHost,
                            reinterpret_cast<uintptr_t>(output->data()),
                            output->size(), FSA_COMPLETION_RESULT_SUCCESS);
}

bool run_copy(uintptr_t source, uintptr_t destination,
              const std::array<uint8_t, kCopySize> &input) {
  HostBuffer<CopyArray> output_buffer;
  CopyArray &output = *output_buffer;
  if (!run_host_to_device_copy(source, input)) {
    std::cerr << "run_copy H2D failed src=0x" << std::hex << source << std::dec
              << "\n";
    return false;
  }

  if (!submit_memory_copy(kFsaMemoryDomainDevice, source,
                          kFsaMemoryDomainDevice, destination, input.size(),
                          FSA_COMPLETION_RESULT_SUCCESS)) {
    std::cerr << "run_copy D2D failed src=0x" << std::hex << source << " dst=0x"
              << destination << std::dec << "\n";
    return false;
  }
  if (!run_device_to_host_copy(destination, &output)) {
    std::cerr << "run_copy D2H failed dst=0x" << std::hex << destination
              << std::dec << "\n";
    return false;
  }
  return output == input;
}

}  // namespace

int main() {
  FsaDeviceDescription description = {};
  if (fsa_probe() != 0 || fsa_hal_init(&description) != 0) {
    std::cerr << "HAL initialization failed\n";
    return 1;
  }
  void *ddr_buffer = nullptr;
  if (fsa_malloc(&ddr_buffer, 0x1000) != 0) {
    std::cerr << "DDR allocation failed\n";
    return 1;
  }
  const uintptr_t kDdrAddress = reinterpret_cast<uintptr_t>(ddr_buffer);
  if (const char *expected = std::getenv("FORMOSA_EXPECTED_MAX_THREADS")) {
    const uint64_t expected_max_threads = std::strtoull(expected, nullptr, 10);
    if (description.max_threads_per_work_group != expected_max_threads) {
      std::cerr << "unexpected max_threads_per_work_group: "
                << description.max_threads_per_work_group << " (expected "
                << expected_max_threads << ")\n";
      return 1;
    }
  }

  HostBuffer<CopyArray> input_buffer;
  CopyArray &input = *input_buffer;
  for (size_t i = 0; i < input.size(); ++i) {
    input[i] = static_cast<uint8_t>((i * 13 + 7) & 0xff);
  }

  HostBuffer<CopyArray> roundtrip_buffer;
  CopyArray &roundtrip = *roundtrip_buffer;
  if (!run_host_to_device_copy(kDdrAddress + 0x100, input) ||
      !run_device_to_host_copy(kDdrAddress + 0x100, &roundtrip) ||
      roundtrip != input) {
    std::cerr << "firmware-managed H2D copy failed\n";
    return 1;
  }

  // Waiting for an empty copy must also observe the preceding D2H copy.
  const auto host = reinterpret_cast<uintptr_t>(roundtrip.data());
  const auto dev = kDdrAddress + 0x100;
  for (const auto &empty : {
           make_copy(kFsaMemoryDomainHost, host, kFsaMemoryDomainDevice, dev,
                     0),
           make_copy(kFsaMemoryDomainDevice, dev, kFsaMemoryDomainHost, host,
                     0),
       }) {
    roundtrip.fill(0);
    FsaCompletionToken previous = 0;
    FsaCompletionToken completion = 0;
    FsaCompletionResult result = FSA_COMPLETION_RESULT_PENDING;
    if (submit_copy(kFsaMemoryDomainDevice, dev, kFsaMemoryDomainHost, host,
                    roundtrip.size(), &previous) != kFsaCommandSubmitAccepted ||
        fsa_cmd_memory_copy(&empty, &completion) != kFsaCommandSubmitAccepted ||
        fsa_wait_completion(completion, 60000, &result) !=
            kFsaCompletionWaitSuccess ||
        result != FSA_COMPLETION_RESULT_SUCCESS ||
        fsa_poll_completion(previous, &result) != kFsaCompletionPollTerminal ||
        result != FSA_COMPLETION_RESULT_SUCCESS || roundtrip != input ||
        fsa_release_completion(previous) != kFsaCompletionReleaseAccepted) {
      std::cerr << "zero-byte "
                << (empty.source.domain == kFsaMemoryDomainHost ? "H2D" : "D2H")
                << " copy failed to retire in order\n";
      return 1;
    }
  }

  void *noncache_address = nullptr;
  const int noncache_alloc_status =
      fsa_malloc_noncache(&noncache_address, kCopySize);
  const uintptr_t noncache_address_value =
      reinterpret_cast<uintptr_t>(noncache_address);
  const bool noncache_address_valid =
      noncache_alloc_status == 0 &&
      noncache_address_value >= FSA_NONCACHE_ALLOC_BASE &&
      noncache_address_value + kCopySize <=
          FSA_NONCACHE_ALLOC_BASE + FSA_NONCACHE_ALLOC_SIZE;
  if (!noncache_address_valid) {
    if (noncache_address != nullptr) fsa_free(noncache_address);
    std::cerr << "non-cache allocation failed\n";
    return 1;
  }
  HostBuffer<CopyArray> noncache_roundtrip_buffer;
  CopyArray &noncache_roundtrip = *noncache_roundtrip_buffer;
  const bool noncache_roundtrip_passed =
      run_host_to_device_copy(noncache_address_value, input) &&
      run_device_to_host_copy(noncache_address_value, &noncache_roundtrip) &&
      noncache_roundtrip == input;
  const bool noncache_to_ddr_passed =
      run_copy(noncache_address_value, kDdrAddress + 0x200, input);
  const bool ddr_to_noncache_passed =
      run_copy(kDdrAddress + 0x300, noncache_address_value, input);
  fsa_free(noncache_address);
  if (!noncache_roundtrip_passed || !noncache_to_ddr_passed ||
      !ddr_to_noncache_passed) {
    std::cerr << "non-cache memory copy failed\n";
    return 1;
  }
  if (!run_copy(kOnchipAddress, kDdrAddress, input)) {
    std::cerr << "GMEM/DDR device-memory copy failed\n";
    return 1;
  }
  if (!run_copy(kDdrAddress, kOnchipAddress + 0x100, input)) {
    std::cerr << "DDR/GMEM device-memory copy failed\n";
    return 1;
  }

  // Keep several completion slots live at once.  This exercises the
  // completion pool independently of the command-ring slot that firmware
  // consumes while the first copy is still retiring.
  std::array<FsaCompletionToken, 8> outstanding{};
  for (size_t i = 0; i < outstanding.size(); ++i) {
    // Keep the completion-pool pressure test on the small on-chip aperture so
    // its latency is independent of the DRAM model.  DDR is covered by the
    // round-trip and cross-aperture checks above.
    if (submit_copy(
            kFsaMemoryDomainHost, reinterpret_cast<uintptr_t>(input.data()),
            kFsaMemoryDomainDevice, kOnchipAddress + 0x1000 + i * 0x40,
            input.size(), &outstanding[i]) != kFsaCommandSubmitAccepted) {
      std::cerr << "outstanding memory-copy submission failed\n";
      return 1;
    }
  }
  for (size_t i = 0; i < outstanding.size(); ++i) {
    const auto &completion = outstanding[i];
    FsaCompletionResult result = FSA_COMPLETION_RESULT_PENDING;
    const FsaCompletionWaitStatus wait_status =
        fsa_wait_completion(completion, 60000, &result);
    if (wait_status != kFsaCompletionWaitSuccess ||
        result != FSA_COMPLETION_RESULT_SUCCESS) {
      std::cerr << "outstanding completion " << i
                << " failed (status=" << wait_status
                << ", result=" << static_cast<int>(result) << ")\n";
      return 1;
    }
  }

  // Concurrent submitters must still produce valid, independently matched
  // records at the single HAL command-ring seam.
  std::mutex completion_mutex;
  std::vector<FsaCompletionToken> concurrent;
  std::vector<std::thread> submitters;
  for (size_t i = 0; i < 4; ++i) {
    submitters.emplace_back([&, i] {
      FsaCompletionToken completion = 0;
      if (submit_copy(
              kFsaMemoryDomainHost, reinterpret_cast<uintptr_t>(input.data()),
              kFsaMemoryDomainDevice, kOnchipAddress + 0x1800 + i * 0x40,
              input.size(), &completion) == kFsaCommandSubmitAccepted) {
        std::lock_guard<std::mutex> lock(completion_mutex);
        concurrent.push_back(completion);
      }
    });
  }
  for (auto &submitter : submitters) submitter.join();
  if (concurrent.size() != 4) {
    std::cerr << "concurrent memory-copy submission failed\n";
    return 1;
  }
  for (const auto &completion : concurrent) {
    FsaCompletionResult result = FSA_COMPLETION_RESULT_PENDING;
    if (fsa_wait_completion(completion, 60000, &result) !=
            kFsaCompletionWaitSuccess ||
        result != FSA_COMPLETION_RESULT_SUCCESS) {
      std::cerr << "concurrent completion failed\n";
      return 1;
    }
  }

  // Poll leaves terminal ownership with the caller; release then invalidates
  // the token so a later poll cannot observe a recycled slot.
  // A device-to-host copy also proves its data is in host memory once a poll
  // reports it terminal, before the release.
  FsaCompletionToken polled = 0;
  HostBuffer<CopyArray> polled_output_buffer;
  CopyArray &polled_output = *polled_output_buffer;
  if (submit_copy(kFsaMemoryDomainDevice, kDdrAddress + 0x100,
                  kFsaMemoryDomainHost,
                  reinterpret_cast<uintptr_t>(polled_output.data()),
                  polled_output.size(), &polled) != kFsaCommandSubmitAccepted) {
    std::cerr << "polled memory-copy submission failed\n";
    return 1;
  }
  FsaCompletionResult polled_result = FSA_COMPLETION_RESULT_PENDING;
  FsaCompletionPollStatus polled_status = kFsaCompletionPollPending;
  for (size_t i = 0; i < 60000 && polled_status == kFsaCompletionPollPending;
       ++i) {
    polled_status = fsa_poll_completion(polled, &polled_result);
  }
  if (polled_status != kFsaCompletionPollTerminal ||
      polled_result != FSA_COMPLETION_RESULT_SUCCESS ||
      polled_output != input ||
      fsa_release_completion(polled) != kFsaCompletionReleaseAccepted ||
      fsa_poll_completion(polled, nullptr) != kFsaCompletionPollInvalidToken) {
    std::cerr << "generic poll/release lifecycle failed\n";
    return 1;
  }

  // Copies spanning three pages, three in flight, both ways: each host buffer
  // is mapped whole, and device DMA crosses pages the IOMMU maps apart.
  {
    const size_t size = 3 * static_cast<size_t>(sysconf(_SC_PAGESIZE));
    std::array<DmaBuffer, 3> inputs;
    std::array<void *, 3> devices{};
    std::array<FsaCompletionToken, 3> tokens{};
    bool passed = true;
    for (size_t k = 0; k < inputs.size() && passed; ++k) {
      inputs[k].resize(size);
      for (size_t i = 0; i < size; ++i)
        inputs[k][i] = static_cast<uint8_t>((i * 31 + 3 + k) & 0xff);
      passed = fsa_malloc(&devices[k], size) == 0 &&
               submit_copy(kFsaMemoryDomainHost,
                           reinterpret_cast<uintptr_t>(inputs[k].data()),
                           kFsaMemoryDomainDevice,
                           reinterpret_cast<uintptr_t>(devices[k]), size,
                           &tokens[k]) == kFsaCommandSubmitAccepted;
    }
    for (size_t k = 0; k < tokens.size() && passed; ++k) {
      FsaCompletionResult result = FSA_COMPLETION_RESULT_PENDING;
      passed = fsa_wait_completion(tokens[k], 60000, &result) ==
                   kFsaCompletionWaitSuccess &&
               result == FSA_COMPLETION_RESULT_SUCCESS;
    }
    for (size_t k = 0; k < inputs.size() && passed; ++k) {
      DmaBuffer output(size);
      passed = submit_memory_copy(kFsaMemoryDomainDevice,
                                  reinterpret_cast<uintptr_t>(devices[k]),
                                  kFsaMemoryDomainHost,
                                  reinterpret_cast<uintptr_t>(output.data()),
                                  size, FSA_COMPLETION_RESULT_SUCCESS) &&
               output == inputs[k];
    }
    for (void *device : devices)
      if (device != nullptr) fsa_free(device);
    if (!passed) {
      std::cerr << "multi-page memory copy failed\n";
      return 1;
    }
  }

  // Host memory belongs to a copy only until it is terminal, even while its
  // token stays unreleased: a page replaced at the same address afterwards is
  // what the next copy reads. Two copies of that page are in flight first.
  {
    const size_t page = sysconf(_SC_PAGESIZE);
    void *const at = mmap(nullptr, page, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) return 1;
    auto *const bytes = static_cast<uint8_t *>(at);
    std::fill(bytes, bytes + kCopySize, 0xa1);
    FsaCompletionToken held = 0;
    FsaCompletionToken alias = 0;
    FsaCompletionResult held_result = FSA_COMPLETION_RESULT_PENDING;
    FsaCompletionPollStatus held_status = kFsaCompletionPollPending;
    bool passed =
        submit_copy(kFsaMemoryDomainHost, reinterpret_cast<uintptr_t>(at),
                    kFsaMemoryDomainDevice, kOnchipAddress + 0x2000, kCopySize,
                    &held) == kFsaCommandSubmitAccepted &&
        submit_copy(kFsaMemoryDomainHost, reinterpret_cast<uintptr_t>(at),
                    kFsaMemoryDomainDevice, kOnchipAddress + 0x2040, kCopySize,
                    &alias) == kFsaCommandSubmitAccepted;
    for (size_t i = 0;
         passed && i < 60000 && held_status == kFsaCompletionPollPending; ++i) {
      held_status = fsa_poll_completion(held, &held_result);
    }
    FsaCompletionResult alias_result = FSA_COMPLETION_RESULT_PENDING;
    passed = passed && held_status == kFsaCompletionPollTerminal &&
             held_result == FSA_COMPLETION_RESULT_SUCCESS &&
             fsa_wait_completion(alias, 60000, &alias_result) ==
                 kFsaCompletionWaitSuccess &&
             alias_result == FSA_COMPLETION_RESULT_SUCCESS;

    CopyArray replaced{};
    replaced.fill(0xb2);
    HostBuffer<CopyArray> output_buffer;
    CopyArray &output = *output_buffer;
    passed = passed && munmap(at, page) == 0 &&
             mmap(at, page, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == at;
    if (passed) std::copy(replaced.begin(), replaced.end(), bytes);
    passed = passed &&
             submit_memory_copy(kFsaMemoryDomainHost,
                                reinterpret_cast<uintptr_t>(at),
                                kFsaMemoryDomainDevice, kDdrAddress + 0x400,
                                kCopySize, FSA_COMPLETION_RESULT_SUCCESS) &&
             run_device_to_host_copy(kDdrAddress + 0x400, &output) &&
             output == replaced &&
             fsa_release_completion(held) == kFsaCompletionReleaseAccepted;
    munmap(at, page);
    if (!passed) {
      std::cerr << "copy from a replaced host page failed\n";
      return 1;
    }
  }

  // Fill the shared pool while letting firmware retire the commands.  The
  // next submission must report retryable backpressure, not publish a packet.
  std::array<FsaCompletionToken, FSA_COMPLETION_POOL_ENTRIES> pool_tokens{};
  size_t pool_token_count = 0;
  for (size_t attempts = 0;
       pool_token_count < pool_tokens.size() && attempts < 60000; ++attempts) {
    FsaCompletionToken token = 0;
    const FsaCommandSubmitStatus submit_status = submit_copy(
        kFsaMemoryDomainHost, reinterpret_cast<uintptr_t>(input.data()),
        kFsaMemoryDomainDevice,
        kOnchipAddress + 0x3000 + pool_token_count * 0x40, input.size(),
        &token);
    if (submit_status == kFsaCommandSubmitAccepted) {
      pool_tokens[pool_token_count++] = token;
    } else if (submit_status != kFsaCommandSubmitWouldBlock) {
      std::cerr << "completion-pool fill failed: " << submit_status << "\n";
      return 1;
    }
  }
  if (pool_token_count != pool_tokens.size()) {
    std::cerr << "completion-pool fill timed out\n";
    return 1;
  }
  for (const FsaCompletionToken token : pool_tokens) {
    FsaCompletionResult result = FSA_COMPLETION_RESULT_PENDING;
    FsaCompletionPollStatus status = kFsaCompletionPollPending;
    for (size_t attempts = 0;
         attempts < 60000 && status == kFsaCompletionPollPending; ++attempts) {
      status = fsa_poll_completion(token, &result);
    }
    if (status != kFsaCompletionPollTerminal ||
        result != FSA_COMPLETION_RESULT_SUCCESS) {
      std::cerr << "completion-pool terminal poll failed\n";
      return 1;
    }
  }
  FsaCompletionToken rejected = 0;
  if (submit_copy(kFsaMemoryDomainHost,
                  reinterpret_cast<uintptr_t>(input.data()),
                  kFsaMemoryDomainDevice, kOnchipAddress + 0x5000, input.size(),
                  &rejected) != kFsaCommandSubmitWouldBlock) {
    std::cerr << "completion-pool exhaustion was not retryable\n";
    return 1;
  }
  for (const FsaCompletionToken token : pool_tokens) {
    if (fsa_release_completion(token) != kFsaCompletionReleaseAccepted) {
      std::cerr << "completion-pool terminal release failed\n";
      return 1;
    }
  }

  /* Barrier Success after preceding copy + cache are terminal. */
  {
    FsaCompletionToken pred_copy = 0;
    FsaCompletionToken pred_cache = 0;
    FsaCompletionToken barrier = 0;
    const FsaMemoryRange cache_range = {kOnchipAddress + 0x6000, input.size()};
    if (submit_copy(kFsaMemoryDomainHost,
                    reinterpret_cast<uintptr_t>(input.data()),
                    kFsaMemoryDomainDevice, kOnchipAddress + 0x6000,
                    input.size(), &pred_copy) != kFsaCommandSubmitAccepted ||
        fsa_cmd_cache_flush(&cache_range, &pred_cache) !=
            kFsaCommandSubmitAccepted ||
        fsa_cmd_barrier(&barrier) != kFsaCommandSubmitAccepted) {
      std::cerr << "barrier predecessor submit failed\n";
      return 1;
    }
    FsaCompletionResult bar_result = FSA_COMPLETION_RESULT_PENDING;
    if (fsa_wait_completion(barrier, 60000, &bar_result) !=
            kFsaCompletionWaitSuccess ||
        bar_result != FSA_COMPLETION_RESULT_SUCCESS) {
      std::cerr << "barrier wait failed\n";
      return 1;
    }
    for (FsaCompletionToken t : {pred_copy, pred_cache}) {
      FsaCompletionResult r = FSA_COMPLETION_RESULT_PENDING;
      if (fsa_wait_completion(t, 60000, &r) != kFsaCompletionWaitSuccess ||
          r != FSA_COMPLETION_RESULT_SUCCESS) {
        std::cerr << "barrier predecessor wait failed\n";
        return 1;
      }
    }
  }

  /* A zero size selects the whole cache, whatever the address. */
  for (const bool flush : {true, false}) {
    FsaCompletionToken whole_cache = 0;
    const FsaMemoryRange whole_range = {0, 0};
    const FsaCommandSubmitStatus status =
        flush ? fsa_cmd_cache_flush(&whole_range, &whole_cache)
              : fsa_cmd_cache_invalidate(&whole_range, &whole_cache);
    FsaCompletionResult whole_result = FSA_COMPLETION_RESULT_PENDING;
    if (status != kFsaCommandSubmitAccepted ||
        fsa_wait_completion(whole_cache, 60000, &whole_result) !=
            kFsaCompletionWaitSuccess ||
        whole_result != FSA_COMPLETION_RESULT_SUCCESS) {
      std::cerr << "whole-cache operation did not succeed\n";
      return 1;
    }
  }

  /* A malformed cache packet still terminates its valid Host token. */
  {
    FsaCompletionToken invalid_cache = 0;
    const FsaMemoryRange invalid_range = {0, 64};
    if (fsa_cmd_cache_flush(&invalid_range, &invalid_cache) !=
        kFsaCommandSubmitAccepted) {
      std::cerr << "malformed cache submit failed\n";
      return 1;
    }
    FsaCompletionResult invalid_result = FSA_COMPLETION_RESULT_PENDING;
    if (fsa_wait_completion(invalid_cache, 60000, &invalid_result) !=
            kFsaCompletionWaitSuccess ||
        invalid_result != FSA_COMPLETION_RESULT_COMMAND_FAILURE_MIN) {
      std::cerr << "malformed cache did not terminate with command failure\n";
      return 1;
    }
  }

  /* Packet-width overflow is rejected before encoding. */
  {
    FsaKernelLaunchInfo overflow{};
    overflow.struct_size = sizeof(overflow);
    overflow.dimensions = 1;
    overflow.local_size[0] = static_cast<uint32_t>(UINT16_MAX) + 1u;
    overflow.num_groups[0] = 1;
    FsaCompletionToken invalid_kernel = 0xdead;
    if (fsa_cmd_start_kernel(&overflow, &invalid_kernel) !=
            kFsaCommandSubmitInvalidArgument ||
        invalid_kernel != 0) {
      std::cerr << "packet-width overflow was not rejected\n";
      return 1;
    }
  }

  if (!submit_memory_copy(kFsaMemoryDomainDevice, 0, kFsaMemoryDomainDevice,
                          kDdrAddress, 8, kFsaMemoryCopyStatusInvalidRange)) {
    std::cerr << "invalid range was not propagated\n";
    return 1;
  }
  // WGI, the firmware stack pool, and MMIO/SM apertures are not device-memory
  // payload apertures.  They must be rejected before either physical engine
  // is started.
  if (!submit_memory_copy(kFsaMemoryDomainDevice, FSA_GLOBAL_MEM_BASE,
                          kFsaMemoryDomainDevice, kDdrAddress, 8,
                          kFsaMemoryCopyStatusInvalidRange) ||
      !submit_memory_copy(kFsaMemoryDomainDevice, FSA_MMIO_BASE,
                          kFsaMemoryDomainDevice, kDdrAddress, 8,
                          kFsaMemoryCopyStatusInvalidRange) ||
      !submit_memory_copy(kFsaMemoryDomainDevice, FSA_SM_MMIO_BASE,
                          kFsaMemoryDomainDevice, kDdrAddress, 8,
                          kFsaMemoryCopyStatusInvalidRange)) {
    std::cerr << "control aperture was not rejected\n";
    return 1;
  }
  if (!submit_memory_copy(kFsaMemoryDomainDevice,
                          FSA_NONCACHE_ALLOC_BASE + FSA_NONCACHE_ALLOC_SIZE - 4,
                          kFsaMemoryDomainDevice, kDdrAddress, 8,
                          kFsaMemoryCopyStatusInvalidRange) ||
      !submit_memory_copy(kFsaMemoryDomainDevice, FSA_STACK_BASE,
                          kFsaMemoryDomainDevice, kDdrAddress, 8,
                          kFsaMemoryCopyStatusInvalidRange)) {
    std::cerr << "reserved DDR aperture was not rejected\n";
    return 1;
  }
  if (!submit_memory_copy(kFsaMemoryDomainDevice,
                          FSA_GLOBAL_MEM_BASE + FSA_GLOBAL_MEM_SIZE - 4,
                          kFsaMemoryDomainDevice, kDdrAddress, 8,
                          kFsaMemoryCopyStatusInvalidRange)) {
    std::cerr << "aperture-crossing range was not rejected\n";
    return 1;
  }
  if (!submit_memory_copy(kFsaMemoryDomainHost, 1, kFsaMemoryDomainHost, 2, 8,
                          kFsaMemoryCopyStatusInvalidDomainPair)) {
    std::cerr << "Host-to-Host domain pair was not rejected\n";
    return 1;
  }
  if (!submit_memory_copy(kFsaMemoryDomainDevice, kOnchipAddress,
                          kFsaMemoryDomainDevice, kOnchipAddress + 1, 8,
                          kFsaMemoryCopyStatusOverlap)) {
    std::cerr << "overlapping D2D range was not rejected\n";
    return 1;
  }
  if (!submit_memory_copy(kFsaMemoryDomainDevice, UINT64_MAX - 1,
                          kFsaMemoryDomainDevice, kDdrAddress, 8,
                          kFsaMemoryCopyStatusInvalidRange)) {
    std::cerr << "overflowing device range was not rejected\n";
    return 1;
  }

  if (fsa_hal_cleanup() != 0) {
    std::cerr << "HAL cleanup failed\n";
    return 1;
  }
  std::cout << "HAL memory copy passed\n";
  return 0;
}
