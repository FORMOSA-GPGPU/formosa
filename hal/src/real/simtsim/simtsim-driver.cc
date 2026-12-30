// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <real/real.h>
#include <real/simtsim/device.h>
#include <sys/mman.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>

namespace formosa::real {
namespace {

using namespace simtsim;

constexpr SimtsimRealResources kKernelResources{
    FSA_WGI_BUF_BASE,          FSA_WGI_BUF_SIZE, FSA_STACK_BASE,
    FSA_PER_THREAD_STACK_SIZE, FSA_LMEM_BASE,    FSA_LMEM_SIZE};

#ifdef SIMTSIM_REAL_MAPPED_MEMORY
constexpr SimtsimRealRegion kRegions[] = {
    {FSA_ONCHIP_GMEM_BASE, FSA_ONCHIP_GMEM_SIZE},
    {FSA_GLOBAL_MEM_BASE, FSA_GLOBAL_MEM_SIZE}};
#else
int validate_access(void *, uint64_t addr, uint32_t size,
                    SimtsimRealAccess access) {
  // Only the SM data port can access the private local-memory window.
  return in_range(addr, size, FSA_ONCHIP_GMEM_BASE, FSA_ONCHIP_GMEM_SIZE) ||
         in_range(addr, size, FSA_GLOBAL_MEM_BASE, FSA_GLOBAL_MEM_SIZE) ||
         (access != SIMTSIM_REAL_FETCH &&
          in_range(addr, size, FSA_LMEM_BASE, FSA_LMEM_SIZE));
}
#endif

struct Mapping {
  uint8_t *host;
  uint64_t size;
};

struct Device {
  uint8_t *memory = nullptr;
  std::mutex mutex;
  std::condition_variable doorbell;
  std::thread worker;
  bool stopping = false;
  bool resetting = false;
  std::unique_ptr<SimtsimLoadedDevice, decltype(&simtsim_destroy_loaded_device)>
      engine{nullptr, simtsim_destroy_loaded_device};

  // Keep host mappings alive through the copy, independently of register I/O.
  std::mutex dma_mutex;
  std::map<uint64_t, Mapping> mappings;
  uint64_t next_dma = kBackingSize;

  uint64_t read(uint64_t addr) const {
    uint64_t value;
    std::memcpy(&value, memory + addr, sizeof(value));
    return value;
  }

  void write(uint64_t addr, uint64_t value) {
    std::memcpy(memory + addr, &value, sizeof(value));
  }

  uint64_t reg(uint64_t offset) const { return read(FSA_MMIO_BASE + offset); }

  void set_reg(uint64_t offset, uint64_t value) {
    write(FSA_MMIO_BASE + offset, value);
  }

  // Caller holds dma_mutex. An IOVA can name a subrange of a mapping.
  uint8_t *host_address(uint64_t addr, uint64_t size) {
    auto next = mappings.upper_bound(addr);
    if (next == mappings.begin()) return nullptr;
    auto &[base, mapping] = *std::prev(next);
    if (!in_range(addr, size, base, mapping.size)) return nullptr;
    return mapping.host + (addr - base);
  }

  FsaCompletionResult copy(const MemoryCopyPacket &p) {
    const auto result = fsa_validate_copy(&p, kGlobalAllocBase);
    if (result != FSA_COMPLETION_RESULT_SUCCESS || !p.size) return result;
    std::lock_guard lock(dma_mutex);
    const auto src = p.src_domain == kFsaMemoryDomainDevice
                         ? memory + p.src_addr
                         : host_address(p.src_addr, p.size);
    const auto dst = p.dst_domain == kFsaMemoryDomainDevice
                         ? memory + p.dst_addr
                         : host_address(p.dst_addr, p.size);
    if (!src || !dst) return kFsaMemoryCopyStatusDmaBusError;
    std::memcpy(dst, src, p.size);
    return FSA_COMPLETION_RESULT_SUCCESS;
  }

