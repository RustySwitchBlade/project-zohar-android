/* The compiled shaders of the Android build, kept in a file between two starts.
 *
 * Every start builds a few hundred pipelines, and on a phone the driver needs over a minute for them. Vulkan
 * keeps the result in a VkPipelineCache, which the program could save, but the graphics library (wgpu-native)
 * passes none to the driver and has no function that takes one. It is linked into the program, though, and finds
 * the driver's functions by name with dlsym. The link (base/CMakeLists.txt, --wrap=dlsym) hands that one call to
 * this file, which answers for the functions that make a device and its pipelines and puts a cache of its own
 * where the library gave none. Everything else goes to the driver untouched.
 *
 * The cache is <data>/cache/shaders/<name>.vkcache. It is written by a thread of its own while pipelines are
 * being built and once more when they are done, first to another file that then takes its place, so the program
 * can be ended at any time. A file of another driver or another graphics chip, a damaged one, and one with which
 * the program ended early twice in a row are thrown away: the shaders are then compiled again. */
#ifndef ZR_VK_CACHE_H
#define ZR_VK_CACHE_H

namespace zr_vk_cache {

/* The file for the next device, by name without folder or ending ("game", "menus"). Before the device is made. */
void use(const char *name);

/* Has what is new written now, not after the next pause of the building. Returns at once. good: the program is
 * running well with the file it loaded, as when it leaves the front, so that the file is not suspected. */
void save_soon(bool good);

/* The same, and waits until it is done, three seconds at most: the program ends. */
void save_now();

} // namespace zr_vk_cache

#endif
