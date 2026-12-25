#include "runtime/host.h"
#include <atomic>
#include <chrono>
#include "runtime/platform/platform.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>
#include <thread>
#include "runtime/hw/hw.h"
#include "runtime/event_scheduler.h"
#include "runtime/os_thread.h"
#include "runtime/virtual_disc.h"

using namespace nwii::runtime;

namespace nwii::runtime {
    std::string read_guest_string(CPUContext &ctx, uint32_t addr, int max_len = 256);
    bool valid_callback(uint32_t cb);
}

#include "runtime/ios_device.h"
#include "runtime/ios_kernel.h"
#include "runtime/devices.h"
#include <iostream>
#include <vector>

extern "C" void run_game(nwii::runtime::CPUContext &ctx);

static uint32_t phys_to_virt(uint32_t addr) {
  if (addr == 0)
    return 0;
  if (addr >= 0x80000000 && addr < 0x94000000)
    return addr;
  if (addr >= 0x00800000 && addr < 0x04000000)
    return addr | 0x90000000;
  if (addr < 0x00800000)
    return addr | 0x80000000;
  if (addr >= 0x10000000 && addr < 0x14000000)
    return addr | 0x90000000;
  return addr;
}

std::string nwii::runtime::read_guest_string(CPUContext &ctx, uint32_t addr,
                                     int max_len) {
  std::string path;
  if (addr == 0) {
    std::cout << "[HLE IOS] read_guest_string: null address! pc=0x" << std::hex
              << ctx.pc << " lr=0x" << ctx.lr << std::dec << std::endl;
    return path;
  }
  uint32_t vaddr = phys_to_virt(addr);
  if (vaddr >= 0x80000000 && vaddr < 0x94000000) {
    for (int i = 0; i < max_len; ++i) {
      char c = ctx.mmu.read8(vaddr + i);
      if (c == '\0')
        break;
      if (c >= 32 && c <= 126)
        path += c;
    }
    if (path.empty()) {
      std::cout << "[HLE IOS] read_guest_string: string at 0x" << std::hex
                << addr << " (vaddr 0x" << vaddr
                << ") is empty (first char is 0x" << (int)ctx.mmu.read8(vaddr)
                << ") pc=0x" << ctx.pc << " lr=0x" << ctx.lr << std::dec
                << std::endl;
    }
  } else {
    std::cout << "[HLE IOS] read_guest_string: invalid translated address 0x"
              << std::hex << vaddr << " (orig: 0x" << addr << ") pc=0x"
              << ctx.pc << " lr=0x" << ctx.lr << std::dec << std::endl;
  }
  return path;
}

static constexpr int32_t IPC_EIO = -8;


static constexpr uint32_t IPC_POOL_BASE = 0x93EE0000;
static constexpr uint32_t IPC_SLOT_SIZE = 128; 
static constexpr uint32_t IPC_POOL_SLOTS = 64;
static uint32_t ipc_pool_next = 0; 




static uint32_t ios_guest_heap_ptr = 0x93E40000;
static uint32_t ios_ipc_heap_ptr = 0x93E00000;

static uint32_t ios_guest_alloc(CPUContext &ctx, uint32_t size, uint32_t align,
                                int heap_id = 0) {
  if (align < 32)
    align = 32;
  
  uint32_t &heap =
      (heap_id == 0 && size <= 128) ? ios_ipc_heap_ptr : ios_guest_heap_ptr;
  heap = (heap + align - 1) & ~(align - 1);
  uint32_t ptr = heap;
  heap += (size + align - 1) & ~(align - 1);
  for (uint32_t i = 0; i < size; ++i)
    ctx.mmu.write8(ptr + i, 0);
  return ptr;
}

static uint32_t ipc_pool_alloc(CPUContext &ctx) {
  uint32_t slot = ipc_pool_next;
  ipc_pool_next = (ipc_pool_next + 1) % IPC_POOL_SLOTS;
  uint32_t ptr = IPC_POOL_BASE + slot * IPC_SLOT_SIZE;
  
  for (uint32_t i = 0; i < IPC_SLOT_SIZE; ++i)
    ctx.mmu.write8(ptr + i, 0);
  return ptr;
}


bool nwii::runtime::valid_callback(uint32_t cb) {
  return cb != 0 && cb != 0xFFFFFFFFu && cb >= 0x80000000u && cb < 0x82000000u;
}

static std::shared_ptr<std::ifstream> g_disc_file;
static bool g_disc_is_wbfs = false;
static uint32_t g_wbfs_block_size = 0;
static std::vector<uint16_t> g_wbfs_bat;

static bool init_wbfs(const std::filesystem::path &path) {
  auto file = std::make_shared<std::ifstream>(path, std::ios::binary);
  if (!file->is_open())
    return false;

  char magic[4];
  file->read(magic, 4);
  if (magic[0] != 'W' || magic[1] != 'B' || magic[2] != 'F' ||
      magic[3] != 'S') {
    return false;
  }

  uint8_t shift;
  file->read(reinterpret_cast<char *>(&shift), 1);
  g_wbfs_block_size = 1u << (shift + 17);

  file->seekg(0, std::ios::end);
  size_t file_size = file->tellg();
  file->seekg(0x100, std::ios::beg);

  size_t num_entries = (file_size - 0x100) / 2;
  if (num_entries > 65536)
    num_entries = 65536;

  g_wbfs_bat.resize(num_entries);
  for (size_t i = 0; i < num_entries; ++i) {
    uint16_t entry;
    file->read(reinterpret_cast<char *>(&entry), 2);
    g_wbfs_bat[i] = ((entry >> 8) & 0xFF) | ((entry << 8) & 0xFF00);
  }

  g_disc_file = file;
  g_disc_is_wbfs = true;
  std::cout << "[HLE IOS] Opened WBFS: " << path
            << " block_size=" << g_wbfs_block_size << std::endl;
  return true;
}

static void init_iso(const std::filesystem::path &path) {
  g_disc_file = std::make_shared<std::ifstream>(path, std::ios::binary);
  if (g_disc_file->is_open()) {
    g_disc_is_wbfs = false;
    std::cout << "[HLE IOS] Opened ISO: " << path << std::endl;
  }
}

static std::shared_ptr<std::ifstream> get_disc_file() {
  if (!g_disc_file) {
    auto &cfg = Config::get();
    std::filesystem::path game_dir(cfg.game_dir);
    std::filesystem::path p;

    p = game_dir / "disc.iso";
    if (std::filesystem::exists(p)) {
      init_iso(p);
      return g_disc_file;
    }
    p = game_dir / "game.iso";
    if (std::filesystem::exists(p)) {
      init_iso(p);
      return g_disc_file;
    }
    p = game_dir.parent_path() / "game.iso";
    if (std::filesystem::exists(p)) {
      init_iso(p);
      return g_disc_file;
    }
    p = game_dir.parent_path() / "disc.iso";
    if (std::filesystem::exists(p)) {
      init_iso(p);
      return g_disc_file;
    }

    if (std::filesystem::exists(game_dir)) {
      for (const auto &entry : std::filesystem::directory_iterator(game_dir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".wbfs") {
          if (init_wbfs(entry.path()))
            return g_disc_file;
        }
      }
    }
    if (std::filesystem::exists(game_dir.parent_path())) {
      for (const auto &entry :
           std::filesystem::directory_iterator(game_dir.parent_path())) {
        if (entry.is_regular_file() && entry.path().extension() == ".wbfs") {
          if (init_wbfs(entry.path()))
            return g_disc_file;
        }
      }
    }
  }
  return g_disc_file;
}

static void read_disc_data(uint8_t *dst, uint64_t offset, uint32_t length) {
  
  auto &vd = VirtualDisc::get();
  if (!vd.valid())
    vd.init(Config::get().game_dir);
  if (vd.valid() && vd.read(offset, length, dst))
    return;

  auto file = get_disc_file();
  if (!file || !file->is_open()) {
    std::memset(dst, 0, length);
    return;
  }

  if (!g_disc_is_wbfs) {
    file->seekg(offset);
    file->read(reinterpret_cast<char *>(dst), length);
  } else {
    uint32_t done = 0;
    while (done < length) {
      uint64_t block_idx = (offset + done) / g_wbfs_block_size;
      uint32_t block_off = (offset + done) % g_wbfs_block_size;
      uint32_t chunk =
          std::min<uint32_t>(length - done, g_wbfs_block_size - block_off);

      if (block_idx < g_wbfs_bat.size() && g_wbfs_bat[block_idx] != 0) {
        uint64_t phys =
            (uint64_t)g_wbfs_bat[block_idx] * g_wbfs_block_size + block_off;
        file->seekg(phys);
        file->read(reinterpret_cast<char *>(dst + done), chunk);
      } else {
        std::memset(dst + done, 0, chunk);
      }
      done += chunk;
    }
  }
}

namespace nwii {
namespace runtime {

struct PendingCallback {
  uint32_t callback;
  uint32_t arg1;
  uint32_t arg2;
};

static std::vector<PendingCallback> g_pending_callbacks;



} 
} 

