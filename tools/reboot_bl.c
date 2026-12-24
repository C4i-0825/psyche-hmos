#include <linux/reboot.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(void) {
    sync();
    syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, 0xA1B2C3D4, "bootloader");
    return 1;
}