  // Mirrors the ROM descriptor handshake. The software CP implements the
  // command ABI itself and does not execute the uploaded firmware.
  void boot() {
    const auto addr = reg(FSA_CP_OFF_FW_HOST_ADDR);
    const auto size = reg(FSA_CP_OFF_FW_SIZE);
    auto fault = kFsaFirmwareFaultNone;
    if (!addr || size > FSA_CP_TCM_SIZE) {
      fault = kFsaFirmwareFaultBootDescriptor;
    } else {
      std::lock_guard lock(dma_mutex);
      if (const auto src = host_address(addr, size)) {
        std::memcpy(memory + FSA_FIRMWARE_STAGING_BASE, src, size);
        std::memcpy(memory + FSA_CP_TCM_BASE, src, size);
      } else {
        fault = kFsaFirmwareFaultBootDma;
      }
    }
    set_reg(FSA_CP_OFF_FW_HOST_ADDR, 0);
    set_reg(FSA_CP_OFF_FW_SIZE, 0);
    set_reg(FSA_CP_OFF_FW_FAULT_CODE, fault);
    if (fault != kFsaFirmwareFaultNone) {
      set_reg(FSA_CP_OFF_FW_STATUS, kFsaFirmwareStatusFault);
      return;
    }
    const auto generation = reg(FSA_CP_OFF_FW_BOOT_GENERATION);
    set_reg(FSA_CP_OFF_FW_BOOT_GENERATION,
            generation == UINT64_MAX ? 1 : generation + 1);
    set_reg(FSA_CP_OFF_FW_ABI_VERSION, FSA_COMMAND_ABI_VERSION_V3);
    set_reg(FSA_CP_OFF_FW_STATUS, kFsaFirmwareStatusReady);
  }

  // Return the slot address only while this allocation still owns it.
  uint64_t pending_slot(FsaCompletionToken token) const {
    if (!fsa_completion_token_has_valid_slot(token) ||
        fsa_completion_token_boot_generation(token) !=
            uint16_t(reg(FSA_CP_OFF_FW_BOOT_GENERATION)))
      return 0;
    const uint64_t addr =
        FSA_COMPLETION_POOL_BASE +
        fsa_completion_token_slot_index(token) * FSA_COMPLETION_SLOT_BYTES;
    return read(addr) == fsa_completion_slot_encode(
                             fsa_completion_token_alloc_tag(token),
                             FSA_COMPLETION_RESULT_PENDING)
               ? addr
               : 0;
  }

  FsaCompletionResult execute(const Packet &p) {
    switch (p.header_only_packet.header) {
      case kKernelDispatchPacketHeader:
        return dispatch_kernel(engine.get(), memory, p.kernel_dispatch_packet);
      case kMemoryCopyPacketHeader:
        return copy(p.memory_copy_packet);
      case kCacheFlushPacketHeader:
      case kCacheInvalidatePacketHeader: {
        const auto &op = p.cache_operation_packet;
        if (op.size && (!op.addr || op.addr > UINT64_MAX - op.size))
          return FSA_COMPLETION_RESULT_COMMAND_FAILURE_MIN;
        // All access paths use the same coherent host backing.
        return FSA_COMPLETION_RESULT_SUCCESS;
      }
      case kBarrierPacketHeader:
        return FSA_COMPLETION_RESULT_SUCCESS;
      default:
        return FSA_COMPLETION_RESULT_COMMAND_FAILURE_MIN;
    }
  }

  void run() {
    std::unique_lock lock(mutex);
    for (;;) {
      doorbell.wait(lock, [this] {
        const auto status = reg(FSA_CP_OFF_FW_STATUS);
        return stopping || resetting || status == kFsaFirmwareStatusBooting ||
               (status == kFsaFirmwareStatusReady &&
                reg(FSA_CP_OFF_RD_PTR) != reg(FSA_CP_OFF_WR_PTR));
      });
      if (stopping) return;
      if (resetting) {
        for (auto r : {FSA_CP_OFF_RD_PTR, FSA_CP_OFF_WR_PTR,
                       FSA_CP_OFF_FW_HOST_ADDR, FSA_CP_OFF_FW_SIZE})
          set_reg(r, 0);
        set_reg(FSA_CP_OFF_FW_STATUS, kFsaFirmwareStatusReset);
        resetting = false;
        continue;
      }
      if (reg(FSA_CP_OFF_FW_STATUS) == kFsaFirmwareStatusBooting) {
        boot();
        continue;
      }
      const auto index = reg(FSA_CP_OFF_RD_PTR);
      Packet packet;
      std::memcpy(&packet, memory + FSA_CMD_RING_BASE + index * sizeof(packet),
                  sizeof(packet));
      set_reg(FSA_CP_OFF_RD_PTR, (index + 1) % FSA_CMD_RING_ENTRIES);
      const auto token = packet.header_only_packet.completion_token;
      if (!pending_slot(token)) continue;

      lock.unlock();
      FsaCompletionResult result = FSA_COMPLETION_RESULT_COMMAND_FAILURE_MIN;
      try {
        result = execute(packet);
      } catch (const std::exception &) {
        // A host resource failure must always retire the command.
      }
      lock.lock();
      if (const auto slot = pending_slot(token)) {
        write(slot, fsa_completion_slot_encode(
                        fsa_completion_token_alloc_tag(token), result));
      }
    }
  }

