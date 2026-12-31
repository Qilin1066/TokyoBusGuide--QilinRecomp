package io.github.qilin1066.tokyobus;

// What the launcher says about a device's Vulkan version (VulkanSupport).
final class VulkanSupportTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        check(VulkanSupport.enough(0x00403000) && VulkanSupport.enough(0x00404000), "Vulkan 1.3 and 1.4 are enough");
        check(!VulkanSupport.enough(0x00402000) && !VulkanSupport.enough(0x00401000) && !VulkanSupport.enough(0), "below 1.3 is not");
        check(VulkanSupport.name(0x00401080).equals("Vulkan 1.1") && VulkanSupport.name(0).equals("no Vulkan"), "the version's name");
        String requirement = "This device has Vulkan 1.1. The game needs Vulkan 1.3.";
        check(VulkanSupport.status(0x00401000, false).equals(requirement), "the status line without Turnip support");
        check(VulkanSupport.status(0x00401000, true).equals(requirement
            + "\nIf your GPU supports Turnip, install a Turnip ZIP under GPU driver."), "the status line with Turnip support");
    }
}