static void di_read_internal(nwii::runtime::MMU *mmu, uint32_t inbuf, uint32_t outbuf,
                             uint32_t callback, uint32_t userdata,
                             bool is_async, uint32_t out_size = 0) {
  
  uint32_t cmd = 0, transferSize = 0, addr = 0, length = 0;
  uint64_t offset = 0;

  uint32_t ipc_ptr = phys_to_virt(inbuf);

  if (ipc_ptr >= 0x80000000 && ipc_ptr < 0x94000000) {
    uint32_t raw_cmd = mmu->read32(ipc_ptr + 0x00);
    cmd = raw_cmd >> 24; 
    if (cmd == 1) {
      cmd = 0x12; 
    } else if (cmd == 0) {
      
      if (raw_cmd == 0x20)
        cmd = 0x20;
    }

    transferSize = mmu->read32(ipc_ptr + 0x04);
    addr = mmu->read32(ipc_ptr + 0x08);

    uint32_t val10 = mmu->read32(ipc_ptr + 0x10);
    uint32_t val14 = mmu->read32(ipc_ptr + 0x14);

    if (nwii::runtime::Config::get().platform ==
        nwii::runtime::Platform::GameCube) {
      offset = ((uint64_t)val14) << 2; 
    } else {
      
      offset = (((uint64_t)(val10 & 0xFFFF) << 32) | val14) << 2;
    }

    length = mmu->read32(ipc_ptr + 0x18);
  }
  
  if (addr == 0 && outbuf != 0) {
      addr = outbuf;
  }

  std::cout << "[HLE IOS] DI_Read" << (is_async ? "Async" : "") << ": inbuf=0x"
            << std::hex << inbuf << " cmd=0x" << cmd
            << " transferSize=" << std::dec << transferSize << " addr=0x"
            << std::hex << addr << " cb=0x" << callback << " offset=0x"
            << offset << " length=" << std::dec << length << " outbuf=0x" << std::hex << outbuf << std::endl;

  bool use_defaults =
      (cmd != 0x20 && cmd != 0x12 && cmd != 0x95 && cmd != 0x71 && cmd != 0x72 && cmd != 0x96 && cmd != 0xe3) || (offset > 0x1FFFFFFFFFFULL);

  if (use_defaults) {
    std::cout << "[HLE IOS] DI_Read: Using defaults (invalid structure)"
              << std::endl;
    cmd = 0x20;
    transferSize = 2;
    offset = 0;
    length = 0x440;
  }

  uint32_t buf_ptr = phys_to_virt(addr);
  uint32_t total_length = transferSize * 2048;
  if (length > 0 && length < total_length)
    total_length = length;
  if (total_length == 0 && length > 0)
    total_length = length;
  if (total_length == 0)
    total_length = 0x440;
  
  if (out_size > 0 && total_length > out_size)
    total_length = out_size;

  std::cout << "[HLE IOS] DI_Read final: offset=0x" << std::hex
            << (uint32_t)offset << " total_length=" << std::dec << total_length
            << " buf_ptr=0x" << std::hex << buf_ptr << std::dec << std::endl;

  auto file = get_disc_file();
  bool success = false;
  uint32_t bytes_read = 0;
  bool have_media = (file && file->is_open()) || VirtualDisc::get().valid();

  if (have_media && buf_ptr != 0 && total_length > 0) {
    std::vector<uint8_t> temp(total_length);
    read_disc_data(temp.data(), (uint32_t)offset, total_length);
    bytes_read = total_length;
    for (uint32_t i = 0; i < bytes_read; i++)
      mmu->write8(buf_ptr + i, temp[i]);
    std::cout << "[DI] Read " << bytes_read << " bytes" << std::endl;
    success = true;
  } else if (buf_ptr != 0) {
    if (offset == 0) {
      const std::string& gid = Config::get().game_id;
      for (uint32_t i = 0; i < total_length; i++) mmu->write8(buf_ptr + i, 0);
      for (int i = 0; i < (int)gid.size() && i < 4; i++)
        mmu->write8(buf_ptr + i, (uint8_t)gid[i]);
      mmu->write32(buf_ptr + 0x18, 0x5D1C9EA3);
      std::cout << "[DI] Faked disc header (" << gid << ")" << std::endl;
      success = true;
      bytes_read = total_length;
    } else {
      
      std::cout << "[DI] No disc file, zeroing out read buffer of size " << total_length << std::endl;
      for (uint32_t i = 0; i < total_length; i++) mmu->write8(buf_ptr + i, 0);
      success = true;
      bytes_read = total_length;
    }
  }
}

void di_read_internal_shared(nwii::runtime::MMU* mmu, uint32_t inbuf, uint32_t outbuf,
                              uint32_t callback, uint32_t userdata, bool is_async,
                              uint32_t out_size) {
    di_read_internal(mmu, inbuf, outbuf, callback, userdata, is_async, out_size);
}

extern "C" {
void IOS_Open(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_open(ctx);
}

void IOS_OpenAsync(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_open_async(ctx);
}

void IOS_Close(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_close(ctx);
}

void IOS_Read(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_read(ctx);
}

void IOS_Write(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_write(ctx);
}

void IOS_Ioctl(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_ioctl(ctx);
}

void IOS_Ioctlv(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_ioctlv(ctx);
}

void iosAlloc(CPUContext &ctx) {
  uint32_t heap_id = ctx.gpr[3];
  uint32_t size = ctx.gpr[4];
  uint32_t align = ctx.gpr[5];
  uint32_t ptr = ios_guest_alloc(ctx, size, align, heap_id);
  std::cout << "[HLE IOS] iosAlloc: heap=" << heap_id << " size=" << size
            << " align=" << align << " -> ptr=0x" << std::hex << ptr << " LR=0x" << ctx.lr << std::dec
            << std::endl;
  ctx.gpr[3] = ptr;
  ctx.pc = ctx.lr;
}


void iosFree(CPUContext &ctx) {
  uint32_t heap_id = ctx.gpr[3];
  uint32_t ptr = ctx.gpr[4];
  std::cout << "[HLE IOS] iosFree: heap=" << heap_id << " ptr=0x" << std::hex
            << ptr << " LR=0x" << ctx.lr << std::dec << std::endl;
  ctx.gpr[3] = 0; 
  ctx.pc = ctx.lr;
}

void IOS_IoctlAsync(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_ioctl_async(ctx);
}

void IOS_IoctlvAsync(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_ioctlv_async(ctx);
}

void IOS_Seek(CPUContext &ctx) {
  if (Config::get().platform == Platform::GameCube) {
    ctx.gpr[3] = -1;
    ctx.pc = ctx.lr;
    return;
  }
  int32_t fd = (int32_t)ctx.gpr[3];
  int32_t offset = (int32_t)ctx.gpr[4];
  int32_t whence = (int32_t)ctx.gpr[5];

  int32_t result = IOSKernel::get().seek(ctx, fd, offset, whence);
  ctx.gpr[3] = result;
  ctx.pc = ctx.lr;
}

void IOS_CloseAsync(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_close_async(ctx);
}

void IOS_ReadAsync(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_read_async(ctx);
}

void IOS_WriteAsync(CPUContext &ctx) {
    nwii::runtime::platform::IPlatform::get().ios_write_async(ctx);
}

void IOS_SeekAsync(CPUContext &ctx) {
  if (Config::get().platform == Platform::GameCube) {
    ctx.gpr[3] = -1;
    ctx.pc = ctx.lr;
    return;
  }
  int32_t fd = (int32_t)ctx.gpr[3];
  int32_t offset = (int32_t)ctx.gpr[4];
  int32_t whence = (int32_t)ctx.gpr[5];
  uint32_t callback = ctx.gpr[6];
  uint32_t userdata = ctx.gpr[7];

  int32_t result = IOSKernel::get().seek(ctx, fd, offset, whence);

  if (valid_callback(callback)) {
    ctx.queue_callback(callback, result, userdata);
  }

  ctx.gpr[3] = IPC_OK;
  ctx.pc = ctx.lr;
}

} 

namespace nwii {
namespace runtime {
extern MMU *g_mmu;
}
} 