  int init() {
    std::lock_guard lock(mutex);
    if (memory) return -1;
#ifdef SIMTSIM_REAL_MAPPED_MEMORY
    engine.reset(simtsim_create_mapped_device(&memory, kBackingSize,
                                              &kKernelResources, kRegions,
                                              std::size(kRegions)));
    if (!engine) return -1;
    std::memset(memory + FSA_MMIO_BASE, 0, FSA_MMIO_SIZE);
#else
    // The pinned CPU-only library cannot honor other configurations.
    if (auto config = std::getenv("SIMTSIM_CONFIG");
        config && *config && std::strcmp(config, "aot"))
      return -1;
    // Materialize pages on first access, keeping absolute guest addresses for
    // instruction fetch, ordinary accesses, AMOs, and host DMA.
    auto backing = mmap(nullptr, kBackingSize, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (backing == MAP_FAILED) return -1;
    memory = static_cast<uint8_t *>(backing);
    const SimtsimRealMemory shared{memory, kBackingSize, validate_access,
                                   nullptr};
    engine.reset(simtsim_create_loaded_device(&shared, &kKernelResources));
    if (!engine) {
      release_resources();
      return -1;
    }
#endif
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_ABI_VERSION,
          FSA_SYSTEM_INFO_ABI_VERSION);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_LENGTH,
          FSA_SYSTEM_INFO_LENGTH);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_NUM_SM, 1);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_THREADS_PER_WARP,
          kThreadsPerWarp);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_WARPS_PER_CORE,
          kWarpsPerCore);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_LOCAL_MEM_SIZE,
          FSA_LMEM_SIZE);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_SHARED_CACHE_SIZE,
          0x20000);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_CACHE_BLOCK_SIZE, 64);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_GLOBAL_ALLOC_BASE,
          kGlobalAllocBase);
    write(FSA_SYSTEM_INFO_BASE + FSA_SYSTEM_INFO_OFF_TIMEBASE_FREQUENCY,
          FSA_SYSTEM_FREQUENCY);
    set_reg(FSA_CP_OFF_CMD_RING_BASE, FSA_CMD_RING_BASE);
    set_reg(FSA_CP_OFF_CMD_SIZE, sizeof(Packet));
    set_reg(FSA_CP_OFF_CMD_RING_SIZE, FSA_CMD_RING_ENTRIES);
    stopping = resetting = false;
    try {
      worker = std::thread(&Device::run, this);
    } catch (const std::system_error &) {
      release_resources();
      return -1;
    }
    return 0;
  }

  void release_resources() {
    engine.reset();
#ifndef SIMTSIM_REAL_MAPPED_MEMORY
    munmap(memory, kBackingSize);
#endif
    memory = nullptr;
  }

  void close() {
    {
      std::lock_guard lock(mutex);
      if (!memory) return;
      stopping = true;
      simtsim_request_stop(engine.get());
      doorbell.notify_one();
    }
    if (worker.joinable()) worker.join();
    std::scoped_lock lock(mutex, dma_mutex);
    release_resources();
    mappings.clear();
    next_dma = kBackingSize;
  }

  ~Device() { close(); }
};

Device &device() {
  static Device instance;
  return instance;
}

