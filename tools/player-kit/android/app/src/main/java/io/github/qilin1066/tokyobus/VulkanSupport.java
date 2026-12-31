package io.github.qilin1066.tokyobus;

// What the launcher says about the device's Vulkan version (tested on a desktop JVM: VulkanSupportTest).
//
// The system driver's version is the one Android declares, or 0 for none. The optional
// Turnip driver is checked separately against the same Vulkan 1.3 requirement.
final class VulkanSupport {
    private static final int NEEDED = 0x00403000;  // 1.3.0, as VK_MAKE_API_VERSION packs it

    private VulkanSupport() {}

    static boolean enough(int version) { return version >= NEEDED; }

    // "Vulkan 1.1", or "no Vulkan" for a device that declares none.
    static String name(int version) {
        return version <= 0 ? "no Vulkan" : "Vulkan " + (version >> 22 & 0x7F) + "." + (version >> 12 & 0x3FF);
    }

    static String status(int version, boolean turnipAvailable) {
        String requirement = "This device has " + name(version) + ". The game needs Vulkan 1.3.";
        return turnipAvailable ? requirement + "\nIf your GPU supports Turnip, install a Turnip ZIP under GPU driver." : requirement;
    }
}