extern "C" int32_t handle_ios_ipc(CPUContext& ctx, uint32_t request_addr) {
  if (!nwii::runtime::g_mmu)
    return 0;

  

  uint32_t virt_addr = request_addr;
  if (virt_addr < 0x01800000) {
    virt_addr |= 0x80000000;
  } else if (virt_addr >= 0x10000000 && virt_addr < 0x14000000) {
    virt_addr = (virt_addr & 0x03FFFFFF) | 0x90000000;
  }

  // IOS IPC request layout (Dolphin IOS::HLE):
  
  uint32_t cmd = nwii::runtime::g_mmu->read32(virt_addr);
  int32_t result = IPC_OK;

  if (cmd == 1) { 
    
    uint32_t path_addr = nwii::runtime::g_mmu->read32(virt_addr + 0x0C);
    uint32_t mode = nwii::runtime::g_mmu->read32(virt_addr + 0x10);
    
    if (path_addr < 0x01800000)
      path_addr |= 0x80000000;
    else if (path_addr >= 0x10000000 && path_addr < 0x14000000)
      path_addr = (path_addr & 0x03FFFFFF) | 0x90000000;

    std::string path;
    for (int i = 0; i < 64; ++i) {
      char c = (char)ctx.mmu.read8(path_addr + i);
      if (c == '\0') break;
      path += c;
    }
    result = IOSKernel::get().open(ctx, path, mode);
    std::cout << "[HW IPC] Open path='" << path << "' -> fd=" << result << "\n";
  } else if (cmd == 2) { 
    uint32_t fd = ctx.mmu.read32(virt_addr + 0x08);
    result = IOSKernel::get().close(ctx, fd);
  } else if (cmd == 3) { 
    uint32_t fd = ctx.mmu.read32(virt_addr + 0x08);
    uint32_t buf = ctx.mmu.read32(virt_addr + 0x0C);
    uint32_t len = ctx.mmu.read32(virt_addr + 0x10);
    result = IOSKernel::get().read(ctx, fd, buf, len);
  } else if (cmd == 4) { 
    uint32_t fd = ctx.mmu.read32(virt_addr + 0x08);
    uint32_t buf = ctx.mmu.read32(virt_addr + 0x0C);
    uint32_t len = ctx.mmu.read32(virt_addr + 0x10);
    result = IOSKernel::get().write(ctx, fd, buf, len);
  } else if (cmd == 5) { 
    uint32_t fd = ctx.mmu.read32(virt_addr + 0x08);
    int32_t offset = (int32_t)ctx.mmu.read32(virt_addr + 0x0C);
    int32_t whence = (int32_t)ctx.mmu.read32(virt_addr + 0x10);
    result = IOSKernel::get().seek(ctx, fd, offset, whence);
  } else if (cmd == 6) { 
    uint32_t fd = ctx.mmu.read32(virt_addr + 0x08);
    uint32_t ioctl_cmd = ctx.mmu.read32(virt_addr + 0x0C);
    uint32_t in_buf = ctx.mmu.read32(virt_addr + 0x10);
    uint32_t in_size = ctx.mmu.read32(virt_addr + 0x14);
    uint32_t out_buf = ctx.mmu.read32(virt_addr + 0x18);
    uint32_t out_size = ctx.mmu.read32(virt_addr + 0x1C);

    std::cout << "[HW IPC] Ioctl fd=" << fd << " cmd=0x" << std::hex << ioctl_cmd << std::dec << "\n";

    IpcRequest req{};
    req.fd = fd;
    req.req_addr = virt_addr;
    req.ioctl_cmd = ioctl_cmd;
    req.in_buf = in_buf;
    req.in_size = in_size;
    req.out_buf = out_buf;
    req.out_size = out_size;
    result = IOSKernel::get().ioctl(ctx, req);
  } else if (cmd == 7) { 
    uint32_t fd = ctx.mmu.read32(virt_addr + 0x08);
    uint32_t ioctl_cmd = ctx.mmu.read32(virt_addr + 0x0C);
    uint32_t arg_in = ctx.mmu.read32(virt_addr + 0x10);
    uint32_t arg_out = ctx.mmu.read32(virt_addr + 0x14);
    uint32_t arg_array = ctx.mmu.read32(virt_addr + 0x18);

    IpcRequest req{};
    req.cmd = cmd;
    req.fd = fd;
    req.req_addr = virt_addr;
    req.ioctl_cmd = ioctl_cmd;
    req.arg_cnt_in = arg_in;
    req.arg_cnt_out = arg_out;

    std::cout << "[HW IPC] Parsed IOCTLV fd=" << fd << " cmd=" << std::hex << ioctl_cmd << std::dec 
              << " in=" << arg_in << " out=" << arg_out << "\n";

    for (uint32_t i = 0; i < arg_in + arg_out; i++) {
        IoctlvVector vec;
        vec.addr = ctx.mmu.read32(arg_array + i * 8);
        vec.len = ctx.mmu.read32(arg_array + i * 8 + 4);
        req.ioctlv_vecs.push_back(vec);
    }

    result = IOSKernel::get().ioctlv(ctx, req);
  }

  std::cout << "[HW IPC] cmd=" << cmd << " virt=0x" << std::hex << virt_addr
            << " -> result=" << (int32_t)result << std::dec << std::endl;

  if (result != -0x70000001) { 
      nwii::runtime::g_mmu->write32(virt_addr + 4, (uint32_t)(int32_t)result);
  }
  return result;
}

namespace nwii {
namespace runtime {

void init_ipc_client(CPUContext &ctx) {
  IOSKernel::get().init();
  nwii::runtime::devices::register_all();
}

bool handle_syscall(CPUContext &ctx) {
  uint32_t syscall_id = ctx.gpr[0];
  uint32_t old_pc = ctx.pc; 

  // A retail game's OS installs its own system call handler at 0x80000C00 (__OSSystemCallVector:
  // mfspr r9,HID0 ... rfi), which only syncs the caches; there `sc` never means "call IOS", and r0 is
  // whatever the caller left in it. Animal Parade hit `sc` with r0 = 0x6C, which ran IOS_IoctlvAsync
  // with garbage arguments (local patch).
  if (ctx.mmu.read32(0x80000C00) == 0x7D30FAA6) {
    if (process_pending_callbacks(ctx))
      return true;
    ctx.pc = old_pc;
    return false;
  }

  switch (syscall_id) {
  case 0x61:
    IOS_Open(ctx);
    break;
  case 0x62:
    IOS_Close(ctx);
    break;
  case 0x63:
    IOS_Read(ctx);
    break;
  case 0x64:
    IOS_Write(ctx);
    break;
  case 0x65:
    IOS_Seek(ctx);
    break;
  case 0x66:
    IOS_Ioctl(ctx);
    break;
  case 0x67:
    IOS_Ioctlv(ctx);
    break;
  case 0x68:
    IOS_OpenAsync(ctx);
    break;
  case 0x69:
    IOS_CloseAsync(ctx);
    break;
  case 0x6A:
    IOS_ReadAsync(ctx);
    break;
  case 0x6B:
    IOS_IoctlAsync(ctx);
    break;
  case 0x6C:
    IOS_IoctlvAsync(ctx);
    break;
  default:

    
    if (process_pending_callbacks(ctx))
      return true;
    break;
  }

  ctx.pc = old_pc; 
  return false;
}

} 
} 

#include "runtime/cpu_context.h"