int mmio(uint64_t offset, int64_t value, uint64_t *result) {
  auto &d = device();
  std::lock_guard lock(d.mutex);
  if (!d.memory || d.stopping || offset % 8 ||
      !in_range(offset, 8, FSA_CP_OFF_RESET, FSA_CP_CSR_SIZE))
    return -1;
  if (result) {
    *result = d.reg(offset);
    return 0;
  }
  switch (offset) {
    case FSA_CP_OFF_WR_PTR:
      if (uint64_t(value) >= FSA_CMD_RING_ENTRIES) return -1;
      break;
    case FSA_CP_OFF_FW_HOST_ADDR:
      break;
    case FSA_CP_OFF_FW_SIZE:
      if (d.reg(FSA_CP_OFF_FW_STATUS) != kFsaFirmwareStatusReset) return -1;
      if (value) d.set_reg(FSA_CP_OFF_FW_STATUS, kFsaFirmwareStatusBooting);
      break;
    default:
      return -1;
  }
  d.set_reg(offset, value);
  d.doorbell.notify_one();
  return 0;
}

int reset() {
  auto &d = device();
  std::lock_guard lock(d.mutex);
  if (!d.memory || d.stopping) return -1;
  d.resetting = true;
  d.doorbell.notify_one();
  return 0;
}

int get(uintptr_t addr, void *out, size_t size) {
  auto &d = device();
  std::lock_guard lock(d.mutex);
  if (!out || !d.memory || d.stopping ||
      !(in_range(addr, size, FSA_SYSTEM_INFO_BASE, FSA_SYSTEM_INFO_LENGTH) ||
        in_range(addr, size, FSA_CP_CSR_BASE, FSA_CP_CSR_SIZE) ||
        in_range(addr, size, FSA_SCRATCH_BASE, FSA_SCRATCH_SIZE)))
    return -1;
  std::memcpy(out, d.memory + addr, size);
  return 0;
}

int write_scratch(uintptr_t addr, const void *src, size_t size) {
  auto &d = device();
  std::lock_guard lock(d.mutex);
  if (!src || !d.memory || d.stopping ||
      !in_range(addr, size, FSA_SCRATCH_BASE, FSA_SCRATCH_SIZE))
    return -1;
  std::memcpy(d.memory + addr, src, size);
  return 0;
}

int map(void *host, size_t size, uint64_t *addr) {
  auto &d = device();
  std::scoped_lock lock(d.mutex, d.dma_mutex);
  if (!d.memory || d.stopping || !addr) return -1;
  if (size == 0) {
    // The command still enters the FIFO, but the CP never uses its address.
    *addr = 0;
    return 0;
  }
  if (!host || size > UINT64_MAX - d.next_dma) return -1;
  try {
    d.mappings.emplace(d.next_dma, Mapping{static_cast<uint8_t *>(host), size});
  } catch (const std::bad_alloc &) {
    return -1;
  }
  *addr = d.next_dma;
  d.next_dma += size;
  return 0;
}

void unmap(uint64_t addr, size_t size) {
  if (size == 0) return;
  auto &d = device();
  std::lock_guard lock(d.dma_mutex);
  auto it = d.mappings.find(addr);
  if (it != d.mappings.end() && it->second.size == size) d.mappings.erase(it);
}

int time_ns(uint64_t *now) {
  if (!now) return -1;
  *now = std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
             .count();
  return 0;
}

}  // namespace

const Backend kSimtsimBackend = {
    .name = "simtsim",
    .init =
        [] {
          return device().init();
        },
    .probe =
        [] {
          return 0;
        },
    .mmio = mmio,
    .cp_reset = reset,
    .copy_to_scratchpad = write_scratch,
    .copy_from_scratchpad =
        [](uintptr_t addr, void *out, size_t size) {
          return in_range(addr, size, FSA_SCRATCH_BASE, FSA_SCRATCH_SIZE)
                     ? get(addr, out, size)
                     : -1;
        },
    .get = get,
    .dma_map = map,
    .dma_unmap = unmap,
    .poll_backoff =
        [](uint64_t *now) {
          std::this_thread::sleep_for(std::chrono::microseconds(10));
          return time_ns(now);
        },
    .time_ns = time_ns,
    .annotate =
        [](uintptr_t, const char *, size_t) {
          return 0;
        },
    .abort =
        [] {
          device().close();
        },
    .cleanup =
        [] {
          device().close();
        },
};

}  // namespace formosa::real
