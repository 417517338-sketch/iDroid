// SPDX-License-Identifier: GPL-3.0-or-later

// Builds a guest process image: the shared cache, the commpages, the main executable and
// the initial stack dyld expects (KernelArgs).
#pragma once
#include <cstdint>

namespace idroid::loader {

struct SharedCache {
  uint64_t base = 0;   // mapped address of the first subcache header
  uint32_t images_off = 0;   // the cache's image list: offset in the header (0x1c0)
  uint32_t images_count = 0; // how many images it has (0x1c4)
  uint64_t size = 0;   // shared region size (end of the last mapping - base)
  uint8_t uuid[16] = {};
  uint64_t dyld_entry = 0;  // dyldInCacheEntry
  uint64_t dyld_mh = 0;     // dyldInCacheMH
  uint64_t dev = 0, ino = 0;
  uint64_t dynamic_offset = 0, dynamic_size = 0;
};
extern SharedCache g_cache;
extern uint32_t g_platform;  // LC_BUILD_VERSION platform: 1 macOS, 2 iOS
inline bool is_macos() { return g_platform == 1; }

// (device, inode) -> guest path for the files the kernel opened itself (fsgetpath).
void register_file(uint64_t dev, uint64_t ino, const char* guest_path);
const char* known_path(uint64_t dev, uint64_t ino);

// Maps every subcache found in the guest directory with the cache (resolved under the
// root). Fatal on failure.
// The guest directory of the firmware's shared cache (the OS cryptex's, or the System
// volume's where the firmware has no cryptex).
const char* shared_cache_dir();
void map_shared_cache(const char* guest_dir);
// Resets guest VM and prepares the shared cache for a fresh exec: when this process
// inherited pristine read-only/RX shared cache mappings, keeps them intact and only
// remaps the writable subcache data segments; otherwise performs a full vm::reset +
// map_shared_cache.
void reset_and_map_shared_cache(const char* guest_dir);

struct Image {
  uint64_t mh = 0;  // address of the image's mach_header_64
  uint64_t entry = 0;  // LC_UNIXTHREAD pc (dyld), slid
  uint64_t all_image_info_addr = 0;  // slid __DATA/__DATA_DIRTY,__all_image_info (dyld)
  uint64_t all_image_info_size = 0;
  uint64_t dev = 0, ino = 0;
  uint32_t platform = 2;  // LC_BUILD_VERSION platform (default PLATFORM_IOS)
};
// Maps /usr/lib/dyld (MH_DYLINKER) at a slide. Returns 0 or a Darwin errno.
int map_dylinker(const char* guest_path, Image* out);
// The entry of the dyld that lives in the shared cache (dyldInCacheEntry), 0 when there is
// no cache: the dyld to run is the one in the cache, as on a real device; the copy in the
// filesystem is the same program linked for its own layout, without the cache's prepared
// allocator, and its own allocator state stays empty.
uint64_t cache_dyld_entry();
// The image table the dyld in the cache works with: the table of the copy on the disk is
// read and the one in the cache is compared with it, as the dyld on the disk does on a
// device. The copy on the disk is the one the caller has mapped (the same one the guest
// runs), so that what is written out is what the guest works with.
void prepare_cache_dyld_image_info(const Image& onDisk);

// The dyld on the disk: where it was mapped, how big it is and where its file is. The
// crash report writes it out: a crash in it is about the data it found in itself.
extern uint64_t g_disk_dyld_base;  // the slide it was mapped at
extern uint64_t g_disk_dyld_size;  // the size of its image
extern uint64_t g_disk_dyld_mh;    // its mach_header_64
extern char g_disk_dyld_path[256];  // the guest path it was mapped from
uint64_t all_image_info_addr();
// Every mapping of the cache's files, written out: which file a byte of the cache is in.
void dump_cache_maps();
// Watches the places in the cache's dyld that find the cache and register its images.
void watch_dyld_path(uint64_t disk_entry);
// --dyld-probes: watch the dyld's path with probes (they leave traps in the guest's file).
extern bool g_dyld_probes;
// Whether the guest's window server composites in software: the cache's QuartzCore is not
// the one known (its layout is another one), so the Metal compositor cannot be put back
// and Core Animation draws without a GPU. Its asynchronous layers are the ones that need
// one: without them the path that ends backboardd (CA::OGL::AsynchronousNode::retain_surface
// -> push_surface, ogl-context.cpp) is not taken. The app sets the variable that turns
// them off when it knows the guest draws on the CPU; the kernel knows it too.
extern bool g_cpu_compositor;
// Maps the segment the dyld builds its allocator in (see the kernel's loader.cpp).
void map_dyld_allocator_section();
// Rewrites `mrs xN, tpidrro_el0` to `mov xN, x18` in a writable code range.
void rewrite_tpidrro(uint64_t addr, uint64_t len);
// Maps a thin or fat arm64/arm64e MH_EXECUTE. Returns 0 or a Darwin errno.
int map_executable(const char* guest_path, Image* out);

// Allocates the main thread's stack and writes KernelArgs:
//   [mh] [argc] argv... 0 envp... 0 apple... 0
// Returns the initial sp.
uint64_t build_stack(const Image& exe, const char* guest_path, int argc, const char* const* argv,
                     const char* const* envp, uint64_t* stack_lo, uint64_t* stack_hi, uint32_t main_thread_port);

}  // namespace idroid::loader