namespace nwii::runtime {



bool g_ipc_reply_pending = false;

int g_ipc_interrupt_delay = 0;
uint64_t g_ipc_reply_due_tb = 0;
uint64_t g_ipc_reply_due_inst = 0;  // guest instruction count before which it may not arrive  // timebase before which a file reply may not arrive
// a video retrace is due and not yet delivered (see the VI block below)
static std::atomic<bool> s_vi_owed{false};
// Retraces locked to the display (core/main.cpp): when the monitor refreshes at a multiple of
// 60 Hz, the window loop raises one retrace every N refreshes and the 59.94 Hz clock stops.
// The game's frames then keep one place among the refreshes; drifting against them, a finished
// frame landed on either side of a refresh boundary and some reached the screen one refresh
// (8 ms) late (frame times 41/25 ms in town, seen as jitter). NWII_NOVSYNCLOCK=1 turns it off.
std::atomic<bool> g_vi_host_locked{false};
void vi_host_tick() { s_vi_owed = true; }


static constexpr uint32_t CALLBACK_STACK_TOP_DEFAULT = 0x816F0000;

static inline uint32_t get_callback_stack_top() {
    uint32_t v = Config::get().game_profile.callback_stack_top;
    return v ? v : CALLBACK_STACK_TOP_DEFAULT;
}

void hle_drive_thread_queue(CPUContext& ctx) {
    
}



static uint32_t g_fpu_live = 0; // context whose values are in the float registers (0: no one's)
static void fpu_save_to(CPUContext &ctx, uint32_t c);
// The owner, unless the game has cleared that context since (OSClearContext, as a thread ends: it
// zeroes the OS's own note of the owner, 0x800000D8) - its memory may be another's by now.
static uint32_t fpu_owner(CPUContext &ctx) {
  return g_fpu_live && ctx.mmu.read32(0x800000D8) == g_fpu_live ? g_fpu_live : 0;
}
static void hle_save_context_to_guest(CPUContext &ctx, uint32_t c) {
  if (NWII_ENV_FLAG("NWII_SAMPLE")) {
      static int n = 0;
      if (n++ < 40)
          std::cout << "[CtxSave] #" << n << " ctx=0x" << std::hex << c
                    << " srr0<=0x" << ctx.pc << " msr=0x" << ctx.msr
                    << " lr=0x" << ctx.lr << std::dec << "\n";
  }
  for (int i = 0; i < 32; i++)
    ctx.mmu.write32(c + i * 4, ctx.gpr[i]);

  

  ctx.mmu.write16(c + 0x1A2, ctx.mmu.read16(c + 0x1A2) | 0x0002);
  uint32_t cr_val = 0;
  for (int i = 0; i < 8; i++) {
    cr_val |= (ctx.cr[i].lt ? 8u : 0) << (28 - i * 4);
    cr_val |= (ctx.cr[i].gt ? 4u : 0) << (28 - i * 4);
    cr_val |= (ctx.cr[i].eq ? 2u : 0) << (28 - i * 4);
    cr_val |= (ctx.cr[i].so ? 1u : 0) << (28 - i * 4);
  }
  ctx.mmu.write32(c + 0x80, cr_val);
  ctx.mmu.write32(c + 0x84, ctx.lr);
  ctx.mmu.write32(c + 0x88, ctx.ctr);
  ctx.mmu.write32(c + 0x8C, ctx.xer);
  // Floats: saved to the context they belong to, which is not always the interrupted one - while
  // every thread sleeps the OS waits on its idle context, with the last thread's floats still in
  // the registers. (They were saved to the idle context and taken for its own from then on: the
  // thread woke with floats from an earlier save. About one start in 500, the frame time came back
  // as a NaN, the first fade never ended and the screen stayed black.)
  // From here the registers are the handler's, no one's to keep: whichever context resumes loads its own.
  const uint32_t live = fpu_owner(ctx), owner = live ? live : c;
  fpu_save_to(ctx, owner);
  ctx.mmu.write16(owner + 0x1A2, ctx.mmu.read16(owner + 0x1A2) | 0x0001);
  g_fpu_live = 0;
  ctx.mmu.write32(0x800000D8, 0);
  ctx.mmu.write32(c + 0x198, ctx.pc);  
  ctx.mmu.write32(c + 0x19C, ctx.msr); 
  for (int i = 0; i < 8; i++)
    ctx.mmu.write32(c + 0x1A4 + i * 4, ctx.gqr[i]);
}


// The Wii OS switches FPU state lazily: a thread switch leaves MSR[FP] clear,
// and the first float instruction traps (FP unavailable); the handler saves the
// registers into the previous owner's OSContext and loads the new thread's.
// Recompiled code never raises that trap, so float registers leaked between
// threads: one thread's callee-saved f25 came back holding another thread's
// value (NW4R's sin then spun forever on a 2^44 angle).
// The runtime tracks whose values are live in the float registers itself and
// does the handler's work whenever a different context resumes: save the live
// registers into their owner's context (state bit 0x1 = FP saved at +0x1A2),
// load the resuming context's if it has saved ones. NWII_NOLAZYFPU=1 disables.

static void fpu_save_to(CPUContext &ctx, uint32_t c) {
  for (int i = 0; i < 32; i++) {
    uint64_t d;
    std::memcpy(&d, &ctx.fpr[i], 8);
    ctx.mmu.write64(c + 0x90 + i * 8, d);
    std::memcpy(&d, &ctx.ps1[i], 8);
    ctx.mmu.write64(c + 0x1C8 + i * 8, d);
  }
  ctx.mmu.write32(c + 0x194, ctx.fpscr);
}

static void fpu_load_from(CPUContext &ctx, uint32_t c) {
  for (int i = 0; i < 32; i++) {
    uint64_t d = ctx.mmu.read64(c + 0x90 + i * 8);
    std::memcpy(&ctx.fpr[i], &d, 8);
    d = ctx.mmu.read64(c + 0x1C8 + i * 8);
    std::memcpy(&ctx.ps1[i], &d, 8);
  }
  ctx.fpscr = ctx.mmu.read32(c + 0x194);
}

void fpu_lazy_switch(CPUContext &ctx) {
  static const bool off = std::getenv("NWII_NOLAZYFPU") != nullptr;
  if (off) return;
  const uint32_t cur = ctx.mmu.read32(0x800000D4);
  const uint32_t live = fpu_owner(ctx);
  if (cur && cur != live) {
    if (live) {
      fpu_save_to(ctx, live);
      ctx.mmu.write16(live + 0x1A2, ctx.mmu.read16(live + 0x1A2) | 0x0001);
    }
    if (ctx.mmu.read16(cur + 0x1A2) & 0x0001)
      fpu_load_from(ctx, cur);
    g_fpu_live = cur;
    ctx.mmu.write32(0x800000D8, cur);
  }
  ctx.msr |= 0x2000;
}

static bool hle_load_context_from_guest(CPUContext &ctx) {
  uint32_t c = ctx.mmu.read32(0x800000D4);
  if (c == 0)
    return false;
  for (int i = 0; i < 32; i++)
    ctx.gpr[i] = ctx.mmu.read32(c + i * 4);
  uint32_t cr_val = ctx.mmu.read32(c + 0x80);
  for (int i = 0; i < 8; i++) {
    uint32_t nib = (cr_val >> (28 - i * 4)) & 0xF;
    ctx.cr[i].lt = (nib & 8) != 0;
    ctx.cr[i].gt = (nib & 4) != 0;
    ctx.cr[i].eq = (nib & 2) != 0;
    ctx.cr[i].so = (nib & 1) != 0;
  }
  ctx.lr = ctx.mmu.read32(c + 0x84);
  ctx.ctr = ctx.mmu.read32(c + 0x88);
  ctx.xer = ctx.mmu.read32(c + 0x8C);
  // (the floats: fpu_lazy_switch below)
  static const bool no_lazy = std::getenv("NWII_NOLAZYFPU") != nullptr;
  if (no_lazy) fpu_load_from(ctx, c);
  for (int i = 0; i < 8; i++)
    ctx.gqr[i] = ctx.mmu.read32(c + 0x1A4 + i * 4);
  ctx.pc = ctx.mmu.read32(c + 0x198);  
  ctx.msr = ctx.mmu.read32(c + 0x19C); 

  

  
  ctx.mmu.write16(c + 0x1A2, ctx.mmu.read16(c + 0x1A2) & ~0x0002);
  fpu_lazy_switch(ctx);
  return true;
}

int g_trace_after_dec = 0;

void GX_WGPIPE_Publish();  // hle/gx.cpp
bool GX_BlendHeld();
void GX_BlendIdle();

static uint32_t s_timer_polls = 0;  // (see check_timers below)
}  // namespace nwii::runtime
namespace nwii::runtime::hw { extern int g_di_interrupt_delay; }
namespace nwii::runtime {

// The guest OS's idle loop ([hle] idle_loop: the address of its back-edge, e.g. 8025ACE8): no
// thread is ready and the game waits for an interrupt, most often the next retrace. Its polls
// check the clocks every time, and the time spent there is counted for nwii_idle_ns() (the game's
// spare time per frame: hle/ap_gameinterp.cpp's automatic smoothing).
// By default it spins, as the translated loop always did. [hle] idle_sleep = true (or
// NWII_IDLESLEEP=1) sleeps ~0.15 ms per poll instead, saving a core - but a sleep can overrun by
// milliseconds on some machines (a core waking from a power-saving state), and a scheduled event
// serviced more than a period late fires once for all the missed periods: the audio DMA (every
// ~3 ms) then lost blocks and movie sound played slow and crackly on a desktop PC and on a Steam Deck.
// So sleeping stays off until it can be made safe. NWII_IDLESLEEP_US=<n>, NWII_IDLENOMARGIN=1 and
// NWII_IDLELOG=1 are for testing it.
extern "C" uint32_t g_nwii_idle_loop;  // core/config.cpp
extern "C" bool g_nwii_idle_sleep;     // core/config.cpp
static std::atomic<uint64_t> s_idle_ns{0};
extern "C" uint64_t nwii_idle_ns() { return s_idle_ns.load(std::memory_order_relaxed); }
// other waits of the game thread that aren't work either (hle/gx.cpp: for the renderer)
extern "C" void nwii_idle_add(uint64_t ns) { s_idle_ns.fetch_add(ns, std::memory_order_relaxed); }
extern "C" bool nwii_idle_known() { return g_nwii_idle_loop != 0; }
static bool IdlePoll(CPUContext &ctx) {
  if (!g_nwii_idle_loop || ctx.pc != g_nwii_idle_loop) return false;
  if (GX_BlendHeld()) GX_BlendIdle();  // (the game waits: maybe for the commands held back)
  static const bool sleep_on = [] {
    if (const char *e = std::getenv("NWII_IDLESLEEP")) return std::atoi(e) != 0;
    return g_nwii_idle_sleep && !std::getenv("NWII_IDLESPIN");
  }();
  static const bool nomargin = std::getenv("NWII_IDLENOMARGIN") != nullptr;
  static const int ask_us = [] { const char *e = std::getenv("NWII_IDLESLEEP_US"); return e ? std::max(1, std::atoi(e)) : 150; }();
  static double longest_us = 300;  // longest recent sleep, slowly forgotten
  // idle time: the gaps between this loop's polls (a longer gap means the game worked in between)
  static auto last = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  const uint64_t gap = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count();
  last = now;
  if (gap < (sleep_on ? (uint64_t)(longest_us * 2000) : 50000ull)) s_idle_ns.fetch_add(gap, std::memory_order_relaxed);
  if (!sleep_on || s_vi_owed.load(std::memory_order_relaxed) || ctx.vblank_pending || g_ipc_interrupt_delay > 0 ||
      nwii::runtime::hw::g_di_interrupt_delay > 0 || (nwii::runtime::hw::pi_intsr & nwii::runtime::hw::pi_intmr) ||
      ctx.pending_cb_count.load(std::memory_order_relaxed) > 0)
    return true;
  if (!nomargin) {
    const uint64_t tb = ctx.read_timebase(), due = nwii::runtime::EventScheduler::get().next_due();
    const double until_us = due > tb ? (double)(due - tb) * 1e6 / (double)ctx.tb_freq : 0.0;
    if (until_us < longest_us + 250) return true;  // (too close: spin to it)
  }
  const auto t0 = std::chrono::steady_clock::now();
  nwii::runtime::host::SleepUs(ask_us);
  const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
  longest_us = std::max(ns / 1e3, longest_us * 0.999);
  static const bool log = std::getenv("NWII_IDLELOG") != nullptr;
  if (log) {  // NWII_IDLELOG=1: how long the sleeps really take
    static uint64_t n = 0, sum = 0, worst = 0;
    ++n, sum += ns, worst = std::max(worst, ns);
    if (n == 20000) std::printf("[IDLE] sleeps: mean %.0f us, worst %.0f us; margin %.0f us\n", sum / 1e3 / n, worst / 1e3, longest_us + 250), n = sum = worst = 0;
  }
  return true;
}

bool process_pending_callbacks(CPUContext &ctx) {
  const bool idle = IdlePoll(ctx);
  // Fast path: this runs on every dispatch (millions of times a second). With nothing pending
  // and no timer check due, everything below falls through to "return false"; checking that up
  // front skips its debug checks and a 64-bit division (~6% of the game thread in Harmonica Town).
  // Any debug variable read below turns it off.
  static const bool debug_env = std::getenv("NWII_CANARY") || std::getenv("NWII_SAMPLE") ||
                                std::getenv("NWII_LOOPTRACE") || std::getenv("NWII_IPCTRACE") ||
                                std::getenv("NWII_RESCHED") || std::getenv("NWII_NOPOLLFAST");
  if (!debug_env && !idle && ((s_timer_polls + 1) & 7) != 0 && ctx.pc != 0xFFFFFFFC && ctx.pc != 0 &&
      g_trace_after_dec <= 0 && g_ipc_interrupt_delay <= 0 && nwii::runtime::hw::g_di_interrupt_delay <= 0 &&
      !ctx.vblank_pending && !s_vi_owed.load(std::memory_order_relaxed) &&
      (nwii::runtime::hw::pi_intsr & nwii::runtime::hw::pi_intmr) == 0 &&
      ((ctx.msr & 0x8000) == 0 || ctx.pending_cb_count.load(std::memory_order_relaxed) == 0)) {
    ++s_timer_polls;
    return false;
  }
  // NWII_CANARY=<addr>: report the first time the 8 bytes there change
  // (catches writes that bypass the MMU, like DMA or HLE copies).
  {
    static const uint32_t canary = [] {
      const char *e = std::getenv("NWII_CANARY");
      return e ? (uint32_t)std::strtoul(e, nullptr, 16) : 0u;
    }();
    static uint64_t first = 0;
    static bool armed = false, fired = false;
    static uint64_t n = 0;
    if (canary && !fired && (++n & 1023) == 0) {
      const uint64_t v = ctx.mmu.read64(canary);
      if (!armed) { if (v) { first = v; armed = true; } }
      else if (v != first) {
        fired = true;
        std::cout << "[CANARY] 0x" << std::hex << canary << " changed 0x" << first << " -> 0x" << v
                  << " pc=0x" << ctx.pc << " lr=0x" << ctx.lr << std::dec << "\n";
      }
    }
  }

  


  
  if (NWII_ENV_FLAG("NWII_SAMPLE")) {
      static uint32_t last_ee = 0, edges = 0;
      uint32_t ee = ctx.msr & 0x8000;
      if (ee && !last_ee && edges < 8)
          std::cout << "[EEup] #" << ++edges << " pc=0x" << std::hex << ctx.pc
                    << " lr=0x" << ctx.lr << std::dec << "\n";
      last_ee = ee;
  }

  
  if (g_trace_after_dec > 0) {
      static int skip = 20000; 
      if (skip > 0) { skip--; }
      else {
          g_trace_after_dec--;
          std::cout << "[T] 0x" << std::hex << ctx.pc << " lr=0x" << ctx.lr
                    << " r1=0x" << ctx.gpr[1] << " r3=0x" << ctx.gpr[3]
                    << " r29=0x" << ctx.gpr[29] << " sr0=0x" << ctx.srr0
                    << std::dec << "\n";
      }
  }

  {
    static uint32_t trace_pc = []() -> uint32_t {
      const char *e = std::getenv("NWII_LOOPTRACE");
      return e ? (uint32_t)std::strtoul(e, nullptr, 16) : 0;
    }();
    static uint64_t hits = 0;
    if (trace_pc && ctx.pc == trace_pc) {
      if ((hits++ % 200000) == 0)
        std::cout << "[Loop 0x" << std::hex << trace_pc << "] #" << std::dec
                  << hits << " r3=0x" << std::hex << ctx.gpr[3] << " r4=0x"
                  << ctx.gpr[4] << " r5=0x" << ctx.gpr[5] << " r30=0x"
                  << ctx.gpr[30] << " r31=0x" << ctx.gpr[31] << " lr=0x"
                  << ctx.lr << std::dec << "\n";
    }
  }

  {
    static bool sample = std::getenv("NWII_SAMPLE") != nullptr;
    static uint64_t n = 0;
    if (sample && (++n % 400000) == 0)
      std::cout << "[Sample] pc=0x" << std::hex << ctx.pc << " lr=0x" << ctx.lr
                << " r3=0x" << ctx.gpr[3] << std::dec << "\n";
  }

  

  
  if (ctx.pc == 0xFFFFFFFC && !ctx.in_callback) {

    

    
    
    static uint32_t g_resched_addr = []() -> uint32_t {
      const char *e = std::getenv("NWII_RESCHED");
      return e ? (uint32_t)std::strtoul(e, nullptr, 16) : 0;
    }();
    if (ctx.ext_resched_pending && g_resched_addr) {
      ctx.ext_resched_pending = false;
      if (NWII_ENV_FLAG("NWII_SAMPLE")) {
        static int n = 0;
        if (n++ < 12) {
          uint32_t cur = ctx.mmu.read32(0x800000E4);
          std::cout << "[Resched] cur=0x" << std::hex << cur
                    << " prio=" << std::dec << ctx.mmu.read32(cur + 0x2D0)
                    << " r1=0x" << std::hex << ctx.gpr[1] << std::dec << "\n";
        }
      }
      ctx.gpr[3] = 0;
      ctx.lr = 0xFFFFFFFC;
      ctx.pc = g_resched_addr;
      return true;
    }
    ctx.ext_resched_pending = false;
    if (ctx.dispatch_saved_ctx) {
      uint32_t current_thread = ctx.mmu.read32(0x800000E4);
      // A different current thread means the handler rescheduled -- but only
      // if the interrupted context was that thread's own. AI/DSP callbacks run
      // on a temporary context (__AIDHandler switches to one on its stack);
      // resuming the thread there abandoned the callback mid-way and left its
      // busy flag set, which stopped the AX audio frame loop.
      if (current_thread != 0 && current_thread != ctx.dispatch_saved_ctx &&
          ctx.dispatch_saved_is_thread) {
        ctx.mmu.write32(0x800000D4, current_thread);
      } else {
        ctx.mmu.write32(0x800000D4, ctx.dispatch_saved_ctx);
      }
      ctx.dispatch_saved_ctx = 0;
    }
    if (hle_load_context_from_guest(ctx)) {

      

      
      ctx.dec_written_tb = ctx.read_timebase();
      static uint32_t restore_count = 0;
      restore_count++;
      if (ctx.pc == 0 || (restore_count % 64) == 1) {
          std::cout << "[HLE PI] Context restore #" << std::dec << restore_count
                    << " pc=0x" << std::hex << ctx.pc << " r1=0x" << ctx.gpr[1]
                    << " msr=0x" << ctx.msr << std::dec << "\n";
      }
      return true;
    }
  }

  if ((ctx.inst_count % 20000000) == 0) {
      std::cout << "[Heartbeat] PC: 0x" << std::hex << ctx.pc << " LR: 0x" << ctx.lr
                << " intmr=0x" << nwii::runtime::hw::pi_intmr.load()
                << " intsr=0x" << nwii::runtime::hw::pi_intsr.load()
                << " msr=0x" << ctx.msr
                << " dec_h=0x" << ctx.mmu.read32(0x80003020) << "\n";
      // float registers, for diagnosing a guest stuck in a numeric loop
      std::cout << "  [FPR]" << std::dec;
      for (int r = 0; r < 32; r++) std::cout << " f" << r << "=" << ctx.fpr[r];
      // NWII_PEEKR2=<offset>: also show the 8 bytes at r2+offset (small-data constants)
      if (const char *pk = std::getenv("NWII_PEEKR2")) {
        const uint32_t a = ctx.gpr[2] + (int32_t)std::strtol(pk, nullptr, 0);
        std::cout << "\n  [PEEK r2" << pk << "] @0x" << std::hex << a << " = 0x"
                  << ctx.mmu.read32(a) << "_" << ctx.mmu.read32(a + 4) << std::dec;
      }
      std::cout << "\n  [GPR]" << std::hex;
      for (int r = 0; r < 32; r++) std::cout << " r" << std::dec << r << "=0x" << std::hex << ctx.gpr[r];
      std::cout << std::dec << "\n";
      {
          std::cout << "  [ExcTable]";
          for (int i = 0; i < 16; i++) {
              uint32_t h = ctx.mmu.read32(0x80003000 + i * 4);
              if (h) std::cout << " " << i << ":0x" << std::hex << h << std::dec;
          }
          std::cout << "\n";
      }

      
      
      auto dump_thread = [&](uint32_t th, const char *tag) {
          uint16_t state = ctx.mmu.read16(th + 0x2C8);
          uint32_t prio = ctx.mmu.read32(th + 0x2D0);
          uint32_t wqueue = ctx.mmu.read32(th + 0x2DC);
          uint32_t srr0 = ctx.mmu.read32(th + 0x198);
          uint32_t slr = ctx.mmu.read32(th + 0x84);
          std::cout << "  [" << tag << "] 0x" << std::hex << th << " state=" << state
                    << " prio=" << std::dec << prio << " waitq=0x" << std::hex
                    << wqueue << " srr0=0x" << srr0 << " lr=0x" << slr;
          
          uint32_t sp = ctx.mmu.read32(th + 4);
          for (int f = 0; f < 6 && sp != 0 && sp < 0x94000000; ++f) {
              uint32_t ret = ctx.mmu.read32(sp + 4);
              if (ret) std::cout << " <-0x" << std::hex << ret;
              sp = ctx.mmu.read32(sp);
          }
          std::cout << std::dec << "\n";
      };
      
      // NWII_PEEK=addr,words[;addr,words...]
      if (const char *env = std::getenv("NWII_PEEK")) {
          for (const char *q = env; q && *q;) {
              uint32_t peek_addr = (uint32_t)std::strtoul(q, nullptr, 16), peek_words = 8;
              const char *semi = std::strchr(q, ';');
              const char *c = std::strchr(q, ',');
              if (c && (!semi || c < semi))
                  peek_words = (uint32_t)std::strtoul(c + 1, nullptr, 10);
              if (peek_addr) {
                  std::cout << "  [Peek 0x" << std::hex << peek_addr << "]";
                  for (uint32_t i = 0; i < peek_words && i < 32; i++)
                      std::cout << " " << ctx.mmu.read32(peek_addr + i * 4);
                  std::cout << std::dec << "\n";
              }
              q = semi ? semi + 1 : nullptr;
          }
      }
      uint32_t cur = ctx.mmu.read32(0x800000E4);
      if (cur) dump_thread(cur, "CurThread");
      uint32_t th = ctx.mmu.read32(0x800000DC);
      int guard = 0;
      while (th != 0 && guard++ < 16) {
          if (th != cur) dump_thread(th, "Thread");
          th = ctx.mmu.read32(th + 0x2FC);
      }
  }

  
  
  if (ctx.pc == 0) {
      static uint64_t idle_hits = 0;
      if (++idle_hits == 200000) {
          std::cout << "[IDLE] no runnable thread. intmr=0x" << std::hex
                    << nwii::runtime::hw::pi_intmr << " intsr=0x"
                    << nwii::runtime::hw::pi_intsr << " dec_armed="
                    << std::dec << ctx.dec_irq_pending << "\n";
          uint32_t cur = ctx.mmu.read32(0x800000E4);
          uint32_t th = ctx.mmu.read32(0x800000DC);
          int guard = 0;
          while (th != 0 && guard++ < 24) {
              uint16_t state = ctx.mmu.read16(th + 0x2C8);
              uint32_t prio = ctx.mmu.read32(th + 0x2D0);
              uint32_t wq = ctx.mmu.read32(th + 0x2DC);
              uint32_t srr0 = ctx.mmu.read32(th + 0x198);
              std::cout << "  [IdleThread] 0x" << std::hex << th
                        << (th == cur ? "*" : " ") << " state=" << std::dec
                        << state << " prio=" << prio << " waitq=0x" << std::hex
                        << wq << " srr0=0x" << srr0 << std::dec << "\n";
              th = ctx.mmu.read32(th + 0x2FC);
          }
      }
  }

  if (g_ipc_interrupt_delay > 0) {
      g_ipc_interrupt_delay--;
      // a file transfer's reply also waits for its transfer time (hw_ipc.cpp)
      if (g_ipc_interrupt_delay == 0 && ((g_ipc_reply_due_tb && ctx.read_timebase() < g_ipc_reply_due_tb) ||
                                         ctx.inst_count < g_ipc_reply_due_inst))
          g_ipc_interrupt_delay = 1;
      else if (g_ipc_interrupt_delay == 0) {
          g_ipc_reply_due_tb = 0;
          nwii::runtime::hw::trigger_pi_interrupt(0x00004000);
          if (NWII_ENV_FLAG("NWII_SAMPLE"))
              std::cout << "[IPC] irq raised intmr=0x" << std::hex
                        << nwii::runtime::hw::pi_intmr << " msr=0x" << ctx.msr
                        << " pc=0x" << ctx.pc << std::dec << "\n";
      }
  }

  
  nwii::runtime::hw::di_tick();

  if (ctx.vblank_pending) {
      if (!ctx.in_callback && (ctx.msr & 0x8000)) {
          ctx.vblank_pending = false;
          nwii::runtime::hw::vi_trigger_interrupt();

          
          
          hle_drive_thread_queue(ctx);
      }
  }

  if (ctx.in_callback && ctx.pc == 0xFFFFFFFC) {
    
    ctx.in_callback = false;
  }

  if (ctx.in_callback) {
    if (NWII_ENV_FLAG("NWII_SAMPLE") && (nwii::runtime::hw::pi_intsr & 0x4000)) {
        static uint64_t n = 0;
        if ((n++ % 100000) == 0)
            std::cout << "[IPC] irq pending but in_callback pc=0x" << std::hex
                      << ctx.pc << " lr=0x" << ctx.lr << " depth="
                      << std::dec << ctx.callback_depth << "\n";
    }
    return false;
  }

  // Periodically raise VI (PI_INTSR bit 8 = 0x100, Dolphin INT_CAUSE_VI)

  

  

  

  

  
  
  {
      static bool vi_registered = false;
      if (!vi_registered) {
          vi_registered = true;

          
          // NTSC field rate, 59.94 Hz (the movies are 29.97 fps: two fields each)
          uint64_t vi_period = ctx.tb_freq * 1001 / 60000;
          if (vi_period == 0) vi_period = 500000;
          nwii::runtime::EventScheduler::get().schedule_recurring(
              vi_period, [](CPUContext&, uint64_t) { if (!g_vi_host_locked) s_vi_owed = true; });
      }
  }
  // The clock-driven checks (retrace schedule, decrementer) run on every 8th
  // poll: the poll runs on each dispatch, millions of times a second, and the
  // clock reads were about a third of the game thread's time on the farm.
  const bool check_timers = (++s_timer_polls & 7) == 0 || ctx.pc == 0 || idle;
  {
      if (check_timers) {
          nwii::runtime::EventScheduler::get().advance(ctx, ctx.read_timebase());
          GX_WGPIPE_Publish();  // staged FIFO bytes reach the renderer within a few microseconds
      }
      // Deliver a due retrace as soon as it can be taken. Ticks that arrived
      // while another interrupt was being handled used to be dropped, and
      // each one cost the game a field: frames ran at ~28.6 fps and the movie
      // player skipped drawing frames it was late for (black frames).
      if (s_vi_owed && (nwii::runtime::hw::pi_intmr & 0x100) && !ctx.in_callback &&
          !(nwii::runtime::hw::pi_intsr & 0x100) &&
          (ctx.dispatch_saved_ctx == 0 || ctx.mmu.read32(0x800000E4) == 0)) {
          s_vi_owed = false;
          nwii::runtime::hw::vi_trigger_interrupt();
      }
  }

  
  if (check_timers && ctx.dec_expired() && (ctx.msr & 0x8000) && !ctx.in_callback) {
      ctx.dec_irq_pending = false; 
      if (NWII_ENV_FLAG("NWII_SAMPLE")) {
          static uint32_t df = 0;
          if (df++ < 12)
              std::cout << "[DECfire] #" << df << " pc=0x" << std::hex << ctx.pc
                        << " lr=0x" << ctx.lr << " inst=" << std::dec
                        << ctx.inst_count << "\n";
          extern int g_trace_after_dec;
          if (df == 1) g_trace_after_dec = 300;
      }

      

      
      {
          static uint32_t dec_same_pc_count = 0;
          static uint32_t dec_last_pc = 0;
          if (ctx.pc == dec_last_pc) {
              dec_same_pc_count++;
          } else {
              dec_same_pc_count = 0;
              dec_last_pc = ctx.pc;
          }

          // Heuristic from another game: scan memory below r13 for anything
          // shaped like an OSAlarm and force its fire time to now. On Animal
          // Parade it overwrote small-data constants (the 2^52 int->float
          // constant at 0x806B9F68, hanging NW4R's sin), so it is opt-in:
          // NWII_DEC_FORCE=1.
          static const bool dec_force = std::getenv("NWII_DEC_FORCE") != nullptr;
          if (dec_same_pc_count == 64) {
              dec_same_pc_count = 0;
              if (dec_force && ctx.gpr[13] != 0) {
                  uint64_t now_tb = ctx.read_timebase();
                  uint32_t now_hi = (uint32_t)(now_tb >> 32);
                  uint32_t now_lo = (uint32_t)(now_tb & 0xFFFFFFFF);
                  uint32_t base = ctx.gpr[13];
                  for (int i = 0; i < 512; i++) {
                      uint32_t addr = base - (uint32_t)(i * 4);
                      if (addr < 0x80000000u || addr > 0x81FFFFFFu) continue;
                      uint32_t handler = ctx.mmu.read32(addr + 0x18);
                      if (handler < 0x80000000u || handler >= 0x82000000u) continue;
                      uint32_t fire_hi = ctx.mmu.read32(addr + 0x08);
                      uint32_t fire_lo = ctx.mmu.read32(addr + 0x0C);
                      if (fire_hi == 0 && fire_lo == 0) continue;
                      if (fire_hi < now_hi || (fire_hi == now_hi && fire_lo <= now_lo))
                          continue;
                      ctx.mmu.write32(addr + 0x08, now_hi);
                      ctx.mmu.write32(addr + 0x0C, now_lo);
                      static uint32_t forced_count = 0;
                      if ((forced_count++ % 32) == 0)
                          std::cout << "[HLE DEC] force-expired alarm 0x"
                                    << std::hex << addr << " handler=0x"
                                    << handler << std::dec << "\n";
                  }
              }
              return false;
          }
      }

      
      static uint32_t dcount = 0;
      if ((dcount++ % 500) == 0) {
          uint32_t cur = ctx.mmu.read32(0x800000E4);
          uint32_t th = ctx.mmu.read32(0x800000DC);
          std::cout << "[Sched] cur=0x" << std::hex << cur << " runq=0x"
                    << (ctx.gpr[13] ? ctx.mmu.read32(ctx.gpr[13] - 0x6268) : 0) << std::dec << "\n";
          int guard = 0;
          while (th != 0 && guard++ < 24) {
              uint16_t state = ctx.mmu.read16(th + 0x2C8);
              uint32_t prio = ctx.mmu.read32(th + 0x2D0);
              uint32_t wq = ctx.mmu.read32(th + 0x2DC);
              uint32_t srr0 = ctx.mmu.read32(th + 0x198);
              std::cout << "  th=0x" << std::hex << th << (th==cur?"*":" ")
                        << " state=" << std::dec << state << " susp="
                        << (int32_t)ctx.mmu.read32(th + 0x2CC) << " prio=" << prio
                        << " waitq=0x" << std::hex << wq << " srr0=0x" << srr0
                        << std::dec << "\n";

              

              if (wq >= 0x80000000u && wq < 0x81800000u &&
                  NWII_ENV_FLAG("NWII_SAMPLE")) {
                  std::cout << "    wq[-2..5]:" << std::hex;
                  for (int i = -2; i < 6; ++i)
                      std::cout << " " << ctx.mmu.read32(wq + i * 4);
                  std::cout << std::dec << "\n";
              }
              th = ctx.mmu.read32(th + 0x2FC);
          }
      }
      uint32_t dec_handler = ctx.mmu.read32(0x80003000 + 8 * 4);
      uint32_t current_ctx = ctx.mmu.read32(0x800000D4);
      if (dec_handler != 0 && dec_handler != 0xFFFFFFFF && current_ctx != 0) {
          hle_save_context_to_guest(ctx, current_ctx);
          ctx.dispatch_saved_ctx = current_ctx;
          ctx.dispatch_saved_is_thread = (current_ctx == ctx.mmu.read32(0x800000E4));
          ctx.srr0 = ctx.pc;
          ctx.srr1 = ctx.msr;
          ctx.msr &= ~0x8000;
          ctx.gpr[3] = 8;           
          ctx.gpr[4] = current_ctx; 

          
          
          ctx.lr = 0xFFFFFFFC;
          ctx.pc = dec_handler;
          longjmp(ctx.exception_jmp_buf, 1);
      }
  }

  uint32_t active_ints = nwii::runtime::hw::pi_intsr & nwii::runtime::hw::pi_intmr;
  // NWII_IPCTRACE: follow a pending IPC interrupt through the dispatch checks
  // (value = seconds after start to begin tracing)
  static const char *ipc_trace_env = std::getenv("NWII_IPCTRACE");
  static const double ipc_trace_from = ipc_trace_env ? std::atof(ipc_trace_env) : 0;
  static const auto ipc_t0 = std::chrono::steady_clock::now();
  if (ipc_trace_env && !nwii::runtime::hw::g_ipc_trace_on &&
      std::chrono::duration<double>(std::chrono::steady_clock::now() - ipc_t0).count() > ipc_trace_from)
      nwii::runtime::hw::g_ipc_trace_on = true;
  if (nwii::runtime::hw::g_ipc_trace_on && (active_ints & 0x4000)) {
      static int n = 0;
      if (n++ < 4000)
          std::cout << "[IPCTRACE] pending pc=0x" << std::hex << ctx.pc << " msr=0x" << ctx.msr
                    << " inflight=0x" << ctx.dispatch_saved_ctx << " cur=0x"
                    << ctx.mmu.read32(0x800000E4) << " d4=0x" << ctx.mmu.read32(0x800000D4)
                    << std::dec << " incb=" << ctx.in_callback << "\n";
  }

  
  if (active_ints != 0 && (ctx.msr & 0x8000)) {

      

      
      
      bool sched_disabled = false;
      uint32_t r13 = ctx.gpr[13];
      uint32_t lock_off = nwii::runtime::Config::get().game_profile.sched_lock_offset;
      if (lock_off != 0 && r13 >= 0x80200000u && r13 < 0x81800000u) {
          uint32_t lock_addr = r13 - lock_off;
          if (lock_addr >= 0x80000000u && lock_addr < 0x82000000u) {
              uint32_t lock_val = ctx.mmu.read32(lock_addr);

              sched_disabled = (lock_val > 0 && lock_val < 256);
          }
      }
      bool handler_in_flight = (ctx.dispatch_saved_ctx != 0);

      

      
      bool use_new_path =
          (nwii::runtime::Config::get().game_profile.ext_interrupt_dispatch != 0);

      

      
      bool idle = (ctx.mmu.read32(0x800000E4) == 0);

      

      

      if (use_new_path && (handler_in_flight || (!idle && sched_disabled))) {
          
          if (NWII_ENV_FLAG("NWII_SAMPLE")) {
              static uint64_t defer_count = 0;
              if ((++defer_count % 500000) == 0)
                  std::cout << "[HLE PI] int deferred: sched_disabled="
                            << sched_disabled << " in_flight=" << handler_in_flight
                            << " pc=0x" << std::hex << ctx.pc << std::dec << "\n";
          }
      } else {

          
          static uint32_t s_dispatch_addr = 0xFFFFFFFF; 
          if (s_dispatch_addr == 0xFFFFFFFF) {
              
              uint32_t from_cfg = nwii::runtime::Config::get().game_profile.ext_interrupt_dispatch;
              if (from_cfg != 0) {
                  s_dispatch_addr = from_cfg;
                  std::cout << "[HLE PI] __OSDispatchInterrupt from config: 0x"
                            << std::hex << s_dispatch_addr << std::dec << "\n";
              } else {

                  
                  s_dispatch_addr = 0;
              }
          }

          if (s_dispatch_addr != 0) {

              

              

              

              

              ctx.srr0 = ctx.pc;
              ctx.srr1 = ctx.msr;

              
              
              uint32_t current_ctx = ctx.mmu.read32(0x800000D4);
              if (current_ctx == 0) {
                  current_ctx = ctx.mmu.read32(0x800000D0);
              }
              if (current_ctx == 0) {
                  std::cout << "[HLE PI] FATAL: current_ctx is 0! pc=0x" << std::hex << ctx.pc << " intmr=0x" << nwii::runtime::hw::pi_intmr << " intsr=0x" << nwii::runtime::hw::pi_intsr << std::dec << "\n";
              }

              
              
              if (current_ctx != 0) {
                  hle_save_context_to_guest(ctx, current_ctx);
              }

              
              ctx.gpr[3] = 0x04;
              
              ctx.gpr[4] = current_ctx;

              
              ctx.msr &= ~0x8000u; 

              
              
              ctx.lr = 0xFFFFFFFC;
              ctx.pc = s_dispatch_addr;

              if (NWII_ENV_FLAG("NWII_SAMPLE")) {
                  static uint32_t dc = 0;
                  if ((dc++ % 1000) == 0)
                      std::cout << "[HLE PI] -> __OSDispatchInterrupt #" << std::dec
                                << dc << " pc=0x" << std::hex << ctx.pc
                                << " cur=0x" << ctx.mmu.read32(0x800000E4)
                                << std::dec << "\n";
              }

              longjmp(ctx.exception_jmp_buf, 1);

          } else {

              
              int os_intr = -1;
              uint32_t bit_to_clear = 0;
              
              if      (active_ints & 0x00004000) { os_intr = 27; bit_to_clear = 0x00004000; } 
              else if (active_ints & 0x00000100) { os_intr = 24; bit_to_clear = 0x00000100; } 
              else if (active_ints & 0x00000004) { os_intr = 21; bit_to_clear = 0x00000004; } 
              else if (active_ints & 0x00000008) { os_intr = 20; bit_to_clear = 0x00000008; } 
              else if (active_ints & 0x00000010) { os_intr =  9; bit_to_clear = 0x00000010; } 

              else if (active_ints & 0x00000040) { os_intr = nwii::runtime::hw::dsp_pending_os_interrupt(); bit_to_clear = 0x00000040; } 
              else if (active_ints & 0x00000020) { os_intr =  8; bit_to_clear = 0x00000020; } 
              else if (active_ints & 0x00000400) { os_intr = 19; bit_to_clear = 0x00000400; } 
              else if (active_ints & 0x00000200) { os_intr = 18; bit_to_clear = 0x00000200; } 
              else if (active_ints & 0x00000800) { os_intr = 17; bit_to_clear = 0x00000800; } 

              if (os_intr != -1) {
                  uint32_t handler = ctx.mmu.read32(0x80003040 + os_intr * 4);

                  if (handler != 0 && handler != 0xFFFFFFFF) {
                      if (NWII_ENV_FLAG("NWII_SAMPLE") && os_intr == 24) {
                          static int vn = 0;
                          if (vn++ < 5)
                              std::cout << "[VIdisp] #" << vn << " handler=0x"
                                        << std::hex << handler << " pc=0x"
                                        << ctx.pc << std::dec << "\n";
                      }
                      
                      static uint32_t vi_dispatch_count = 0;
                      if (os_intr != 24 && (vi_dispatch_count++ % 256) == 0) {
                          std::cout << "[HLE PI] Dispatching interrupt "
                                    << std::dec << os_intr << " to handler 0x"
                                    << std::hex << handler << " r1=0x"
                                    << ctx.gpr[1] << " pc=0x" << ctx.pc
                                    << std::dec << std::endl;
                      }
                      if (NWII_ENV_FLAG("NWII_SAMPLE")) {
                          static uint64_t census[32] = {0};
                          static uint64_t total = 0;
                          if (os_intr >= 0 && os_intr < 32) census[os_intr]++;
                          if ((++total % 2000) == 0) {
                              std::cout << "[IntCensus]";
                              for (int i = 0; i < 32; ++i)
                                  if (census[i])
                                      std::cout << " " << std::dec << i
                                                << ":" << census[i];
                              std::cout << "\n";
                          }
                      }
                      uint32_t current_ctx = ctx.mmu.read32(0x800000D4);
                      if (current_ctx == 0) {
                          
                          if (NWII_ENV_FLAG("NWII_SAMPLE")) {
                              static int n = 0;
                              if (n++ < 4)
                                  std::cout << "[HLE PI] int " << std::dec
                                            << os_intr << " deferred: no current context\n";
                          }
                      } else {
                          
                          nwii::runtime::hw::pi_intsr &= ~bit_to_clear;
                          hle_save_context_to_guest(ctx, current_ctx);
                          ctx.dispatch_saved_ctx = current_ctx;
          ctx.dispatch_saved_is_thread = (current_ctx == ctx.mmu.read32(0x800000E4));
                          ctx.srr0 = ctx.pc;
                          ctx.srr1 = ctx.msr;
                          ctx.msr &= ~0x8000u; 
                          ctx.gpr[3] = os_intr;
                          ctx.gpr[4] = current_ctx;
                          ctx.lr = 0xFFFFFFFC;
                          ctx.pc = handler;
                          ctx.ext_resched_pending = true;
                          longjmp(ctx.exception_jmp_buf, 1);
                      }

                      ctx.msr &= ~0x8000u;
                      CPUContext::BackupState bk;
                      bk.gpr = ctx.gpr;
                      bk.fpr = ctx.fpr;
                      bk.ps1 = ctx.ps1;
                      bk.cr  = ctx.cr;
                      bk.lr  = ctx.lr;
                      bk.ctr = ctx.ctr;
                      bk.xer = ctx.xer;
                      bk.pc  = ctx.pc;
                      bk.srr0 = ctx.srr0;
                      bk.srr1 = ctx.srr1;
                      bk.msr = ctx.msr | 0x8000;
                      bk.fpscr = ctx.fpscr;
                      bk.gqr = ctx.gqr;
                      bk.sprg = ctx.sprg;
                      ctx.backup_stack.push(bk);

                      ctx.in_callback = true;
                      ctx.callback_depth++;
                      ctx.srr0 = ctx.pc;
                      ctx.srr1 = ctx.msr | 0x8000;
                      ctx.gpr[3] = os_intr;
                      ctx.gpr[4] = 0;
                      ctx.lr = 0xFFFFFFFC;
                      ctx.pc = handler;
                      longjmp(ctx.exception_jmp_buf, 1);
                  } else {
                      
                      static uint32_t last_null_pc = 0;
                      static int null_warn_count = 0;
                      if (ctx.pc != last_null_pc) {
                          null_warn_count = 0;
                          last_null_pc = ctx.pc;
                      }
                      if (null_warn_count++ < 3)
                          std::cout << "[HLE PI] Handler for interrupt "
                                    << std::dec << os_intr
                                    << " is NULL (OS reinit in progress, deferring)."
                                    << std::endl;
                  }
              }
          } 
      } 
  } else if (nwii::runtime::hw::pi_intsr != 0) {
      
  }

  if ((ctx.msr & 0x8000) == 0)
    return false;

  if (ctx.pending_cb_count.load(std::memory_order_relaxed) == 0)
    return false;

  CallbackInfo cb;
  {
    std::lock_guard<std::mutex> lock(ctx.cb_mutex);
    if (ctx.pending_callbacks.empty())
      return false;
    cb = ctx.pending_callbacks.front();
    ctx.pending_callbacks.pop();
    ctx.pending_cb_count.fetch_sub(1, std::memory_order_relaxed);
  }

  std::cout << "[HLE Callback] Dispatching cb=0x" << std::hex << cb.cb_addr
            << " arg1=0x" << cb.arg1 << " arg2=0x" << cb.arg2 << " from PC=0x"
            << ctx.pc << " LR=0x" << ctx.lr << " r1=0x" << ctx.gpr[1]
            << std::dec << std::endl;

  uint32_t current_ctx = ctx.mmu.read32(0x800000D4);
  if (current_ctx != 0) {

    hle_save_context_to_guest(ctx, current_ctx);
    ctx.dispatch_saved_ctx = current_ctx;
          ctx.dispatch_saved_is_thread = (current_ctx == ctx.mmu.read32(0x800000E4));

    ctx.srr0 = ctx.pc;
    ctx.srr1 = ctx.msr;
    ctx.msr &= ~0x8000; 

    ctx.gpr[3] = cb.arg1;
    ctx.gpr[4] = cb.arg2;

    ctx.lr = 0xFFFFFFFC;
    ctx.pc = cb.cb_addr;
    longjmp(ctx.exception_jmp_buf, 1);
  }

  CPUContext::BackupState bk;
  bk.gpr = ctx.gpr;
  bk.fpr = ctx.fpr;
  bk.ps1 = ctx.ps1;
  bk.cr  = ctx.cr;
  bk.lr  = ctx.lr;
  bk.ctr = ctx.ctr;
  bk.xer = ctx.xer;
  bk.pc  = ctx.pc;
  bk.srr0 = ctx.srr0;
  bk.srr1 = ctx.srr1;
  bk.msr = ctx.msr;
  bk.fpscr = ctx.fpscr;
  bk.gqr = ctx.gqr;
  bk.sprg = ctx.sprg;
  ctx.backup_stack.push(bk);

  ctx.in_callback = true;
  ctx.callback_depth++;

  ctx.gpr[3] = cb.arg1;
  ctx.gpr[4] = cb.arg2;

  uint32_t cb_stack_top = get_callback_stack_top() - (ctx.callback_depth - 1) * 4096;
  ctx.gpr[1] = cb_stack_top - 16;
  ctx.mmu.write32(ctx.gpr[1], 0);
  ctx.mmu.write32(ctx.gpr[1] + 4, 0xFFFFFFFC);

  ctx.lr = 0xFFFFFFFC;
  ctx.pc = cb.cb_addr;
  longjmp(ctx.exception_jmp_buf, 1);
}

} 
